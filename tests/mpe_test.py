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
import math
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
PERNOTE = REPO / "tests" / "fixtures" / "pernote" / "pernote.epr"
PER_NOTE_ENV = REPO / "presets" / "MPE" / "Per_Note_Envelope.eproj"
ARP = REPO / "presets" / "MPE" / "MPE_Arp.eproj"
FOLLOW = REPO / "tests" / "fixtures" / "follow" / "follow.epr"
THRUIDS = REPO / "tests" / "fixtures" / "thruids" / "thruids.epr"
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
            elif delay < -0.05:
                # (the script paused between runs, computing: real time
                # from here, not the missed cycles back to back)
                self.t0 -= delay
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
    mpe0 = source_of(an, s.slot)["hostio"]["mpe"]["out"]
    out = s.run(2600, roll=True)
    s.run(300, roll=False)
    mpe1 = source_of(an, s.slot)["hostio"]["mpe"]["out"]
    sent = mpe1["expressions"] - mpe0["expressions"]
    unmatched = mpe1["unmatched"] - mpe0["unmatched"]
    # (API 26: the timbre LFO's {expression} target made ahead, each value
    # to the notes sounding at its time; an expression before its note's on
    # waits for it; a dropped note's dropped too)
    check(sent > 100 and unmatched == 0,
          "every expression had its note's voice: %d sent, %d unmatched (API 25: ~11%%)"
          % (sent, unmatched))
    print("   expressions: %d sent, %d unmatched, %d waited for their note" % (
        sent, unmatched, mpe1.get("waited", 0) - mpe0.get("waited", 0)))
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


# --- per-note modulation (API 26) ---

ENV = (0.1, 0.2, 0.5, 0.3)  # pernote.lua's envelope: attack, decay, sustain, release (s)


def env_level(t, released=None, a=ENV[0], d=ENV[1], sus=ENV[2], r=ENV[3]):
    """the envelope's level t seconds after its note on (released: when its
    release began, seconds after the note on)"""
    if t < 0:
        return 0.0
    if t < a:
        level = t / a
    elif t < a + d:
        level = 1 - (1 - sus) * (t - a) / d
    else:
        level = sus
    if released is not None and t >= released:
        rl = env_level(released, None, a, d, sus, r)
        return rl * (1 - (t - released) / r) if t - released < r else 0.0
    return level


def command(s, value, settle=60):
    """pernote.lua's command (CMD: 0, then the value; each its own pass);
    settle: ms of cycles after it"""
    s.an.set_value(s.slot, 1, 0)
    s.run(40)
    s.an.set_value(s.slot, 1, value)
    if settle:
        s.run(settle)


def source_of(an, slot):
    return next(x for x in an.stats()["sources"] if x.get("slot") == slot)


def member_messages(out, kind):
    """{channel: [(frame, value)]} of the member channels' CC 74 (timbre),
    channel pressure (pressure) or bend (pitch: semitones over 48), and the
    channels' note on frames {channel: [frame]}"""
    values, ons = {}, {}
    for f, d in out:
        if not d or d[0] >= 0xF0:
            continue
        ch = d[0] & 15
        if is_on(d):
            ons.setdefault(ch, []).append(f)
        elif kind == "timbre" and d[0] & 0xF0 == 0xB0 and d[1] == 74:
            values.setdefault(ch, []).append((f, d[2] / 127.0))
        elif kind == "pressure" and d[0] & 0xF0 == 0xD0:
            values.setdefault(ch, []).append((f, d[1] / 127.0))
        elif kind == "pitch" and d[0] & 0xF0 == 0xE0:
            values.setdefault(ch, []).append((f, ((d[1] | d[2] << 7) - 8192) / 8192.0 * 48))
    return values, ons


def fit_offset(series, expect, lo=0, hi=4000):
    """the frame offset c (the input's frame to the output's: the latency)
    for which series [(frame, value)] is expect(frame - c) best; (c, the
    largest error then)"""
    best = (None, 99.0)
    for c in range(lo, hi):
        err = max((abs(v - expect(f - c)) for f, v in series), default=99.0)
        if err < best[1]:
            best = (c, err)
    return best


def first_after_on(values, ons):
    """every member channel's values come after its note on (none before
    it: the value made for a note never precedes it)"""
    bad = []
    for ch, series in values.items():
        first_on = min(ons.get(ch, [10 ** 12]))
        bad += [(ch, f) for f, _ in series if f < first_on]
    return bad


def test_per_note(an):
    print("-- per-note modulation (API 26): pernote.lua through a host-I/O port")
    s = Slot(an, 3, PERNOTE)
    s.an_lines = []
    orig = s.lua_lines

    def take():
        logged, _ = s.an.read_log()
        for _, _, text in logged:
            at = text.find("PN ")
            if at >= 0:
                s.an_lines.append(text[at:])
    s.lua_lines = take
    try:
        s.run(400)
        check(any(line == "PN ready true" for line in s.an_lines), "the fixture ready, per-note "
              "modulation there (%s)" % s.an_lines[:2])
        s.ports({"outputs": {"midi1": {"to": "chain", "encoding": "mpe", "mpe": {"release": 2000}}}})
        s.run(100)
        src = lambda: source_of(an, 3)["hostio"]["mpe"]["out"]  # noqa: E731
        stats0 = an.stats()["modulation"]["voices"]

        # two overlapping notes of one key: two voices, two curves, each
        # released by its own off (FIFO: the first's at 400 ms, the second's
        # at 600), the velocity scaling each peak
        command(s, 1)
        u0 = src()["unmatched"]
        start = s.frame
        events = [(0, b"\x90\x3C\x7F"), (150, b"\x90\x3C\x40"), (400, b"\x80\x3C\x00"),
                  (600, b"\x80\x3C\x00")]
        out = s.run(1200, events)
        values, ons = member_messages(out, "timbre")
        chans = sorted(ons)
        check(len(chans) == 2 and all(len(ons[c]) == 1 for c in chans),
              "two notes of key 60: two member channels (%s)" % {c + 1: len(v) for c, v in ons.items()})
        fits = []
        if len(chans) == 2:
            a, b = sorted(chans, key=lambda c: ons[c][0])
            on_a, on_b = start, start + int(0.150 * RATE)
            rel_a, rel_b = 0.400, 0.600 - 0.150
            peak_a, peak_b = 127 / 127.0, 64 / 127.0
            expect_a = lambda f: peak_a * env_level((f - on_a) / RATE, rel_a)  # noqa: E731
            expect_b = lambda f: peak_b * env_level((f - on_b) / RATE, rel_b)  # noqa: E731
            c_a, err_a = fit_offset(values.get(a, []), expect_a)
            c_b, err_b = fit_offset(values.get(b, []), expect_b)
            fits = [(c_a, err_a, len(values.get(a, []))), (c_b, err_b, len(values.get(b, [])))]
            # (the CC's 7 bits: half a step, and a frame's slope)
            # (one latency for both, within this script's cycle jitter: a
            # host-I/O port cycled at real time by a script, each cycle's
            # start its call's time; the JACK test's is the server's)
            check(err_a <= 0.6 / 127 + 0.002 and err_b <= 0.6 / 127 + 0.002 and c_a is not None
                  and c_b is not None and abs(c_a - c_b) <= 48,
                  "each note's own envelope, against the formula at the frames of its values: "
                  "the first (velocity 127) %d values, worst %.4f; the second (64, 150 ms on) %d, "
                  "worst %.4f; one latency for both (%s, %s frames, within a ms)"
                  % (fits[0][2], err_a, fits[1][2], err_b, c_a, c_b))
            print("   per-note curves: latency in -> out %s frames (%.2f ms), worst %.4f / %.4f "
                  "(a CC step %.4f)" % (c_a, (c_a or 0) * 1000.0 / RATE, err_a, err_b, 1 / 127.0))
            peak_seen = max((v for _, v in values.get(b, [])), default=0)
            check(abs(peak_seen - peak_b) <= 1.5 / 127,
                  "the second's peak its velocity's (%.3f, 64/127 = %.3f)" % (peak_seen, peak_b))
            # released by its own off: the first falls from 400 ms while
            # the second still sustains
            mid = start + int(0.500 * RATE) + (c_a or 0)
            fa = [v for f, v in values.get(a, []) if f <= mid]
            fb = [v for f, v in values.get(b, []) if f <= mid]
            ea, eb = expect_a(mid - (c_a or 0)), expect_b(mid - (c_a or 0))
            check(fa and fb and abs(fa[-1] - ea) <= 0.02 and abs(fb[-1] - eb) <= 0.02
                  and ea < 0.5 * peak_a - 0.1,
                  "release by id: at 500 ms the first in its release (%.3f, %.3f), the second "
                  "sustains (%.3f, %.3f)" % (fa[-1] if fa else -1, ea, fb[-1] if fb else -1, eb))
        check(not first_after_on(values, ons), "no value before its note's on on its member channel")
        check(src()["unmatched"] == u0, "every value had its voice (unmatched %d)"
              % (src()["unmatched"] - u0))

        # pitch: the peak +12 semitones (the bend over 48)
        command(s, 3)
        out = s.run(700, [(0, b"\x90\x40\x7F"), (400, b"\x80\x40\x00")])
        values, ons = member_messages(out, "pitch")
        bends = [v for series in values.values() for _, v in series]
        check(bends and abs(max(bends) - 12) <= 0.05 and any(abs(v - 6) <= 0.05 for v in bends),
              "pitch: the member's bend up to +12 semitones at the peak, +6 at the sustain "
              "(%.2f .. %.2f)" % (min(bends) if bends else 0, max(bends) if bends else 0))

        # an LFO from each note's start: two notes 100 ms apart, each its
        # sine from 0.5
        command(s, 4)
        start = s.frame
        out = s.run(700, [(0, b"\x90\x30\x64"), (100, b"\x90\x34\x64"), (500, b"\x80\x30\x00"),
                          (500, b"\x80\x34\x00")])
        values, ons = member_messages(out, "timbre")
        errs = []
        for ch, delay in zip(sorted(ons, key=lambda c: ons[c][0]), (0, 100)):
            on = start + int(delay * RATE / 1000)
            expect = lambda f, on=on: 0.5 + 0.5 * math.sin(2 * math.pi * 4 * (f - on) / RATE)  # noqa: E731
            errs.append(fit_offset(values.get(ch, []), expect)[1])
        check(len(errs) == 2 and max(errs) <= 0.6 / 127 + 0.004,
              "a per-note LFO: each note's sine from its own start (worst %s)"
              % ["%.4f" % e for e in errs])

        # stealing: 16 voices; the 17th note takes the released one, the
        # 18th the oldest
        command(s, 1)
        s0 = an.stats()["modulation"]["voices"]
        keys = list(range(40, 56))
        out = s.run(400, [(i * 5, bytes([0x90, k, 100])) for i, k in enumerate(keys)]
                    + [(120, bytes([0x80, 44, 0])), (150, bytes([0x90, 56, 100])),
                       (160, bytes([0x90, 57, 100]))])
        s.an_lines = []
        command(s, 10)
        line = next((x for x in s.an_lines if x.startswith("PN voices")), "")
        held = [int(w.split("/")[0]) for w in line.split()[2:]]
        s1 = an.stats()["modulation"]["voices"]
        check(len(held) == 16 and 44 not in held and 40 not in held and held[-2:] == [56, 57],
              "stealing: 16 voices, the 17th note took the released voice (44), the 18th the "
              "oldest (40): %s" % held)
        check(s1["stolen"] - s0["stolen"] == 2, "two voices stolen (%d)" % (s1["stolen"] - s0["stolen"]))
        # (All Notes Off: the voices released; their release over before
        # the next)
        s.run(600, [(0, bytes([0xB0, 123, 0]))])

        # the notes the preset sends ("out"): two of key 60, played by its
        # script at once and stamped 80 ms ahead (midi.at)
        for value, what in ((5, "sent at once"), (6, "stamped 80 ms ahead")):
            u0 = src()["unmatched"]
            command(s, value, settle=0)
            out = s.run(1100)
            values, ons = member_messages(out, "timbre")
            chans = sorted(ons)
            ok = len(chans) == 2 and all(values.get(c) for c in chans)
            check(ok and not first_after_on(values, ons) and src()["unmatched"] == u0,
                  "\"out\" (%s): two notes of one key, each its own curve on its member channel "
                  "(%s), none before its note, none unmatched (%d)"
                  % (what, {c + 1: len(values.get(c, [])) for c in chans}, src()["unmatched"] - u0))

        # plain: pressure as poly pressure on the note's key, timbre dropped
        s.ports({"outputs": {"midi1": {"to": "chain", "encoding": "plain"}}})
        s.run(100)
        command(s, 2)
        out = s.run(600, [(0, b"\x90\x3C\x7F"), (300, b"\x80\x3C\x00")])
        poly = [d[2] for _, d in out if d[0] == 0xA0 and d[1] == 60]
        check(len(poly) > 20 and max(poly) >= 126 and any(abs(v - 64) <= 1 for v in poly),
              "plain: the pressure envelope as poly pressure on key 60 (%d, up to %d)"
              % (len(poly), max(poly) if poly else 0))
        dropped0 = source_of(an, 3)["hostio"]["expressionDropped"]
        command(s, 1)
        out = s.run(400, [(0, b"\x90\x3C\x7F"), (300, b"\x80\x3C\x00")])
        dropped = source_of(an, 3)["hostio"]["expressionDropped"] - dropped0
        check(not any(d[0] & 0xF0 == 0xB0 and d[1] == 74 for _, d in out) and dropped > 20,
              "plain: timbre dropped and counted (%d)" % dropped)
        s.ports({"outputs": {"midi1": {"to": "chain", "encoding": "mpe"}}})
        command(s, 99)
        st = an.stats()["modulation"]
        v = st["voices"]
        check(v["started"] > stats0["started"] and v["released"] > stats0["released"]
              and v["freed"] > stats0["freed"] and v["values"] > stats0["values"],
              "anton_stats \"modulation\" \"voices\": %s" % json.dumps(v))
    finally:
        s.lua_lines = orig
        s.close()
    return fits


def test_per_note_preset(an):
    print("-- the Per-Note Envelope preset, encoded mpe (each layout)")
    for slot, layout, widget in ((4, "mk2", 40), (5, "mini", 240)):
        an.source_layout(slot, layout)
        s = Slot(an, slot, PER_NOTE_ENV)
        texts = []
        s.lua_lines = lambda: texts.extend(t for _, _, t in an.read_log()[0])
        try:
            s.run(400)
            s.ports({"outputs": {"midi1": {"to": "chain", "encoding": "mpe",
                                           "mpe": {"release": 2000}}}})
            s.run(100)
            out = s.run(1200, [(0, b"\x90\x3C\x7F"), (200, b"\x90\x3C\x50"),
                               (500, b"\x80\x3C\x00"), (700, b"\x80\x3C\x00")])
            an.request_paint(slot, widget)
            s.run(100)
            values, ons = member_messages(out, "timbre")
            check(len(ons) == 2 and all(len(values.get(c, [])) > 10 for c in ons)
                  and not first_after_on(values, ons),
                  "%s: two notes of one key in, each its own timbre envelope on its member "
                  "channel (%s)" % (layout, {c + 1: len(values.get(c, [])) for c in ons}))
            errors = [t for t in texts if "attempt to" in t or "traceback" in t
                      or "runLuaString: error" in t or "Needs Anton" in t]
            check(not errors, "%s: no Lua error, its widget painted (%s)" % (layout, errors[:2]))
        finally:
            s.close()
            an.source_layout(slot, "auto")


# --- parents followed (API 27) and one note on per id ---

MCM = [(0, b"\xB0\x65\x00"), (0, b"\xB0\x64\x06"), (0, b"\xB0\x06\x0F")]


def bend14(semitones, bend_range=48):
    return max(0, min(16383, int(round(8192 + semitones / bend_range * 8192))))


def bend_bytes(ch, semitones):
    v = bend14(semitones)
    return bytes([0xE0 | ch, v & 0x7F, v >> 7])


def glide(ch, t0, t1, st0, st1, step=10):
    """a member channel's bends from st0 to st1 semitones, every step ms
    from t0 to t1: [(ms, bytes)]"""
    out = []
    n = int((t1 - t0) / step)
    for i in range(n + 1):
        out.append((t0 + i * step, bend_bytes(ch, st0 + (st1 - st0) * i / n)))
    return out


def children_of(out, key):
    """the note ons of key out and their offs: [(channel, on frame, off
    frame)] in order"""
    kids, open_ = [], {}
    for f, d in out:
        if is_on(d) and d[1] == key:
            open_[d[0] & 15] = len(kids)
            kids.append([d[0] & 15, f, None])
        elif is_off(d) and d[1] == key and (d[0] & 15) in open_:
            kids[open_.pop(d[0] & 15)][2] = f
    return kids


def channel_values(out, ch, status):
    """[(frame, index in out, value)] of a member channel's bends (14 bits),
    pressure or CC 74"""
    vals = []
    for i, (f, d) in enumerate(out):
        if not d or d[0] >= 0xF0 or d[0] & 15 != ch:
            continue
        if status == 0xE0 and d[0] & 0xF0 == 0xE0:
            vals.append((f, i, d[1] | d[2] << 7))
        elif status == 0xD0 and d[0] & 0xF0 == 0xD0:
            vals.append((f, i, d[1]))
        elif status == 0xB0 and d[0] & 0xF0 == 0xB0 and d[1] == 74:
            vals.append((f, i, d[2]))
    return vals


def value_after(out, ch, status, frame, index):
    """the channel's value right after message index (at frame): the last
    one at that frame after it, else before it"""
    vals = channel_values(out, ch, status)
    after = [v for f, i, v in vals if f == frame and i > index]
    if after:
        return after[-1]
    before = [v for f, i, v in vals if i < index]
    return before[-1] if before else None


def parent_off(inputs, start, ch_in):
    """the frame of the parent's note off"""
    return next((start + int(round(t * RATE / 1000.0)) for t, d in inputs
                 if d[0] == 0x80 | ch_in), 10 ** 12)


def follow_checks(name, out, inputs, key, start, ch_in, amount=1.0):
    """the children of key out made while their parent sounds against its
    expressions in (on member channel ch_in, (frame, bytes)): each child's
    bends at the parent's frames with the parent's values (times amount; a
    value the channel has already is not sent again) -> (children, bends
    compared, worst, missing)"""
    ended = parent_off(inputs, start, ch_in)
    kids = [k for k in children_of(out, key) if k[2] is not None and k[1] < ended]
    parent = [(start + int(round(t * RATE / 1000.0)), d) for t, d in inputs]
    pbends = [(f, ((d[1] | d[2] << 7) - 8192) / 8192.0 * 48) for f, d in parent
              if d[0] == 0xE0 | ch_in]
    compared, worst, missing = 0, 0.0, []
    for ch, on, off in kids:
        series = channel_values(out, ch, 0xE0)
        mine = {f: v for f, _, v in series}
        for f, st in pbends:
            if on < f < off:
                compared += 1
                want = bend14(st * amount)
                got = mine.get(f)
                before = [v for g, _, v in series if g < f]
                if got is None and (before[-1] if before else 8192) == want:
                    continue  # (the channel has it)
                if got is None:
                    missing.append((ch + 1, f - start))
                else:
                    worst = max(worst, abs(got - want))
    return kids, compared, worst, missing


def test_arp_follow(an):
    print("-- MPE Arp (API 27): the engine's arp, its notes following the held note")
    s = Slot(an, 6, ARP)
    texts = []
    s.lua_lines = lambda: texts.extend(t for _, _, t in an.read_log()[0])
    try:
        s.run(400)
        an.set_value(6, 1, 10)   # Rate: 10 steps a second
        an.set_value(6, 2, 50)   # Gate 50 %
        s.ports({"outputs": {"midi1": {"to": "chain", "encoding": "mpe"}}})
        s.run(100)
        f0 = source_of(an, 6)["hostio"]["follow"]
        start = s.frame
        # the held note on member channel 2: pressure, then a glide of two
        # semitones up while the arp plays it, back, and its off
        inputs = (MCM + [(20, b"\x91\x3C\x64"), (40, b"\xD1\x40")]
                  + glide(1, 150, 650, 0, 2) + glide(1, 700, 900, 2, -1) + [(1000, b"\x81\x3C\x00")])
        out = s.run(1300, inputs)
        kids, compared, worst, missing = follow_checks("arp", out, inputs, 60, start, 1)
        check(len(kids) >= 8 and len({k[0] for k in kids}) >= 2,
              "the arp's notes (C4, 10 a second) on member channels: %d (%s)"
              % (len(kids), sorted({k[0] + 1 for k in kids})))
        ons = [k[1] for k in kids]
        gaps = [b - a for a, b in zip(ons, ons[1:])]
        # (placed by their times on CLOCK_MONOTONIC: a frame's time is the
        # cycle's as this script's cycles keep to real time, a few frames of
        # jitter; the JACK test's are the server's)
        check(gaps and all(abs(g - 4800) <= 8 for g in gaps),
              "the arp's steps 100 ms apart (4800 frames, at most 8 off: %s)" % sorted(set(gaps)))
        check(compared >= 30 and not missing and worst <= 1,
              "the held note's glide on its arp notes: every parent bend while a child sounds "
              "(%d) on the child's member channel at the parent's frame, worst %d LSB (missing %s)"
              % (compared, worst, missing[:4]))
        # starting values: the parent's bend and pressure right after each
        # child's note on
        bad = []
        pbend = [(start + int(round(t * RATE / 1000.0)), ((d[1] | d[2] << 7) - 8192) / 8192.0 * 48)
                 for t, d in inputs if d[0] == 0xE1]
        ppress = [(start + int(round(t * RATE / 1000.0)), d[1]) for t, d in inputs if d[0] == 0xD1]
        for ch, on, off in kids:
            idx = next(i for i, (f, d) in enumerate(out) if f == on and is_on(d) and d[0] & 15 == ch)
            st = [v for f, v in pbend if f <= on]
            want = bend14(st[-1]) if st else 8192
            got = value_after(out, ch, 0xE0, on, idx)
            pr = value_after(out, ch, 0xD0, on, idx)
            pw = [v for f, v in ppress if f <= on]
            if (got if got is not None else 8192) != want or (pr or 0) != (pw[-1] if pw else 0):
                bad.append((ch + 1, on - start, got, want, pr))
        check(not bad, "each arp note starts with the held note's bend and pressure, right after "
              "its note on (%d; wrong: %s)" % (len(kids), bad[:3]))
        f1 = source_of(an, 6)["hostio"]["follow"]
        # (a step made within the lookahead before the release, sent before
        # it came: no parent life left to follow)
        late = [k for k in children_of(out, 60) if k[1] >= parent_off(inputs, start, 1)]
        check(len(late) <= 1 and all(k[2] == k[1] for k in late),
              "after the release at most a step the engine made before it (its note off at once: "
              "%s)" % [(k[1] - start, k[2] - start) for k in late])
        check(f1["children"] - f0["children"] == len(kids) and f1["passed"] > f0["passed"]
              and f1["full"] == f0["full"] and f1["overflow"] == 0,
              "anton_stats \"follow\": %s" % json.dumps(f1))
        print("   arp follow: %d notes, %d parent bends compared, worst %d LSB" % (
            len(kids), compared, worst))
        errors = [t for t in texts if "attempt to" in t or "traceback" in t
                  or "runLuaString: error" in t]
        check(not errors, "no Lua error (%s)" % errors[:2])
        return len(kids), compared, worst
    finally:
        s.close()


def test_follow_fixture(an):
    print("-- following parents (API 27): the Lua API and patterns (tests/fixtures/follow)")
    s = Slot(an, 7, FOLLOW)
    s.run(400)
    s.ports({"outputs": {"midi1": {"to": "chain", "encoding": "mpe", "mpe": {"release": 50}}}})
    s.run(100)

    def play(mode, extra=(), length=500):
        command(s, mode)
        start = s.frame
        inputs = (MCM + [(20, b"\x91\x3C\x64"), (30, b"\xD1\x30"), (30, b"\xB1\x4A\x50")]
                  + glide(1, 100, 400, 0, 3) + list(extra) + [(length, b"\x81\x3C\x00")])
        out = s.run(length + 200, inputs)
        return start, inputs, out

    results = {}
    try:
        for mode, what, amount in ((1, "midi.parent(id, {follow = true})", 1.0),
                                   (2, "follow = {\"pitch\"}, amount = 0.5", 0.5),
                                   (5, "a pattern's follow = true (free running)", 1.0)):
            start, inputs, out = play(mode)
            kids, compared, worst, missing = follow_checks(what, out, inputs, 72, start, 1, amount)
            check(kids and compared >= 10 and not missing and worst <= 1,
                  "%s: the parent's bends on its child at the parent's frames (x %.1f): %d "
                  "compared, worst %d LSB, missing %s" % (what, amount, compared, worst, missing[:3]))
            chans = {k[0] for k in kids}
            press = [v for ch in chans for _, _, v in channel_values(out, ch, 0xD0)]
            timbre = [v for ch in chans for _, _, v in channel_values(out, ch, 0xB0)]
            if mode == 2:
                check(not any(press) and not any(v != 64 for v in timbre),
                      "%s: pressure and timbre not followed (%s, %s)" % (what, press[:3], timbre[:3]))
            else:
                check(0x30 in press and 0x50 in timbre,
                      "%s: the parent's pressure and timbre on the child (%s, %s)"
                      % (what, sorted(set(press)), sorted(set(timbre))))
            results[mode] = (compared, worst)
        for mode, what in ((3, "midi.parent(id) (Lua's default)"),
                           (4, "midi.parent(id, {replay = true})"),
                           (6, "a pattern's default")):
            start, inputs, out = play(mode)
            kids = children_of(out, 72)
            bends = [v for k in kids for _, _, v in channel_values(out, k[0], 0xE0) if v != 8192]
            check(kids and not bends, "%s: the child plays, nothing followed (%d children, %d "
                  "bends)" % (what, len(kids), len(bends)))
        # combined with the child's own per-note envelope: pitch adds (its
        # +12 sustain and the parent's +3), its own pressure wins
        start, inputs, out = play(7, length=700)
        kids = children_of(out, 72)
        last = [[x for x in channel_values(out, k[0], 0xE0) if x[0] < k[2]] for k in kids]
        final = [((v[-1][2] - 8192) / 8192.0 * 48) if v else None for v in last]
        check(kids and all(f is not None and abs(f - 15) <= 0.01 for f in final),
              "a child's own pitch envelope (+12) and its parent's bend (+3) add: %s semitones"
              % ["%.3f" % f for f in final if f is not None])
        start, inputs, out = play(8, length=600)
        kids = children_of(out, 72)
        press = [[x for x in channel_values(out, k[0], 0xD0) if x[0] < k[2]] for k in kids]
        tail = [v[-1][2] if v else None for v in press]
        check(kids and all(t == 127 for t in tail),
              "its own pressure envelope wins over the parent's pressure (the last %s, the "
              "parent's 48)" % tail)
        # plain: the parent's pressure as the child's poly pressure, pitch
        # dropped and counted
        s.ports({"outputs": {"midi1": {"to": "chain", "encoding": "plain"}}})
        s.run(100)
        d0 = source_of(an, 7)["hostio"]["expressionDropped"]
        start, inputs, out = play(1)
        poly = [d for _, d in out if d[0] == 0xA0 and d[1] == 72]
        dropped = source_of(an, 7)["hostio"]["expressionDropped"] - d0
        check(any(d[2] == 0x30 for d in poly) and dropped >= 20
              and not any(d[0] & 0xF0 == 0xE0 for _, d in out),
              "plain: the parent's pressure as the child's poly pressure (%d), pitch and timbre "
              "dropped and counted (%d)" % (len(poly), dropped))
    finally:
        s.close()
    return results


def test_dedupe(an):
    print("-- one note on per id (API 27): a forwarded note on two outputs into one chain")
    s = Slot(an, 8, THRUIDS)
    try:
        s.run(300)
        # the router forwards Port 1 in to MIDI 1 and USB HOST 1: both to
        # the chain
        s.ports({"merge": True, "outputs": {"midi1": {"to": "chain", "encoding": "mpe"},
                                             "usbhost1": {"to": "chain", "encoding": "mpe"}}})
        s.run(100)
        d0 = source_of(an, 8)["hostio"]["dedupe"]
        out = s.run(600, MCM + [(20, b"\x91\x3C\x64"), (60, b"\xD1\x40")]
                    + glide(1, 100, 300, 0, 1) + [(400, b"\x81\x3C\x00")])
        ons = [d for _, d in out if is_on(d)]
        offs = [d for _, d in out if is_off(d)]
        d1 = source_of(an, 8)["hostio"]["dedupe"]
        check(len(ons) == 1 and len(offs) == 1,
              "encoded mpe: the note one voice (one note on, one off: %s, %s)"
              % ([hexes(d) for d in ons], [hexes(d) for d in offs]))
        check(d1["ons"] - d0["ons"] == 1 and d1["offs"] - d0["offs"] == 1,
              "anton_stats \"dedupe\": the copy's note on and off dropped (%s)" % json.dumps(d1))
        # plain to the chain: as before (a MIDI 1.0 stream: no ids)
        s.ports({"merge": True, "outputs": {"midi1": {"to": "chain", "encoding": "plain"},
                                             "usbhost1": {"to": "chain", "encoding": "plain"}}})
        s.run(100)
        out = s.run(300, [(20, b"\x90\x3C\x64"), (100, b"\x80\x3C\x00")])
        check(len([d for _, d in out if is_on(d)]) == 2,
              "plain: both copies as the router sends them (no ids to keep apart)")
    finally:
        s.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--fixture", action="append")
    parser.add_argument("--per-note", action="store_true",
                        help="only the per-note checks (API 26)")
    parser.add_argument("--follow", action="store_true",
                        help="only the parent-following and dedupe checks (API 27)")
    args = parser.parse_args()
    an = z.anton(args.lib)
    check(an.libanton.anton_api_version() >= 27, "API 27 or later")
    work = tempfile.mkdtemp(prefix="mpe_test.")
    an.create(work, transport=z.ANTON_TRANSPORT_JACK)
    slots = []
    if args.per_note or args.follow:
        try:
            if args.per_note:
                test_per_note(an)
                test_per_note_preset(an)
            if args.follow:
                test_arp_follow(an)
                test_follow_fixture(an)
                test_dedupe(an)
        finally:
            an.destroy()
        print("%d failed" % len(failures) if failures else "all passed")
        return 1 if failures else 0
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
            e.close()
            slots.remove(e)
            test_per_note(an)
            test_per_note_preset(an)
            test_arp_follow(an)
            test_follow_fixture(an)
            test_dedupe(an)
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
