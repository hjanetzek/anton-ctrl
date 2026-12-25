#!/usr/bin/env python3
"""mpe_jack_test.py - MPE in and out through sources' JACK clients
(docs/mpe-plan.md B4; tests/mpe_test.py is the same through host-I/O ports,
without JACK). build/jacktest plays the streams into a client's Port 1 in at
their frames (--play) and reads its midi_out with each event's frame and its
time on the server's clock (--times):

- tests/fixtures/mpe/*.json into tests/fixtures/mpethru (the zones from the
  MCM): Lua's notes, ids and expressions as the fixture's; out encoded mpe
  (the setup when the port map turns it on), read back with the fixtures'
  model: every note on a member channel, its expressions as they came in;
- Expressive Steps encoded mpe on the JACK transport (jacktest the timebase
  master at 120 BPM): its note ons on member channels, each on the 1/16
  grid of the transport (frames; pattern_test.py's bounds: within 1 ms, the
  median 0.1 ms), the worst offset reported (T5's figure);
  bends, pressure and CC 74 on the notes' member channels;
- Echo encoded mpe, an MPE note in (member channel 2, its pressure): the
  note and its echoes on member channels, each with the pressure
  replayed; the echoes' onsets apart by the delay (250 ms) on the server's
  clock, the spread reported;
- the standalone (build/anton --midi jack --mpe-out port1, mpethru loaded): an
  MPE stream in (decoded at the firmware's delivery, no ids from the JACK
  client), out encoded mpe: the notes on member channels with their
  expressions;
- Per-Note Envelope (API 26) encoded mpe, its target pitch (+12 semitones at
  the peak): two overlapping A4s into Port 1 (the thru keeps their ids),
  each its own pitch envelope as its member channel's bends against the
  formula at their frames, one frame-exact latency for both, each bend on
  the 1 ms grid on the server's clock;
- MPE Arp (API 27: the engine's arp) encoded mpe, an MPE note held and
  gliding: every arp note on its member channel, the held note's bends on
  each arp note sounding at the held note's frames plus one latency, the
  same for every bend (frame-accurate: the audio thread passes them on in
  the cycle they came in), each arp note starting with the held note's bend;
- with a real MPE synth when the VM has one (Surge XT's LV2 under jalv, the
  zynthian image's surge-xt-lv2 and zynthian-jalv): its audio recorded
  (build/jackrec): mpethru's MPE out plays it (a note held, then its own
  member channel's bend of +12 semitones over a 24-semitone range: the
  pitch measured before and after, an octave apart if the synth takes the
  MCM and RPN 0; a plain synth would bend it 1 semitone), Expressive Steps
  and Echo sound (energy at the notes' times); Per-Note Envelope's two A4s
  each at its own envelope's sustain pitch, by its velocity; MPE Arp over a
  held A4 gliding an octave up: its notes at 440 Hz before the glide and at
  880 Hz after it.

    tests/mpe_jack_test.py --jack [--lib build/libanton.so] [--no-synth]

Without --jack: a skip (77). JACK tests run in the test VM
(tools/vm-test.sh mpe), never on a host with the owner's audio setup.
"""
import argparse
import array
import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
sys.path.insert(0, str(HERE))
import anton as z  # noqa: E402
import mpe_test as mt  # noqa: E402

JACKTEST = REPO / "build" / "jacktest"
JACKREC = REPO / "build" / "jackrec"
RATE = 48000
BPM = 120
check = mt.check
hexes = mt.hexes


def build_tools():
    ok = True
    for tool, source, libs in ((JACKTEST, HERE / "tools" / "jacktest.c", ["-ljack", "-lm"]),
                               (JACKREC, HERE / "tools" / "jackrec.c", ["-ljack"])):
        if tool.exists() and tool.stat().st_mtime >= source.stat().st_mtime:
            continue
        tool.parent.mkdir(parents=True, exist_ok=True)
        ok = subprocess.run(["cc", "-O2", "-o", str(tool), str(source)] + libs).returncode == 0 and ok
    return ok


class Jack:
    """a jacktest run: its lines parsed"""

    def __init__(self, an, target, args, seconds, during=None):
        self.process = subprocess.Popen([str(JACKTEST), target, "--seconds", str(seconds), "--wait",
                                         "20"] + [str(a) for a in args], stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, text=True)
        self.lines = []
        t0 = time.monotonic()
        done = set()
        while self.process.poll() is None:
            for at, call in (during or []):
                if at not in done and time.monotonic() - t0 >= at:
                    done.add(at)
                    call()
            logged, _ = an.read_log()
            for _, _, text in logged:
                i = text.find("MPE ")
                if i >= 0:
                    self.lines.append(text[i:])
            time.sleep(0.02)
        out, err = self.process.communicate()
        logged, _ = an.read_log()
        for _, _, text in logged:
            i = text.find("MPE ")
            if i >= 0:
                self.lines.append(text[i:])
        self.rate, self.period = RATE, 256
        self.events, self.played, self.acts = [], [], {}
        last = None
        for line in out.splitlines():
            p = line.split()
            if p[:1] == ["rate"]:
                self.rate = int(p[1])
                self.period = int(p[3]) if len(p) > 3 else 256
            elif p[:1] == ["ev"]:
                last = {"frame": int(p[1]), "tframe": int(p[2]), "rolling": p[3] == "1",
                        "data": bytes(int(x, 16) for x in p[4:]), "us": None}
                self.events.append(last)
            elif p[:1] == ["et"] and last is not None:
                last["us"] = int(p[1])
            elif p[:1] == ["pl"]:
                self.played.append((int(p[1]), bytes(int(x, 16) for x in p[2:])))
            elif p[:1] == ["act"]:
                self.acts[" ".join(p[2:])] = int(p[1])
        self.error = err.strip()


def play_file(events, path):
    with open(path, "w") as f:
        for t, data in events:
            f.write("%.3f %s\n" % (t, data.hex()))


# --- the fixtures through mpethru's JACK client ---

def test_fixtures(an, work, first):
    names = sorted(p.stem for p in mt.FIXTURES.glob("*.json"))
    for k, name in enumerate(names):
        fx = json.loads((mt.FIXTURES / (name + ".json")).read_text(encoding="utf-8"))
        print("-- JACK, %s" % name)
        events = [(t, bytes.fromhex(h)) for t, h in fx["events"]]
        path = os.path.join(work, name + ".play")
        play_file(events, path)
        during = []
        if k == 0:
            # the setup as the port map turns mpe on (jacktest reading)
            an.source_ports(0, json.dumps({"outputs": {"usbdev1": {"to": "chain", "encoding": "plain"}}}))
            during = [(0.4, lambda: an.source_ports(0, json.dumps(
                {"outputs": {"usbdev1": {"to": "chain", "encoding": "mpe"}}})))]
        last = max(t for t, _ in events)
        run = Jack(an, "anton-mpe-thru", ["--times", "--play", path, "0.8:play"],
                   1.2 + last / 1000.0 + 0.4, during)
        if not check(run.played, "%s: jacktest played the stream (%s)" % (name, run.error[-200:])):
            continue
        notes, stray = mt.parse_lines(run.lines)
        want = fx["notes"]
        check([(n["key"], n["channel"], n["velocity"]) for n in notes]
              == [(n["key"], n["channel"], n["velocity"]) for n in want],
              "%s: the notes in order (%d)" % (name, len(want)))
        ok = all(mt.same_values(n["expr"], [(kk, v) for _, kk, v in w["expression"]], 1.5e-3)
                 for n, w in zip(notes, want)) and len(notes) == len(want)
        check(ok and not stray, "%s: each note's expressions as the fixture's, none stray" % name)
        out = [(e["frame"], e["data"]) for e in run.events]
        if k == 0:
            check(mt.setup_of(out, 0, 15, 48, 2), "%s: the setup when the port map turns mpe on"
                  % name)
        music = [(f, d) for f, d in out if d and d[0] < 0xF0]
        _, back = mt.read_back(music, run.played[0][0])
        check([(n["key"], n["velocity"]) for n in back] == [(n["key"], n["velocity"]) for n in want]
              and all(2 <= n["channel"] <= 16 for n in back),
              "%s, out: the notes on member channels (%d)" % (name, len(back)))
        ok = all(mt.same_values(mt.changes([(kk, v) for _, kk, v in n["expression"]]),
                                mt.changes([(kk, v) for _, kk, v in w["expression"]]), 0.006)
                 for n, w in zip(back, want))
        check(ok, "%s, out: each note's expressions as they came in" % name)
        # the thru's latency (in -> firmware -> out): not frame-exact (the
        # firmware thread's), reported
        ons_in = [f for f, d in run.played if mt.is_on(d)]
        ons_out = [f for f, d in music if mt.is_on(d)]
        if ons_in and len(ons_in) == len(ons_out):
            lat = [(o - i) * 1000.0 / run.rate for i, o in zip(ons_in, ons_out)]
            print("   thru latency %.2f .. %.2f ms (%d notes)" % (min(lat), max(lat), len(lat)))


# --- the presets on the JACK transport ---

def mpe_out(an, jackname):
    for source in an.stats()["sources"]:
        if source.get("jackname") == jackname and "mpe" in source.get("jack", {}):
            return source["jack"]["mpe"]["out"]
    return {}


def test_steps(an):
    print("-- JACK, Expressive Steps encoded mpe on the transport")
    out0 = mpe_out(an, "anton-mpe-steps")
    run = Jack(an, "anton-mpe-steps", ["--master", BPM, "--no-input", "--times", "0.5:start",
                                       "4.5:stop"], 5.5)
    out1 = mpe_out(an, "anton-mpe-steps")
    sent = out1.get("expressions", 0) - out0.get("expressions", 0)
    unmatched = out1.get("unmatched", 0) - out0.get("unmatched", 0)
    # (API 26: the timbre LFO made ahead to the notes sounding at each time,
    # an expression before its note's on waiting for it; API 25: ~12 %)
    check(sent > 100 and unmatched == 0, "every expression had its note's voice: %d sent, %d "
          "unmatched, %d waited for their note's on" % (sent, unmatched,
                                                       out1.get("waited", 0) - out0.get("waited", 0)))
    ons = [e for e in run.events if mt.is_on(e["data"]) and e["rolling"]]
    check(len(ons) >= 12 and all(1 <= (e["data"][0] & 15) <= 15 for e in ons),
          "its notes on member channels (%d ons)" % len(ons))
    grid = run.rate * 60.0 / BPM / 4
    beat = run.rate * 60.0 / BPM
    offsets = [(e["tframe"] / grid - round(e["tframe"] / grid)) * grid for e in ons
               if e["tframe"] >= beat]
    worst = max((abs(o) for o in offsets), default=99)
    median = sorted(offsets)[len(offsets) // 2] if offsets else 99
    # (pattern_test.py's bounds for the JACK transport: within 1 ms of the
    # grid, the median within 0.1 ms; the master's BBT in ticks of 12.5
    # frames at 120 BPM)
    check(len(offsets) >= 8 and worst < 0.001 * run.rate and abs(median) <= 0.0001 * run.rate,
          "each onset on the transport's 1/16 grid: worst %.2f frames (%.1f us), median %.2f, "
          "of %d (within 1 ms, the median 0.1 ms: pattern_test's)"
          % (worst, worst * 1e6 / run.rate, median, len(offsets)))
    chans = {e["data"][0] & 15 for e in ons}
    member = [e["data"] for e in run.events if e["data"] and e["data"][0] < 0xF0
              and (e["data"][0] & 15) in chans]
    bends = sum(1 for d in member if d[0] & 0xF0 == 0xE0 and (d[1] | d[2] << 7) != 8192)
    press = sum(1 for d in member if d[0] & 0xF0 == 0xD0 and d[1] > 0)
    timbre = sum(1 for d in member if d[0] & 0xF0 == 0xB0 and d[1] == 74)
    check(bends and press and timbre, "bends %d, pressure %d, CC 74 %d on the notes' member "
          "channels" % (bends, press, timbre))
    return {"ons": len(offsets), "worstFrames": worst, "medianFrames": median,
            "expressions": sent, "unmatched": unmatched}


def test_echo(an, work):
    print("-- JACK, Echo encoded mpe, an MPE note in")
    path = os.path.join(work, "echo.play")
    play_file([(0, b"\xB0\x65\x00"), (0, b"\xB0\x64\x06"), (0, b"\xB0\x06\x0F"),
               (20, b"\x91\x3C\x64"), (60, b"\xD1\x40"), (150, b"\x81\x3C\x00")], path)
    run = Jack(an, "anton-mpe-echo", ["--times", "--play", path, "0.8:play"], 3.0)
    ons = [e for e in run.events if mt.is_on(e["data"])]
    check(len(ons) >= 3 and len({e["data"][0] & 15 for e in ons}) == len(ons),
          "the note and its echoes on their own member channels (%s)"
          % [hexes(e["data"]) for e in ons])
    press = [e["data"] for e in run.events if e["data"][0] & 0xF0 == 0xD0 and e["data"][1] == 0x40]
    check({d[0] & 15 for d in press} >= {e["data"][0] & 15 for e in ons},
          "the note's pressure replayed on each echo's member channel")
    gaps = []
    if len(ons) >= 3 and all(e["us"] for e in ons):
        gaps = [(ons[i + 1]["us"] - ons[i]["us"]) / 1000.0 for i in range(1, len(ons) - 1)]
        spread = max(abs(g - 250.0) for g in gaps)
        check(spread <= 0.1, "the echoes 250 ms apart on the server's clock: %s ms (within 0.1)"
              % ["%.3f" % g for g in gaps])
        frames = [ons[i + 1]["frame"] - ons[i]["frame"] for i in range(1, len(ons) - 1)]
        print("   echo onsets apart: %s ms (server clock), %s frames" % (
            ["%.3f" % g for g in gaps], frames))
    return gaps


# --- the standalone ---

def test_standalone(work):
    print("-- JACK, the standalone: --mpe-out port1, an MPE stream in")
    anton = REPO / "build" / "anton"
    if not anton.exists():
        print("SKIP the standalone: no build/anton")
        return
    import select
    import socket
    port = 48000 + os.getpid() % 1000
    log = open(os.path.join(work, "standalone.log"), "w")
    process = subprocess.Popen([str(anton), "--instance", os.path.join(work, "sa"), "--port",
                                str(port), "--midi", "jack", "--client-name", "anton-sa-mpe",
                                "--load", str(mt.THRU), "--mpe-out", "port1"],
                               stdout=subprocess.PIPE, stderr=log, text=True)
    try:
        ready = None
        end = time.time() + 60
        while time.time() < end and ready is None:
            r, _, _ = select.select([process.stdout], [], [], 0.2)
            if r:
                line = process.stdout.readline()
                if not line:
                    break
                ready = line if line.startswith("ready ") else None
        if not check(ready is not None, "the standalone ready"):
            return
        time.sleep(1.0)
        fx = json.loads((mt.FIXTURES / "lower_zone.json").read_text(encoding="utf-8"))
        events = [(t, bytes.fromhex(h)) for t, h in fx["events"]]
        path = os.path.join(work, "sa.play")
        play_file(events, path)

        class NoLog:
            def read_log(self):
                return [], False
        run = Jack(NoLog(), "anton-sa-mpe", ["--times", "--play", path, "0.8:play"], 2.0)
        music = [(e["frame"], e["data"]) for e in run.events if e["data"] and e["data"][0] < 0xF0]
        _, back = mt.read_back(music)
        want = fx["notes"]
        check([(n["key"], n["velocity"]) for n in back] == [(n["key"], n["velocity"]) for n in want]
              and all(2 <= n["channel"] <= 16 for n in back),
              "standalone: the notes on member channels (%s)" % [(n["key"], n["channel"]) for n in back])
        ok = all(mt.same_values(mt.changes([(k, v) for _, k, v in n["expression"]]),
                                mt.changes([(k, v) for _, k, v in w["expression"]]), 0.006)
                 for n, w in zip(back, want)) and len(back) == len(want)
        check(ok, "standalone: each note's expressions (decoded at the firmware's delivery) out "
              "on its member channel")
    finally:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.sendto(b"quit", ("127.0.0.1", port))
        s.close()
        try:
            process.wait(timeout=20)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=10)
        log.close()


# --- per-note modulation (API 26) through a source's JACK client ---

PNE_CLIENT = "anton-mpe-pne"
PNE_PITCH = 7  # Per-Note Envelope's Target control (0 timbre, 1 pressure, 2 pitch)


def pne_play(path):
    """two A4s, overlapping: the first (velocity 127) at 100 ms, the second
    (64) at 1100 ms, the first's off (FIFO) at 1300, the second's at 2900"""
    play_file([(100, b"\x90\x45\x7F"), (1100, b"\x90\x45\x40"), (1300, b"\x80\x45\x00"),
               (2900, b"\x80\x45\x00")], path)


# the preset's defaults (tools/make_presets.py per_note_envelope): Attack 400,
# Decay 650, Sustain 60 %, Release 700 (common.lua's seconds()), Velocity 50 %,
# Range +12 semitones
def pne_seconds(x):
    return 0.001 * 10000 ** (x / 1000.0)


PNE_ENV = (pne_seconds(400), pne_seconds(650), 0.6, pne_seconds(700))


def pne_pitch(t, velocity, released=None):
    a, d, sus, r = PNE_ENV
    peak = 1 - 0.5 + 0.5 * velocity / 127.0
    return 12 * peak * mt.env_level(t, released, a, d, sus, r)


def test_per_note_jack(an, work):
    print("-- JACK, Per-Note Envelope (pitch, +12 st) encoded mpe: two overlapping A4s")
    path = os.path.join(work, "pne.play")
    pne_play(path)
    run = Jack(an, PNE_CLIENT, ["--times", "--play", path, "0.8:play"], 5.0)
    ons = [(i, e) for i, e in enumerate(run.events) if mt.is_on(e["data"])]
    played = [(f, d) for f, d in run.played if mt.is_on(d)]
    chans = [e["data"][0] & 15 for _, e in ons]
    if not check(len(ons) == 2 and len(set(chans)) == 2 and len(played) == 2,
                 "two notes of one key: two member channels (%s)" % [hexes(e["data"]) for _, e in ons]):
        return {}
    offs_in = [f for f, d in run.played if mt.is_off(d)]
    result = {}
    latencies, worst = [], []
    grid = []
    for (i, on), (f_in, d_in), off_in in zip(ons, played, offs_in):
        ch = on["data"][0] & 15
        bends = [(e["frame"], ((e["data"][1] | e["data"][2] << 7) - 8192) / 8192.0 * 48, e["us"])
                 for e in run.events[i + 1:] if e["data"][0] == 0xE0 | ch]
        velocity = d_in[2]
        released = (off_in - f_in) / run.rate

        def expect(f, f_in=f_in, velocity=velocity, released=released):
            return pne_pitch((f - f_in) / run.rate, velocity, released)
        c, err = mt.fit_offset([(f, v) for f, v, _ in bends], expect, 0, 6000)
        latencies.append(c)
        worst.append(err)
        # each value at its grid time (a millisecond) plus the latency: on the
        # server's clock the values' times a whole number of grid steps apart,
        # the step fitted (a VM's dummy driver runs its frames some ppm off
        # CLOCK_MONOTONIC: timing_test.py's way)
        us = [u for _, _, u in bends if u]
        if len(us) > 2:
            ks = [round((u - us[0]) / 1000.0) for u in us]
            n = len(ks)
            mk, mu = sum(ks) / n, sum(us) / n
            step = (sum((k - mk) * (u - mu) for k, u in zip(ks, us))
                    / max(1e-9, sum((k - mk) ** 2 for k in ks)))
            grid.append(max(abs(u - (mu + step * (k - mk))) for k, u in zip(ks, us)) / 1000.0)
            result.setdefault("gridStepUs", []).append(round(step, 3))
        print("   note %d (velocity %d) on member channel %d: %d bends, the curve %d frames after "
              "the note in, worst %.3f semitones off the formula" % (len(latencies), velocity,
                                                                    ch + 1, len(bends), c or -1, err))
    # (14 bits over 48 semitones: 0.006 a step; the attack's slope a frame:
    # 12 st / 40 ms / 48 frames)
    check(len(worst) == 2 and max(worst) <= 0.02 + 12 / (PNE_ENV[0] * run.rate),
          "each note's own pitch envelope against the formula at the frames of its bends (worst "
          "%s semitones)" % ["%.3f" % w for w in worst])
    # (the values are made on CLOCK_MONOTONIC, the frames are the dummy
    # driver's: its drift over the second between the two notes, the grid
    # step's fitted off 1 ms, on top of the two frames)
    steps = result.get("gridStepUs") or [1000.0]
    drift = abs(1.0 - sum(steps) / len(steps) / 1000.0) * abs(played[1][0] - played[0][0])
    check(len(latencies) == 2 and None not in latencies
          and abs(latencies[0] - latencies[1]) <= 2 + drift,
          "one latency for both, frame-exact: %s frames (in -> out; within 2 and the driver's "
          "drift over the notes' distance, %.1f frames)" % (latencies, drift))
    check(grid and max(grid) <= 0.03,
          "each bend on the 1 ms grid on the server's clock (its step fitted: %s us; worst %.3f "
          "ms off)" % (result.get("gridStepUs"), max(grid) if grid else -1))
    result.update({"latencyFrames": latencies, "worstSemitones": worst,
                   "gridMs": max(grid) if grid else None})
    return result


ARP_CLIENT = "anton-mpe-arp"
ARP_SLOT = 4


def arp_play(path, glide_to=4.0):
    """an MCM, A4 held on member channel 2 from 100 ms to 2000, its bend
    gliding from 0 to glide_to semitones (over 48) every 10 ms from 600 to
    1000 ms"""
    events = mt.MCM + [(100, b"\x91\x45\x64")] + mt.glide(1, 600, 1000, 0, glide_to) + [
        (2000, b"\x81\x45\x00")]
    play_file(events, path)
    return events


def test_arp_jack(an, work):
    print("-- JACK, MPE Arp (API 27) encoded mpe: a held note gliding under the arp")
    path = os.path.join(work, "arp.play")
    arp_play(path)
    run = Jack(an, ARP_CLIENT, ["--times", "--play", path, "0.8:play"], 3.5)
    played = run.played
    ons = [(i, e) for i, e in enumerate(run.events) if mt.is_on(e["data"])]
    held_on = next((f for f, d in played if d[:2] == b"\x91\x45"), None)
    held_off = next((f for f, d in played if d[:2] == b"\x81\x45"), None)
    kids = []
    for i, on in ons:
        ch = on["data"][0] & 15
        off = next((e["frame"] for e in run.events[i + 1:] if mt.is_off(e["data"])
                    and e["data"][0] & 15 == ch), None)
        kids.append((i, ch, on["frame"], off))
    check(len(kids) >= 12 and len({k[1] for k in kids}) >= 2,
          "the arp's notes (A4, 8 a second) on member channels: %d" % len(kids))
    # the latency in -> out: the held note's on to its first arp note's
    # on is the firmware's; the bends' must be one, the same for all
    pbends = [(f, d[1] | d[2] << 7) for f, d in played if d[0] == 0xE1]
    # the latency: the most common distance from a parent bend to the same
    # value on an arp note's channel (then each bend whose frame plus it
    # falls inside an arp note is looked for)
    dist = {}
    for f, v in pbends:
        for i, ch, on, off in kids:
            for e in run.events[i + 1:]:
                if (e["data"][0] == 0xE0 | ch and (e["data"][1] | e["data"][2] << 7) == v
                        and 0 <= e["frame"] - f <= 4096 and on <= e["frame"] < (off or 0)):
                    dist[e["frame"] - f] = dist.get(e["frame"] - f, 0) + 1
                    break
    L = max(dist, key=dist.get) if dist else 0
    lat = []
    unfound = []
    for f, v in pbends:
        for i, ch, on, off in kids:
            if off is None or not (on < f + L < off):
                continue
            hits = [e["frame"] - f for e in run.events[i + 1:]
                    if e["data"][0] == 0xE0 | ch and (e["data"][1] | e["data"][2] << 7) == v
                    and 0 <= e["frame"] - f <= 4096]
            if hits:
                lat.append(hits[0])
            else:
                unfound.append((i, ch, f, v))
    ls = sorted(set(lat))
    # (a value the child's channel has already is not sent again: its last
    # bend before the parent's frame + the latency the same)
    missing = []
    for i, ch, f, v in unfound:
        before = [e["data"][1] | e["data"][2] << 7 for e in run.events[i + 1:]
                  if e["data"][0] == 0xE0 | ch and e["frame"] < f + L]
        if (before[-1] if before else 8192) != v:
            missing.append(f)
    check(len(lat) >= 12 and len(ls) == 1 and not missing,
          "the held note's bends on the arp notes sounding: %d, each its parent's frame + %s "
          "frames (one latency for all: frame-accurate; %d not sent: the value the channel had; "
          "missing %s)" % (len(lat), ls, len(unfound) - len(missing), missing[:3]))
    starts = []
    for i, ch, on, off in kids:
        if held_off is not None and on >= held_off:
            continue
        before = [v for f, v in pbends if f + (ls[0] if ls else 0) <= on]
        want = before[-1] if before else 8192
        got = next((e["data"][1] | e["data"][2] << 7 for e in run.events[i + 1:]
                    if e["frame"] == on and e["data"][0] == 0xE0 | ch), 8192)
        starts.append(got == want)
    check(starts and all(starts), "each arp note starts with the held note's bend (%d of %d)"
          % (sum(starts), len(starts)))
    return {"notes": len(kids), "bends": len(lat), "latencyFrames": ls, "held": (held_on, held_off)}


def test_arp_synth(an, work):
    """Surge XT played by MPE Arp over a held A4 gliding an octave up: the
    arp's notes at 440 Hz before the glide, at 880 Hz after it"""
    print("-- Surge XT played by MPE Arp: a held A4 gliding an octave up under the arp")
    path = os.path.join(work, "arp2.play")
    arp_play(path, 12.0)
    an.set_value(ARP_SLOT, 1, 4)   # Rate 4 steps a second
    an.set_value(ARP_SLOT, 2, 90)  # Gate 90 %

    def again():
        an.source_ports(ARP_SLOT, json.dumps({"outputs": {"midi1": {"to": "chain", "encoding": "plain"}}}))
        time.sleep(0.1)
        an.source_ports(ARP_SLOT, json.dumps({"outputs": {"midi1": {
            "to": "chain", "encoding": "mpe", "mpe": {"bendRange": 24}}}}))
    samples, rate, start, run = record(an, work, "surge-mpe", ARP_CLIENT + ":midi_out", 3.5,
                                       play=path, target=ARP_CLIENT, connected=again)
    ons = [e["frame"] for e in run.events if mt.is_on(e["data"])]
    held = next((f for f, d in run.played if d[:2] == b"\x91\x45"), None)
    if not check(len(ons) >= 6 and held is not None, "the arp played (%d notes; %s)"
                 % (len(ons), run.error[-200:])):
        return {}
    # the notes before the glide (it starts 500 ms after the held note) and
    # those after it (from 900 ms after the held note)
    before = [f for f in ons if f + int(0.2 * rate) < held + int(0.5 * rate)]
    after = [f for f in ons if f > held + int(0.95 * rate) and f + int(0.2 * rate) < held + int(1.9 * rate)]
    p0 = [pitch(samples, rate, f - start + int(0.06 * rate), 4096) for f in before]
    p1 = [pitch(samples, rate, f - start + int(0.06 * rate), 4096) for f in after]
    st = lambda f, w: 12 * math.log2(f / w) if f > 0 else 99  # noqa: E731
    print("   before the glide %s Hz, after it %s Hz" % (["%.1f" % x for x in p0],
                                                       ["%.1f" % x for x in p1]))
    check(p0 and p1 and all(abs(st(x, 440.0)) <= 0.3 for x in p0)
          and all(abs(st(x, 880.0)) <= 0.3 for x in p1),
          "Surge XT: the arp's notes at the held note's pitch, A4 (%s Hz) and an octave up after "
          "its glide (%s Hz)" % (["%.1f" % x for x in p0], ["%.1f" % x for x in p1]))
    an.set_value(ARP_SLOT, 1, 8)
    an.set_value(ARP_SLOT, 2, 50)
    return {"beforeHz": p0, "afterHz": p1}


def test_per_note_synth(an, work, jalv_path, bundle):
    """Surge XT played by Per-Note Envelope (pitch): each A4 at its own
    sustain pitch, by its velocity (the first alone, then the second alone)"""
    print("-- Surge XT played by Per-Note Envelope: two A4s, each its own pitch envelope")
    path = os.path.join(work, "pne2.play")
    pne_play(path)

    def again():
        an.source_ports(3, json.dumps({"outputs": {"midi1": {"to": "chain", "encoding": "plain"}}}))
        time.sleep(0.1)
        an.source_ports(3, json.dumps({"outputs": {"midi1": {"to": "chain", "encoding": "mpe",
                                                             "mpe": {"release": 2000}}}}))
    samples, rate, start, run = record(an, work, "surge-mpe", PNE_CLIENT + ":midi_out", 5.0,
                                       play=path, target=PNE_CLIENT, connected=again)
    ons = [f for f, d in run.played if mt.is_on(d)]
    if not check(len(ons) == 2, "the notes played (%s)" % run.error[-200:]):
        return {}
    a = ons[0] - start
    # the first alone in its sustain (0.8 s on); the second alone in its
    # sustain, the first's release over (1.4 s after the first's off)
    first = pitch(samples, rate, a + int(0.8 * rate), 4096)
    second = pitch(samples, rate, a + int(2.6 * rate), 4096)
    want1 = 440 * 2 ** (pne_pitch(0.8, 127) / 12)
    want2 = 440 * 2 ** (pne_pitch(1.6, 64) / 12)
    st = lambda f, w: 12 * math.log2(f / w) if f > 0 else 99  # noqa: E731
    print("   the first A4 at %.1f Hz (%+.2f st off %.1f), the second at %.1f Hz (%+.2f st off %.1f)"
          % (first, st(first, want1), want1, second, st(second, want2), want2))
    check(abs(st(first, want1)) <= 0.3 and abs(st(second, want2)) <= 0.3,
          "Surge XT: each note at its own envelope's sustain pitch, by its velocity (%.1f and %.1f "
          "Hz, one key)" % (first, second))
    return {"pitchHz": (first, second), "wantHz": (want1, want2)}


# --- a real MPE synth ---

SURGE_URI = "https://surge-synthesizer.github.io/lv2/surge-xt"


def find_surge():
    """(jalv, Surge XT's bundle) when there are both (zynthian's jalv is in
    /usr/lib/zynthian/bin), else None"""
    jalv = shutil.which("jalv") or next((p for p in ("/usr/lib/zynthian/bin/jalv",)
                                         if os.access(p, os.X_OK)), None)
    if not jalv:
        return None
    for root in (os.environ.get("LV2_PATH", "").split(":") + ["/usr/lib/lv2", "/usr/local/lib/lv2"]):
        if not root or not os.path.isdir(root):
            continue
        for bundle in sorted(os.listdir(root)):
            manifest = os.path.join(root, bundle, "manifest.ttl")
            if "surge" in bundle.lower() and os.path.exists(manifest):
                with open(manifest, encoding="utf-8", errors="replace") as f:
                    if "<%s>" % SURGE_URI in f.read():
                        return jalv, os.path.join(root, bundle)
    return None


def pitch(samples, rate, start, length):
    """the fundamental (Hz) of samples[start:start + length] by
    autocorrelation (the first lag near the highest peak, not an octave
    below; parabolic between lags), 0 when silent"""
    x = samples[start:start + length]
    if len(x) < 1024 or max(abs(v) for v in x) < 1e-3:
        return 0.0
    mean = sum(x) / len(x)
    x = [v - mean for v in x]
    lo, hi = int(rate / 2000), int(rate / 60)
    n = len(x) - hi
    corr = {}
    for k in range(lo - 1, hi + 1):
        corr[k] = sum(x[i] * x[i + k] for i in range(n))
    peak = max(corr[k] for k in range(lo, hi))
    for k in range(lo, hi):
        if corr[k] >= 0.85 * peak and corr[k] >= corr[k - 1] and corr[k] >= corr[k + 1]:
            a, b, c = corr[k - 1], corr[k], corr[k + 1]
            d = a - 2 * b + c
            return rate / (k + (0.5 * (a - c) / d if d else 0.0))
    return 0.0


def energy_at(samples, rate, ms, width_ms=40):
    a = int(ms * rate / 1000)
    b = a + int(width_ms * rate / 1000)
    seg = samples[max(0, a):max(0, b)]
    return math.sqrt(sum(v * v for v in seg) / len(seg)) if seg else 0.0


def record(an, work, client, midi_from, seconds, play=None, target=None, jack_args=(),
           connected=None):
    """jackrec of client's first audio output while jacktest plays into
    target (or just runs: the transport); connected() once the synth is
    connected -> (samples, rate, start frame, jacktest run)"""
    raw = os.path.join(work, "rec.f32")
    rec = subprocess.Popen([str(JACKREC), client, raw, str(seconds), "--wait", "20",
                            "--midi-from", midi_from], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, text=True)
    first = rec.stdout.readline().split()
    if connected:
        connected()
    args = list(jack_args)
    if play:
        args += ["--play", play, "0.5:play"]
    run = Jack(an, target, ["--times"] + args, seconds - 0.5)
    out, err = rec.communicate(timeout=60)
    samples = array.array("f")
    with open(raw, "rb") as f:
        samples.frombytes(f.read())
    rate = int(first[1]) if first[:1] == ["rate"] else RATE
    start = int(first[3]) if len(first) > 3 else 0
    return list(samples), rate, start, run


def test_synth(an, work, surge):
    jalv_path, bundle = surge
    print("-- a real MPE synth: Surge XT (%s) under %s" % (bundle, jalv_path))
    log = open(os.path.join(work, "jalv.log"), "w")
    jalv = subprocess.Popen([jalv_path, "-i", "-n", "surge-mpe", "-x", "-B", bundle, SURGE_URI],
                            stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
    results = {}
    try:
        for _ in range(100):
            if jalv.poll() is not None:
                break
            ports = subprocess.run([str(JACKTEST), "surge-mpe", "--list"], capture_output=True,
                                   text=True).stdout
            if "in " in ports:
                break
            time.sleep(0.2)
        time.sleep(1.0)
        if not check(jalv.poll() is None, "jalv runs Surge XT"):
            log.flush()
            print(open(os.path.join(work, "jalv.log")).read()[-2000:])
            return results
        # the pitch probe: mpethru, encoded mpe with a 24-semitone member range
        an.source_ports(0, json.dumps({"outputs": {"usbdev1": {"to": "chain", "encoding": "plain"}}}))
        time.sleep(0.2)
        path = os.path.join(work, "probe.play")
        # A4 on member channel 2, +12 semitones (a 48-semitone input range: 8192 + 2048) after
        # 600 ms, its off at 1400 ms
        play_file([(0, b"\xB0\x65\x00"), (0, b"\xB0\x64\x06"), (0, b"\xB0\x06\x0F"),
                   (100, b"\x91\x45\x64"), (700, b"\xE1\x00\x50"), (1500, b"\x81\x45\x00")], path)

        def turn_on():
            # (the setup, MCM and RPN 0, goes out at the next cycle: the synth connected)
            an.source_ports(0, json.dumps({"outputs": {"usbdev1": {
                "to": "chain", "encoding": "mpe", "mpe": {"bendRange": 24}}}}))
        samples, rate, start, run = record(an, work, "surge-mpe", "anton-mpe-thru:midi_out", 3.0,
                                           play=path, target="anton-mpe-thru", connected=turn_on)
        played = {d.hex(): f for f, d in run.played}
        on = played.get("91 45 64".replace(" ", "").lower())
        if on is None:
            check(False, "the probe played (%s)" % run.error[-200:])
            return results
        rel = on - start
        before = pitch(samples, rate, rel + int(0.35 * rate), 3072)
        after = pitch(samples, rate, rel + int(1.05 * rate), 3072)
        results["pitch"] = (before, after)
        ratio = after / before if before else 0
        semis = 12 * math.log2(ratio) if ratio > 0 else 0
        print("   probe: %.1f Hz, then %.1f Hz after the member's bend (%.2f semitones)"
              % (before, after, semis))
        check(before > 0 and abs(12 * math.log2(before / 440.0)) < 0.3,
              "Surge XT sounds the note (A4: %.1f Hz)" % before)
        check(abs(semis - 12) < 0.3,
              "its member channel's bend +12 semitones over the 24 the setup's RPN 0 gave "
              "(MPE: %.2f semitones; a plain synth: 1)" % semis)
        # Expressive Steps and Echo into it (their setups again once connected: the
        # encoding off and on)
        def again(slot):
            def turn():
                an.source_ports(slot, json.dumps({"outputs": {"usbdev1": {"to": "chain",
                                                                          "encoding": "plain"}}}))
                time.sleep(0.1)
                an.source_ports(slot, json.dumps({"outputs": {"usbdev1": {"to": "chain",
                                                                          "encoding": "mpe"}}}))
            return turn
        samples, rate, start, run = record(an, work, "surge-mpe", "anton-mpe-steps:midi_out", 4.0,
                                           target="anton-mpe-steps",
                                           jack_args=["--master", BPM, "--no-input", "0.5:start",
                                                      "3.0:stop"], connected=again(1))
        ons = [e for e in run.events if mt.is_on(e["data"])]
        loud = [energy_at(samples, rate, (e["frame"] - start) * 1000.0 / rate + 5) for e in ons]
        quiet = energy_at(samples, rate, 100, 200)
        check(ons and min(loud) > 10 * max(quiet, 1e-5),
              "Expressive Steps: Surge XT sounds each of its %d notes (rms %.4f .. %.4f, before: "
              "%.5f)" % (len(ons), min(loud) if loud else 0, max(loud) if loud else 0, quiet))
        path = os.path.join(work, "echo2.play")
        play_file([(0, b"\x91\x3C\x64"), (60, b"\xD1\x40"), (150, b"\x81\x3C\x00")], path)
        samples, rate, start, run = record(an, work, "surge-mpe", "anton-mpe-echo:midi_out", 3.0,
                                           play=path, target="anton-mpe-echo", connected=again(2))
        ons = [e for e in run.events if mt.is_on(e["data"])]
        loud = [energy_at(samples, rate, (e["frame"] - start) * 1000.0 / rate + 5) for e in ons]
        check(len(ons) >= 3 and min(loud) > 1e-3,
              "Echo: Surge XT sounds the note and its %d echoes (rms %s)"
              % (len(ons) - 1, ["%.4f" % v for v in loud]))
        results["perNote"] = test_per_note_synth(an, work, jalv_path, bundle)
        results["arp"] = test_arp_synth(an, work)
    finally:
        jalv.terminate()
        try:
            jalv.wait(timeout=10)
        except subprocess.TimeoutExpired:
            jalv.kill()
            jalv.wait(timeout=10)
    return results


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--jack", action="store_true")
    parser.add_argument("--no-synth", action="store_true")
    args = parser.parse_args()
    if not args.jack:
        print("SKIP: --jack (a JACK server; the VM's: tools/vm-test.sh mpe)")
        return 77
    if not check(build_tools(), "build/jacktest and build/jackrec built"):
        return 1
    an = z.anton(args.lib)
    work = tempfile.mkdtemp(prefix="mpe_jack_test.")
    an.create(work, transport=z.ANTON_TRANSPORT_JACK)
    summary = {}
    try:
        an.source_load(0, str(mt.THRU), jackname="anton-mpe-thru")
        an.source_load(1, str(mt.STEPS), jackname="anton-mpe-steps")
        an.source_load(2, str(mt.ECHO), jackname="anton-mpe-echo")
        an.source_load(3, str(mt.PER_NOTE_ENV), jackname=PNE_CLIENT)
        an.source_load(ARP_SLOT, str(mt.ARP), jackname=ARP_CLIENT)
        an.source_ports(ARP_SLOT, json.dumps({"outputs": {"midi1": {"to": "chain",
                                                                    "encoding": "mpe"}}}))
        an.source_ports(3, json.dumps({"outputs": {"midi1": {"to": "chain", "encoding": "mpe",
                                                             "mpe": {"release": 2000}}}}))
        time.sleep(0.5)
        an.set_value(3, PNE_PITCH, 2)
        for slot in (0, 1, 2):
            an.source_ports(slot, json.dumps({"outputs": {"usbdev1": {"to": "chain",
                                                                      "encoding": "mpe"}}}))
        time.sleep(1.0)
        test_fixtures(an, work, True)
        summary["steps"] = test_steps(an)
        summary["echo"] = test_echo(an, work)
        summary["perNote"] = test_per_note_jack(an, work)
        summary["arp"] = test_arp_jack(an, work)
        test_standalone(work)
        surge = None if args.no_synth else find_surge()
        if surge:
            summary["synth"] = test_synth(an, work, surge)
        else:
            print("SKIP the real synth: no jalv or no Surge XT LV2 (lv2ls)")
        stats = an.stats()
        for s in stats["sources"]:
            if "jack" in s and "mpe" in s["jack"]:
                print("   %s: mpe %s" % (s["jackname"], json.dumps(s["jack"]["mpe"])))
                check(s["jack"]["mpe"]["out"]["dropped"] == 0 and s["jack"]["xruns"] == 0,
                      "%s: no MPE message without room, no xrun" % s["jackname"])
    finally:
        an.destroy()
    print("summary: %s" % json.dumps(summary))
    if mt.failures:
        print("%d failed" % len(mt.failures))
        return 1
    print("all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
