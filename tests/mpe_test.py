#!/usr/bin/env python3
"""mpe_test.py - MPE in and out through libanton's host-I/O ports
(docs/mpe-plan.md B2-B4; include/anton_hostio.h: the same MidiCycle::cycle as
a JACK client's, no JACK here), cycles at real time:

- decoding (B2) against tests/fixtures/mpe/*.json (tools/make_mpe_fixtures.py's
  streams and what a decoder should make of them): into Port 1 of
  tests/fixtures/mpethru (it prints what Lua gets), the zones learned from the
  MCM: each note's key, channel and velocity, its id (Anton's stand-in:
  origin 4, the input bit) on its on and its off, and its expressions in
  order (pitch in semitones over the member bend range, RPN 0 on a member
  for the zone; pressure, timbre); none from a master channel or a plain
  one; the port map's input settings ("off": none, "lower": without an MCM);
- round trips (B3, B4): the same streams out of mpethru's thru on an output
  encoded "mpe", read back with the fixtures' reference model: the MCM and
  RPN 0 setup first, each note on its own member channel, each note's
  expressions as they came in (quantised: 14-bit bend, 7-bit pressure and
  timbre, repeats of what the channel has not sent again);
- the zone settings: the upper zone (MCM on channel 16, members from 15
  down), fewer members (steals: the oldest voice's note off first, CC 120
  with "choke"), the release tail (a voice taken while releasing chokes,
  one whose tail ended does not), the bend range (RPN 0, the bends scaled),
  the encoding leaving mpe (every note off, the bends centred);
- the MPE example presets with "mpe" encoding on the host's transport:
  Expressive Steps (its steps on member channels, their bend and pressure
  curves and the timbre LFO as member messages; each note on on the grid,
  at most a frame off: T5's figure), Echo (an MPE note in, the note and its
  echoes each on a member channel with the note's pressure replayed; the
  echoes' onsets apart by exactly the delay in frames).

    tests/mpe_test.py [--lib build/libanton.so] [--fixture NAME]

No JACK server is used or needed.
"""
import argparse
import json
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(REPO / "tools"))
import anton as z  # noqa: E402
import hostio  # noqa: E402
import make_mpe_fixtures as ref  # noqa: E402

RATE = 48000
FRAMES = 256
BPM = 120
FIXTURES = REPO / "tests" / "fixtures" / "mpe"
THRU = REPO / "tests" / "fixtures" / "mpethru" / "mpethru.epr"
STEPS = REPO / "presets" / "MPE" / "Expressive_Steps.eproj"
ECHO = REPO / "presets" / "MPE" / "Echo.eproj"
INPUT_BIT = 0x08000000
failures = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def hexes(data):
    return " ".join("%02X" % b for b in data)


def is_on(d):
    return len(d) == 3 and d[0] & 0xF0 == 0x90 and d[2] > 0


def is_off(d):
    return len(d) == 3 and (d[0] & 0xF0 == 0x80 or (d[0] & 0xF0 == 0x90 and d[2] == 0))


class Slot:
    """a source with its host-I/O port, cycled at real time"""

    def __init__(self, an, slot, preset):
        self.an = an
        self.slot = slot
        an.source_load(slot, str(preset))
        self.port = hostio.Port(an, slot, RATE, FRAMES)
        self.frame = 0     # the frames run so far
        self.t0 = time.monotonic()
        self.lines = []    # Lua's "MPE ..." lines (the runtime's: every slot's)
        self.transport = None  # (start frame) while the transport rolls

    def ports(self, mapping):
        self.an.source_ports(self.slot, json.dumps(mapping))

    def lua_lines(self):
        logged, _ = self.an.read_log()
        for _, _, text in logged:
            at = text.find("MPE ")
            if at >= 0:
                self.lines.append(text[at:])

    def run(self, ms, events=(), roll=None):
        """ms of cycles; events [(ms after now, bytes)] into Port 1 at their
        frames; roll: True starts the transport at the first cycle, False
        stops it. -> [(frame, bytes)] out (frames since the slot's start)"""
        start = self.frame
        pending = sorted(((start + int(round(t * RATE / 1000.0)), bytes(b)) for t, b in events),
                         key=lambda e: e[0])
        out = []
        i = 0
        cycles = max(1, int(ms * RATE / 1000 / FRAMES))
        for k in range(cycles):
            due = self.t0 + self.frame / RATE
            delay = due - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            ins = []
            while i < len(pending) and pending[i][0] < self.frame + FRAMES:
                ins.append((max(0, pending[i][0] - self.frame), hostio.ANTON_PORT_PORT1, pending[i][1]))
                i += 1
            position = None
            if roll is not None and k == 0:
                self.transport = self.frame if roll else None
                position = hostio.position(0, bool(roll), BPM, RATE)
            elif self.transport is not None and k == 0:
                position = hostio.position(self.frame - self.transport, True, BPM, RATE)
            for f, _, data in self.port.cycle(FRAMES, position, ins):
                out.append((self.frame + f, data))
            self.frame += FRAMES
            if k % 8 == 0:
                self.lua_lines()
        self.lua_lines()
        return out

    def close(self):
        self.port.close()


def parse_lines(lines):
    """mpethru's lines -> notes in order [{key, channel, velocity, id, off,
    expr: [(kind, value)]}], expressions for no note seen"""
    notes, by_id, stray = [], {}, []
    for line in lines:
        w = line.split()
        if w[1] == "on":
            n = {"port": int(w[2]), "channel": int(w[3]), "key": int(w[4]),
                 "velocity": int(w[5]), "id": int(w[6]), "off": None, "expr": []}
            notes.append(n)
            by_id[n["id"]] = n
        elif w[1] == "off":
            for n in notes:
                if n["id"] == int(w[5]) and n["off"] is None:
                    n["off"] = int(w[5])
                    break
        elif w[1] == "expr":
            n = by_id.get(int(w[2]))
            if n:
                n["expr"].append((w[3], float(w[4])))
            else:
                stray.append(line)
    return notes, stray


def same_values(a, b, tol):
    return len(a) == len(b) and all(x[0] == y[0] and abs(x[1] - y[1]) <= tol for x, y in zip(a, b))


def changes(expr):
    """a note's expressions without what its channel has already (a member
    channel starts at rest: pitch 0, pressure 0)"""
    last = {"pitch": 0.0, "pressure": 0.0}
    out = []
    for kind, value in expr:
        if kind in last and abs(last[kind] - value) < 1e-3:
            continue
        last[kind] = value
        out.append((kind, value))
    return out


def read_back(out, frame0=0, zone=True):
    """an MPE stream out, read by the fixtures' reference model (the lower
    zone of 15 its setup made before, zone), -> (zones, notes in the order
    of their ons)"""
    m = ref.Model()
    if zone:
        m.set_zone(1, 15)
    for frame, data in out:
        if not data or data[0] >= 0xF0:
            continue
        m.feed((frame - frame0) * 1000.0 / RATE, hexes(data))
    return m.zones_json(), m.notes


def setup_of(out, master, members, member_range, master_range):
    """the setup the encoder sends first: the MCM, the null RPN, RPN 0 on
    the master and each member channel"""
    want = [[0xB0 | master, 101, 0], [0xB0 | master, 100, 6], [0xB0 | master, 6, members],
            [0xB0 | master, 101, 127], [0xB0 | master, 100, 127]]
    chans = [master] + [(15 - c if master == 15 else c) for c in range(1, members + 1)]
    for c in chans:
        r = master_range if c == master else member_range
        st, cents = int(r), int(round((r - int(r)) * 100))
        want += [[0xB0 | c, 101, 0], [0xB0 | c, 100, 0], [0xB0 | c, 6, st], [0xB0 | c, 38, cents],
                 [0xB0 | c, 101, 127], [0xB0 | c, 100, 127]]
    # (after what a change ended: the notes off, the bends centred)
    at = next((i for i, (_, d) in enumerate(out) if list(d) == want[0]), 0)
    got = [list(d) for _, d in out[at:at + len(want)]]
    return got == want


# --- decoding and round trips against the fixtures ---

def test_fixture(s, name):
    fx = json.loads((FIXTURES / (name + ".json")).read_text(encoding="utf-8"))
    print("-- %s: %s" % (name, fx["description"]))
    s.lines = []
    events = [(t, bytes.fromhex(h)) for t, h in fx["events"]]
    last = max(t for t, _ in events)
    start = s.frame
    out = s.run(last + 250, events)
    notes, stray = parse_lines(s.lines)
    want = fx["notes"]
    check([(n["key"], n["channel"], n["velocity"]) for n in notes]
          == [(n["key"], n["channel"], n["velocity"]) for n in want],
          "%s: the notes (key, channel, velocity) in order: %d" % (name, len(want)))
    ids = [n["id"] for n in notes]
    check(len(set(ids)) == len(ids) and all(i >> 28 == 4 and i & INPUT_BIT for i in ids),
          "%s: each note its own id (Anton's stand-ins: origin 4, the input bit)" % name)
    check(all(n["off"] == n["id"] for n in notes),
          "%s: each note off with its note's id" % name)
    for n, w in zip(notes, want):
        expected = [(k, v) for _, k, v in w["expression"]]
        check(same_values(n["expr"], expected, 1.5e-3),
              "%s: note %d (%d on channel %d): its expressions %s" % (
                  name, w["n"], w["key"], w["channel"],
                  "as the fixture's (%d)" % len(expected) if same_values(n["expr"], expected, 1.5e-3)
                  else "%s, not %s" % (n["expr"], expected)))
    check(not stray, "%s: no expression for a note not sounding (%s)" % (name, stray[:3]))
    # the round trip: mpethru's thru out encoded mpe
    music = [(f, d) for f, d in out if d and d[0] < 0xF0]
    zones, back = read_back(music, start)
    check(not any(d[0] & 0xF0 == 0xB0 and d[1] == 6 for _, d in music),
          "%s, out: no MCM again (the zone set up once)" % name)
    check([(n["key"], n["velocity"]) for n in back] == [(n["key"], n["velocity"]) for n in want],
          "%s, out: the notes (key, velocity) in order: %d" % (name, len(back)))
    chans = {}
    for n in back:
        chans.setdefault(n["channel"], 0)
    check(all(2 <= n["channel"] <= 16 for n in back), "%s, out: every note on a member channel" % name)
    for n, w in zip(back, want):
        expected = changes([(k, v) for _, k, v in w["expression"]])
        got = changes([(k, v) for _, k, v in n["expression"]])
        tol = 0.006  # 48 semitones in 14 bits
        check(same_values(got, expected, tol),
              "%s, out: note %d on member channel %d: its expressions %s" % (
                  name, w["n"], n["channel"],
                  "as they came in (%d)" % len(expected) if same_values(got, expected, tol)
                  else "%s, not %s" % (got, expected)))


def test_input_settings(an, s):
    print("-- the port map's input settings")
    stream = [(0, bytes([0x92, 60, 100])), (10, bytes([0xE2, 0x00, 0x48])),
              (40, bytes([0x82, 60, 0]))]
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe"}},
             "inputs": {"usbdev1": {"mpe": "off"}}})
    s.run(30)
    s.lines = []
    s.run(150, [(0, b"\xB0\x65\x00"), (0, b"\xB0\x64\x06"), (0, b"\xB0\x06\x0F")]
          + [(t + 20, b) for t, b in stream])
    notes, _ = parse_lines(s.lines)
    check(len(notes) == 1 and not notes[0]["expr"],
          "\"off\": plain MIDI, a member channel's bend no note's (%s)" % notes)
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe"}},
             "inputs": {"usbdev1": {"mpe": "lower"}}})
    s.run(30)
    s.lines = []
    s.run(150, stream)
    notes, _ = parse_lines(s.lines)
    check(len(notes) == 1 and same_values(notes[0]["expr"], [("pitch", 6.0)], 1e-3),
          "\"lower\": the zone without an MCM, the bend its note's (%s)" % notes)
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe"}},
             "inputs": {"usbdev1": {"mpe": {"lower": 15, "bendRange": 24, "learn": False}}}})
    s.run(30)
    s.lines = []
    s.run(150, stream)
    notes, _ = parse_lines(s.lines)
    check(len(notes) == 1 and same_values(notes[0]["expr"], [("pitch", 3.0)], 1e-3),
          "{\"lower\": 15, \"bendRange\": 24}: the bend over 24 semitones (%s)" % notes)
    stats = an.stats()
    src = stats["sources"][0]
    check(src["ports"]["inputs"]["usbdev1"]["mpe"] == {
        "decode": True, "learn": False, "lower": 15, "upper": 0, "bendRange": 24,
        "masterBendRange": 2}, "anton_stats: the input's mpe settings (%s)"
        % src["ports"]["inputs"]["usbdev1"].get("mpe"))
    for bad in ({"inputs": {"usbdev1": {"mpe": "sideways"}}},
                {"inputs": {"usbhost1": {"mpe": "learn"}}},
                {"inputs": {"usbdev1": {"mpe": {"lower": 9, "upper": 9}}}},
                {"outputs": {"usbdev1": {"mpe": {"members": 16}}}},
                {"outputs": {"usbdev1": {"mpe": {"zone": "middle"}}}},
                {"outputs": {"usbdev1": {"mpe": {"tail": 5}}}}):
        try:
            s.ports(bad)
            check(False, "refused: %s" % json.dumps(bad))
        except z.AntonError as error:
            check("mpe" in str(error), "refused: %s (%s)" % (json.dumps(bad), error))
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe"}}})
    s.run(30)


# --- the encoder's settings ---

def notes_in(keys, channel=1, gap=5, start=0):
    return [(start + i * gap, bytes([0x90 | (channel - 1), k, 100])) for i, k in enumerate(keys)]


def offs_in(keys, channel=1, gap=5, start=0):
    return [(start + i * gap, bytes([0x80 | (channel - 1), k, 0])) for i, k in enumerate(keys)]


def test_encoder_settings(an, s):
    print("-- the encoder's zone settings")
    # the upper zone, 7 members, 24 semitones
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe",
                                     "mpe": {"zone": "upper", "members": 7, "bendRange": 24}}},
             "inputs": {"usbdev1": {"mpe": "lower"}}})
    out = s.run(60)
    check(setup_of(out, 15, 7, 24, 2), "upper, 7 members, 24 st: the MCM on channel 16 and RPN 0 "
          "(%s)" % [hexes(d) for _, d in out[:6]])
    out = s.run(250, notes_in([60, 62, 64], channel=2) + [(40, bytes([0xE1, 0x00, 0x48]))]
                + offs_in([60, 62, 64], channel=2, start=150))
    ons = [d for _, d in out if is_on(d)]
    check([d[0] & 0x0F for d in ons] == [14, 13, 12],
          "upper: the notes on channels 15, 14, 13 (%s)" % [hexes(d) for d in ons])
    bends = [d for _, d in out if d[0] & 0xF0 == 0xE0 and d != bytes([d[0], 0, 0x40])]
    # 6 semitones in (48 st) are 6 out over 24: 8192 + 2048
    check(any(d[0] & 0x0F == 12 and (d[1] | d[2] << 7) == 8192 + 2048 for d in bends),
          "upper, 24 st: the newest note's pitch (+6 st) as its channel's (13) bend over 24 (%s)"
          % [hexes(d) for d in bends])
    st = an.stats()["sources"][0]["ports"]["outputs"]["usbdev1"]["mpe"]
    check(st["zone"] == "upper" and st["members"] == 7 and st["bendRange"] == 24,
          "anton_stats: the output's mpe settings (%s)" % st)
    # 3 members: the fourth note steals the oldest voice; choke
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe",
                                     "mpe": {"members": 3, "choke": True, "release": 150}}}})
    s.run(60)
    steals0 = an.stats()["sources"][0]["hostio"]["mpe"]["out"]["steals"]
    out = s.run(300, notes_in([60, 62, 64, 65]) + offs_in([60, 62, 64, 65], start=200))
    seq = [hexes(d) for _, d in out]
    i = seq.index("91 41 64") if "91 41 64" in seq else -1
    check(i >= 2 and "81 3C 40" in seq[:i] and seq[i - 1] == "B1 78 00",
          "3 members: the fourth note steals the first's voice (channel 2): its off, CC 120 "
          "(choke), the new note (%s)" % seq[max(0, i - 4):i + 1])
    check(an.stats()["sources"][0]["hostio"]["mpe"]["out"]["steals"] == steals0 + 1,
          "anton_stats: the steal counted")
    # the release tail: a voice taken while releasing chokes, after its tail not
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe",
                                     "mpe": {"members": 2, "choke": True, "release": 150}}}})
    s.run(60)
    out = s.run(400, [(0, b"\x90\x3C\x64"), (10, b"\x80\x3C\x00"), (20, b"\x90\x3E\x64"),
                      (30, b"\x90\x40\x64"), (200, b"\x80\x3E\x00"), (200, b"\x80\x40\x00")])
    seq = [hexes(d) for _, d in out]
    i = seq.index("91 40 64") if "91 40 64" in seq else -1
    check(i >= 1 and seq[i - 1] == "B1 78 00",
          "2 members, a 150 ms tail: a voice taken while its note releases gets CC 120 first "
          "(%s)" % seq[max(0, i - 3):i + 1])
    out = s.run(500, [(0, b"\x90\x3C\x64"), (10, b"\x80\x3C\x00"), (20, b"\x90\x3E\x64"),
                      (250, b"\x90\x40\x64"), (400, b"\x80\x3E\x00"), (400, b"\x80\x40\x00")])
    seq = [hexes(d) for _, d in out]
    check(any(x.endswith(" 40 64") and x.startswith("9") for x in seq)
          and not any(x.endswith(" 78 00") for x in seq),
          "... after its tail the voice is free: no CC 120 (%s)" % seq)
    # the encoding leaving mpe: every note off, the bends centred
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe"}}})
    s.run(60)
    s.run(100, notes_in([60, 64]))
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "plain"}}})
    out = s.run(60)
    seq = [hexes(d) for _, d in out]
    check("81 3C 40" in seq and "82 40 40" in seq and seq.count("E1 00 40") >= 1
          and len([x for x in seq if x.startswith("E")]) == 15,
          "mpe -> plain: the sounding notes off on their member channels, the 15 bends centred "
          "(%s)" % seq[:6])
    out = s.run(100, offs_in([60, 64]))
    check([hexes(d) for _, d in out] == ["80 3C 00", "80 40 00"],
          "plain again: the offs as they are (%s)" % [hexes(d) for _, d in out])
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe"}}})
    s.run(60)


# --- the example presets ---

def test_steps(an, s):
    print("-- Expressive Steps, encoded mpe, on the host's transport")
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe"}}})
    out = s.run(100)
    check(setup_of(out, 0, 15, 48, 2), "the setup first (MCM, RPN 0)")
    start = s.frame
    out = s.run(2600, roll=True)
    s.run(300, roll=False)
    ons = [(f, d) for f, d in out if is_on(d)]
    check(len(ons) >= 8 and all(1 <= (d[0] & 0x0F) <= 15 for _, d in ons),
          "its steps' notes on member channels (%d: %s)" % (len(ons), sorted({(d[0] & 15) + 1 for _, d in ons})))
    # each onset on the grid of 1/16s from the transport's frame 0 (the
    # roll's first beat left out: hostio_test's at most a cycle late)
    grid = RATE * 60.0 / BPM / 4
    beat = RATE * 60.0 / BPM
    offsets = [((f - start) / grid - round((f - start) / grid)) * grid for f, _ in ons
               if f - start >= beat]
    worst = max((abs(o) for o in offsets), default=99)
    check(worst <= 1.0, "the onsets on the 1/16 grid: worst %.2f frames (at most 1)" % worst)
    print("   timing: %d note ons, worst %.2f frames off the grid (%.1f us)" % (
        len(ons), worst, worst * 1e6 / RATE))
    chans = {d[0] & 15 for _, d in ons}
    member = [(f, d) for f, d in out if d and d[0] < 0xF0 and (d[0] & 15) in chans]
    bends = [d for _, d in member if d[0] & 0xF0 == 0xE0 and (d[1] | d[2] << 7) != 8192]
    press = [d for _, d in member if d[0] & 0xF0 == 0xD0 and d[1] > 0]
    timbre = [d for _, d in member if d[0] & 0xF0 == 0xB0 and d[1] == 74]
    check(bends and press and timbre,
          "per note: bends (the glides: %d), pressure (the swells: %d), CC 74 (the LFO: %d) on "
          "the notes' member channels" % (len(bends), len(press), len(timbre)))
    poly = [d for _, d in out if d and d[0] & 0xF0 == 0xA0]
    check(not poly, "no poly pressure (the plain encoding's)")
    # each note's off before another note on its member channel
    sounding, clash = {}, 0
    for f, d in out:
        if is_on(d):
            clash += 1 if sounding.get(d[0] & 15) else 0
            sounding[d[0] & 15] = True
        elif is_off(d):
            sounding[d[0] & 15] = False
    check(clash == 0, "no member channel with two notes at once")
    return worst, len(ons)


def test_echo(an, s):
    print("-- Echo, encoded mpe, an MPE note in")
    s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe"}}})
    s.run(100)
    an_set = s.an
    del an_set
    events = [(0, b"\xB0\x65\x00"), (0, b"\xB0\x64\x06"), (0, b"\xB0\x06\x0F"),
              (20, b"\x92\x3C\x64"), (50, b"\xD2\x40"), (150, b"\x82\x3C\x00")]
    out = s.run(1200, events)
    ons = [(f, d) for f, d in out if is_on(d)]
    check(len(ons) >= 3 and len({d[0] & 15 for _, d in ons}) == len(ons),
          "the note and its echoes, each on its own member channel (%s)" % [hexes(d) for _, d in ons])
    press = [d for _, d in out if d[0] & 0xF0 == 0xD0 and d[1] == 0x40]
    check(len(press) >= 3 and {d[0] & 15 for d in press} >= {d[0] & 15 for _, d in ons},
          "the note's pressure replayed onto each echo's member channel (%s)"
          % [hexes(d) for d in press])
    if len(ons) >= 3:
        gaps = [ons[i + 1][0] - ons[i][0] for i in range(1, len(ons) - 1)]
        # (their times on CLOCK_MONOTONIC: a frame's time is the cycle's as
        # this script's cycles keep to real time, a few frames of jitter)
        want = round(0.25 * RATE)
        check(all(abs(g - want) <= 8 for g in gaps),
              "the echoes' onsets apart by the delay (%d frames, at most 8 off: %s)" % (want, gaps))
        print("   timing: the echoes %s frames apart" % gaps)
    offs = [d for _, d in out if is_off(d)]
    check(len(offs) == len(ons), "each note's off (%d)" % len(offs))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--fixture", action="append")
    args = parser.parse_args()
    an = z.anton(args.lib)
    check(an.libanton.anton_api_version() >= 24, "API 24 or later")
    work = tempfile.mkdtemp(prefix="mpe_test.")
    an.create(work, transport=z.ANTON_TRANSPORT_JACK)
    slots = []
    try:
        s = Slot(an, 0, THRU)
        slots.append(s)
        s.run(300)
        s.ports({"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe"}}})
        out = s.run(60)
        check(setup_of(out, 0, 15, 48, 2), "encoded mpe: the setup at once (MCM on channel 1, 15 "
              "members, RPN 0: 2 on the master, 48 on each member)")
        names = args.fixture or sorted(p.stem for p in FIXTURES.glob("*.json"))
        for name in names:
            test_fixture(s, name)
        if not args.fixture:
            test_input_settings(an, s)
            test_encoder_settings(an, s)
            mpe = an.stats()["sources"][0]["hostio"]["mpe"]
            check(mpe["in"]["expressions"] > 0 and mpe["in"]["zoneChanges"] > 0
                  and mpe["out"]["notes"] > 0 and mpe["out"]["setups"] > 0
                  and mpe["out"]["freed"] > 0 and mpe["out"]["dropped"] == 0,
                  "anton_stats \"mpe\": %s" % json.dumps(mpe))
            s.close()
            slots.remove(s)
            st = Slot(an, 1, STEPS)
            slots.append(st)
            st.run(300)
            test_steps(an, st)
            st.close()
            slots.remove(st)
            e = Slot(an, 2, ECHO)
            slots.append(e)
            e.run(300)
            test_echo(an, e)
    finally:
        for s in slots:
            s.close()
        an.destroy()
    if failures:
        print("%d failed" % len(failures))
        return 1
    print("all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
