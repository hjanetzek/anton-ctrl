#!/usr/bin/env python3
"""pattern_test.py - the modulation engine's note patterns through libanton
(docs/patterns.md; the API, the generators, the step logic and the note offs
by MIDI clock are tests/patterns.sim's):

- teardown with the context: a state restore, an unload, a reload end the
  source's patterns (anton_stats "modulation" patterns), another source's
  playing on;
- paint purity: a paint that makes a pattern and edits one is warned
  (counted under "modulation.pattern" and "pattern:set") and done; refused
  in a child runtime (neither done);
- pages.onChange and events.onPageChange of a source not on screen, once a
  change (none for the page it is on), and on screen;
- with --jack (build/jacktest as the JACK timebase master and the reader
  of the source's midi_out, BBT with a frame offset: the transport's exact
  position):
  - the grid: every note on of a 16-step pattern of sixteenths at 120 BPM
    within 1 ms of the transport's sixteenths (the latency, a constant, as
    the median taken out), each step's note on its step (phase-locked to
    the bar); eighth triplets and swung sixteenths at 93 BPM, dotted
    quarters, ratchets and micro timing at 174 BPM, each on its own grid;
    probability: the steps a note played on are the ones p:render gives
    for its seed;
  - the same grid while other presets load into another slot over and
    over (the firmware thread stalls for milliseconds: the notes go out
    ahead, stamped, and land on their frames);
  - every note on gets its note off: a note sounding on (tied) ended by
    p:stop(), mute, remove, the transport stopping, All Notes Off into the
    source's Port 1 in, a state restore and an unload: as many offs as ons
    of it on midi_out, the off soon after;
  - two sources, each with its own patterns on its own client only.

    tests/pattern_test.py [--lib build/libanton.so] [--jack]
    tests/pattern_test.py --lib build-asan/libanton.so [--jack]

The grid checks say so when the master missed cycles (an xrun: jacktest
--trace, the transport each cycle): a note due in the gap comes at the next
cycle's start, as many ms off its step. PATTERN_DUMP=FILE: every master's
raw output (events, acts, the transport each cycle) appended to FILE.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton as z  # noqa: E402

FIXTURE = HERE / "fixtures" / "patterns" / "pattest.epr"
JACKTEST = REPO / "build" / "jacktest"
DATA = Path(os.environ.get("ANTON_DATA", REPO / "data"))
LOAD_PRESETS = [DATA / "Euclidean 1.2.eproj", DATA / "CARTESIAN 1.0.eproj",
                HERE / "fixtures" / "engine" / "source.epr", HERE / "fixtures" / "modulation" / "modtest.epr"]
CMD = 1  # the fixture's command control
failures = []
SLOW = 1
PERIOD = 256  # the JACK server's, frames (jack_events)
XRUNS = []  # the master's skipped cycles in the last recording: [(frame, periods)]


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def needed_sanitizer(lib):
    try:
        out = subprocess.run(["readelf", "-d", str(lib)], capture_output=True, text=True).stdout
    except OSError:
        return None
    for line in out.splitlines():
        if "NEEDED" in line and ("libasan" in line or "libtsan" in line):
            return line.split("[")[1].split("]")[0]
    return None


def preload_sanitizer(lib):
    name = needed_sanitizer(lib)
    if not name or name in os.environ.get("LD_PRELOAD", ""):
        return
    path = subprocess.run(["gcc", "-print-file-name=" + name], capture_output=True,
                          text=True).stdout.strip()
    env = dict(os.environ)
    env["LD_PRELOAD"] = path
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0:abort_on_error=1")
    env.setdefault("UBSAN_OPTIONS", "print_stacktrace=1:halt_on_error=1")
    supp = HERE / "anton-tsan.supp"
    env.setdefault("TSAN_OPTIONS", "halt_on_error=1:second_deadlock_stack=1:suppressions=%s" % supp)
    print("(running again with LD_PRELOAD=%s)" % path, flush=True)
    os.execve(sys.executable, [sys.executable] + sys.argv, env)


class Log:
    """the log ring, collected"""

    def __init__(self, an):
        self.an = an
        self.lines = []

    def take(self):
        self.lines += self.an.read_log()[0]
        return self.lines

    def wait(self, text, seconds=3.0):
        deadline = time.time() + seconds * SLOW
        while time.time() < deadline:
            for _, _, line in self.take():
                if text in line:
                    return line
            time.sleep(0.02)
        return None

    def count(self, text):
        return sum(1 for _, _, line in self.take() if text in line)

    def clear(self):
        self.take()
        self.lines = []


def command(an, slot, value):
    """the fixture's command(): CMD to 0 and then to the scenario's number"""
    an.set_value(slot, CMD, 0)
    time.sleep(0.06)
    an.set_value(slot, CMD, value)
    time.sleep(0.06)


def patterns_active(an):
    return an.stats()["modulation"]["patterns"]


# --- JACK ---

def build_jacktest():
    source = HERE / "tools" / "jacktest.c"
    if JACKTEST.exists() and JACKTEST.stat().st_mtime >= source.stat().st_mtime:
        return True
    JACKTEST.parent.mkdir(parents=True, exist_ok=True)
    return subprocess.run(["cc", "-O2", "-o", str(JACKTEST), str(source), "-ljack", "-lm"],
                          stderr=subprocess.DEVNULL).returncode == 0


def jacktest(target, *args, seconds=3.0):
    process = subprocess.Popen([str(JACKTEST), target, "--seconds", str(seconds * SLOW), "--wait",
                                "20"] + [str(a) for a in args], stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, text=True)
    process.started = time.time()
    return process


def jack_events(process):
    """(rate, [(frame, transport frame, bytes, rolling)], {action: frame});
    the server's period in PERIOD, the cycles the master missed (a master
    with --trace) in XRUNS"""
    global PERIOD, XRUNS
    out, _ = process.communicate(timeout=120 * SLOW)
    if os.environ.get("PATTERN_DUMP"):
        with open(os.environ["PATTERN_DUMP"], "a") as f:
            f.write("=== %s\n%s" % (" ".join(process.args[1:]), out))
    rate, events, acts = 48000, [], {}
    cycles = []
    for line in out.splitlines():
        parts = line.split()
        if parts[:1] == ["rate"]:
            rate = int(parts[1])
            if parts[2:3] == ["period"]:
                PERIOD = int(parts[3])
        elif parts[:1] == ["ev"]:
            events.append((int(parts[1]), int(parts[2]), bytes(int(b, 16) for b in parts[4:]),
                           parts[3] == "1"))
        elif parts[:1] == ["act"]:
            acts[parts[2]] = int(parts[1])
        elif parts[:1] == ["tp"]:
            cycles.append(int(parts[1]))
    XRUNS = [(a, (b - a) // PERIOD - 1) for a, b in zip(cycles, cycles[1:]) if b - a > PERIOD]
    return rate, events, acts


def note_ons(events, channel=None):
    """[(transport frame, note, channel)] of the note ons while rolling"""
    out = []
    for _, tf, d, rolling in events:
        if len(d) == 3 and d[0] & 0xF0 == 0x90 and d[2] > 0 and rolling:
            if channel is None or (d[0] & 0x0F) + 1 == channel:
                out.append((tf, d[1], (d[0] & 0x0F) + 1))
    return out


def balance(events, note):
    """ons and offs of note (any channel), and the frames of each"""
    ons = [f for f, _, d, _ in events if len(d) == 3 and d[0] & 0xF0 == 0x90 and d[1] == note
           and d[2] > 0]
    offs = [f for f, _, d, _ in events if len(d) == 3 and d[1] == note
            and (d[0] & 0xF0 == 0x80 or (d[0] & 0xF0 == 0x90 and d[2] == 0))]
    return ons, offs


def grid_spread(onsets, rate, bpm, grid, skip_beats=1.0):
    """onsets [(transport frame, ...)], grid(beats) -> the nearest grid
    position: how far each is from its place on the grid (ms) once the
    latency (a constant: a JACK period in, one out, found as the one that
    puts them nearest) is taken out; (spread ms, latency ms, offsets).
    The onsets of the roll's first beat are left out: the follower's first
    pulses come a JACK period early when the server repeats a cycle's
    position at the start of a roll (pipewire's JACK does)"""
    beats = [o[0] / rate * bpm / 60.0 for o in onsets]
    beats = [b for b in beats if b >= skip_beats]
    if not beats:
        return 99.0, 0.0, []
    beat_ms = 60000.0 / bpm

    def worst(latency_ms):
        lb = latency_ms / beat_ms
        return [(b - lb - grid(b - lb)) * beat_ms for b in beats]
    best = least_latency(lambda l: max(abs(o) for o in worst(l)))
    offsets = worst(best)
    middle = sorted(offsets)[len(offsets) // 2]
    offsets = [o - middle for o in offsets]
    return max(abs(o) for o in offsets), best + middle, offsets


def least_latency(score):
    """the smallest latency (ms, a quarter-ms step, under 200 ms) whose
    score is the least: one a whole grid period more scores the same but
    for floating-point noise, and min() alone took such a one when the
    noise made it smaller by 1e-13, every step then counted one back (CI,
    jackd2 with 1024 frames); the latency (two or three JACK periods,
    20-64 ms) is less than a step at the tempi tested"""
    scores = [(x * 0.25, score(x * 0.25)) for x in range(0, 800)]
    least = min(s for _, s in scores)
    return next(x for x, s in scores if s <= least + 1e-6)


def xrun_note():
    """the master's missed cycles of the last recording, said: the server
    ran late (an xrun: a starved machine, a non-realtime jackd), and a note
    due in the gap comes at the start of the next cycle"""
    if not XRUNS:
        return ""
    return "; the server missed %s (xruns: the notes due in them came at the next cycle's start)" % (
        ", ".join("%d periods at frame %d" % (n, f) for f, n in XRUNS))


def straight(step):
    return lambda beats: round(beats / step) * step


def swung(step, swing):
    def nearest(beats):
        best = None
        k0 = int(beats / step)
        for k in (k0 - 1, k0, k0 + 1, k0 + 2):
            b = (k + (swing if k % 2 else 0)) * step
            if best is None or abs(b - beats) < abs(best - beats):
                best = b
        return best
    return nearest


def master(target, bpm, seconds, *script):
    return jacktest(target, "--master", bpm, "--trace", "--bbt-offset", "0.2:locate=0", "0.5:start",
                    *script, seconds=seconds)


class Loads(threading.Thread):
    """other presets loaded into slot 1 over and over, until stopped"""

    def __init__(self, an):
        super().__init__(daemon=True)
        self.an = an
        self.stop = threading.Event()
        self.count = 0

    def run(self):
        presets = [p for p in LOAD_PRESETS if p.exists()]
        k = 0
        while not self.stop.is_set():
            try:
                self.an.source_load(1, presets[k % len(presets)], timeout_ms=60000)
                k += 1
                self.count += 1
                time.sleep(0.05)
            except z.AntonError as error:
                print("  (load: %s)" % error, flush=True)
                time.sleep(0.1)


def test_grid(an, log, slot, name):
    print("-- the grid: note ons on the transport's steps (JACK timebase master, BBT with a "
          "frame offset)")
    results = {}
    # a 16-step pattern of sixteenths, each step its own note, at 120 BPM
    command(an, slot, 1)
    log.wait("PAT made main")
    lates0 = an.stats()["modulation"]
    rate, events, _ = jack_events(master(name, 120, 4))
    ons = note_ons(events, 1)
    spread, latency, _ = grid_spread(ons, rate, 120, straight(0.25))
    lb = latency / 1000 * 2
    steps_ok = all(n == 60 + int(round((tf / rate * 2 - lb) / 0.25)) % 16 for tf, n, _ in ons)
    check(len(ons) >= 20 and spread < 1.0 and steps_ok,
          "120 BPM, 1/16: %d note ons each within %.3f ms of the transport's sixteenths "
          "(latency %.2f ms), each step's note on its step from the bar: %s"
          % (len(ons), spread, latency, steps_ok) + xrun_note())
    results["idle 1/16 120"] = spread
    stats = an.stats()["modulation"]
    check(stats["timedNotes"] > lates0["timedNotes"],
          "sent ahead on the timed output (stamped): %d notes" % (stats["timedNotes"] - lates0["timedNotes"]))
    command(an, slot, 4)
    log.wait("PAT removed")

    # eighth triplets (channel 1) and swung sixteenths (channel 2) at 93 BPM
    command(an, slot, 11)
    log.wait("PAT made grid")
    rate, events, _ = jack_events(master(name, 93, 4))
    trip = note_ons(events, 1)
    sw = note_ons(events, 2)
    s1, l1, _ = grid_spread(trip, rate, 93, straight(1 / 3))
    s2, l2, _ = grid_spread(sw, rate, 93, swung(0.25, 0.5))
    # the swung ones: every second one half a step late (the latency out)
    lb = l2 / 1000 * 93 / 60
    late_ones = [((tf / rate * 93 / 60 - lb) / 0.25) % 2 for tf, _, _ in sw]
    halves = sum(1 for x in late_ones if 1.3 < x < 1.7)
    check(len(trip) >= 8 and s1 < 1.0, "93 BPM, 1/8T: %d within %.3f ms of the triplet grid"
          % (len(trip), s1) + xrun_note())
    check(len(sw) >= 10 and s2 < 1.0 and halves >= len(sw) // 2 - 2,
          "93 BPM, 1/16 swing 0.5: %d within %.3f ms of the swung grid, %d of them half a step "
          "late" % (len(sw), s2, halves) + xrun_note())
    results["idle 1/8T 93"] = s1
    results["idle 1/16 swing 93"] = s2
    command(an, slot, 4)
    log.wait("PAT removed")

    # dotted quarters (channel 3); ratchets, micro timing, probability
    # (channel 4) at 174 BPM
    command(an, slot, 13)
    log.wait("PAT made features")
    command(an, slot, 26)
    line = log.wait("PAT prob66")
    expected = set(int(k) for k in line.split()[-1].split(",") if k) if line else set()
    rate, events, _ = jack_events(master(name, 174, 4))
    dot = note_ons(events, 3)
    s3, _, _ = grid_spread(dot, rate, 174, straight(1.5))
    feat = note_ons(events, 4)
    # 1/8 steps: step 1 three ratchets (0, 1/6, 1/3 of a beat... of the
    # step), step 2 a quarter step late, step 4 a quarter step early
    def feature_grid(beats):
        k = int(beats / 0.5)
        best = None
        for kk in (k - 1, k, k + 1):
            i = kk % 4
            if i == 0:
                cands = [kk * 0.5 + r * 0.5 / 3 for r in range(3)]
            elif i == 1:
                cands = [(kk + 0.25) * 0.5]
            elif i == 3:
                cands = [(kk - 0.25) * 0.5]
            else:
                cands = [kk * 0.5]
            for c in cands:
                if best is None or abs(c - beats) < abs(best - beats):
                    best = c
        return best
    s4, _, _ = grid_spread(feat, rate, 174, feature_grid)
    ratchets = sum(1 for tf, n, _ in feat if n == 64)
    _, l4, _ = grid_spread(feat, rate, 174, feature_grid)
    played66 = set(int(round((tf / rate * 174 / 60 - l4 / 1000 * 174 / 60) / 0.5))
                   for tf, n, _ in feat if n == 66)
    window = set(k for k in expected if k <= max(played66 or {0}))
    check(len(dot) >= 3 and s3 < 1.0, "174 BPM, 1/4.: %d within %.3f ms of the dotted grid"
          % (len(dot), s3) + xrun_note())
    check(len(feat) >= 10 and s4 < 1.0 and ratchets >= 9,
          "174 BPM, 1/8 with ratchets (3 a step: %d notes) and micro timing (+-1/4 step): "
          "within %.3f ms of their places" % (ratchets, s4) + xrun_note())
    check(played66 and played66 == window,
          "probability 0.5 (seed 7): the steps note 66 played on %s are the ones p:render gives "
          "%s" % (sorted(played66), sorted(window)))
    results["idle 1/4. 174"] = s3
    results["idle features 174"] = s4
    command(an, slot, 4)
    log.wait("PAT removed")
    return results


def test_load(an, log, slot, name):
    print("-- the grid while other presets load into slot 1 over and over")
    presets = [p for p in LOAD_PRESETS if p.exists()]
    command(an, slot, 1)
    log.wait("PAT made main")
    stats0 = an.stats()["modulation"]
    loads = Loads(an)
    rec = master(name, 120, 6)
    time.sleep(0.6 * SLOW)
    loads.start()
    rate, events, _ = jack_events(rec)
    loads.stop.set()
    loads.join(timeout=60)
    ons = note_ons(events, 1)
    spread, latency, offsets = grid_spread(ons, rate, 120, straight(0.25))
    stats = an.stats()["modulation"]
    late = stats["lateNotes"] - stats0["lateNotes"]
    check(len(ons) >= 30 and spread < 1.0 * SLOW and loads.count >= 3,
          "120 BPM, 1/16 during %d loads (%s): %d note ons within %.3f ms of the grid "
          "(latency %.2f ms); %d made late (after their time) by the engine"
          % (loads.count, ", ".join(p.stem for p in presets), len(ons), spread, latency, late)
          + xrun_note())
    an.source_unload(1, timeout_ms=30000 * SLOW)
    command(an, slot, 4)
    log.wait("PAT removed")
    return spread, loads.count, late


def test_note_offs(an, log, slot, name, work):
    print("-- every note on gets its note off: a note sounding on (tied), ended each way")
    # the scripted ones at 1.6 s (the master's own actions), the others then
    # by the library; at 2.4 s everything removed (All Notes Off lets the
    # pattern play on: its next step sounds the note again)
    ways = [("p:stop()", lambda: command(an, slot, 23), []),
            ("mute", lambda: command(an, slot, 24), []),
            ("remove", lambda: command(an, slot, 25), []),
            ("the transport stopping", None, ["1.6:stop"]),
            ("All Notes Off into Port 1 in", None, ["1.6:cc=123,0"]),
            ("a state restore", "state", []),
            ("an unload", "unload", [])]
    state = work / "pattest.json"
    an.state_get(slot, str(state), timeout_ms=10000 * SLOW)
    for label, action, script in ways:
        rec = master(name, 120, 3.2, *script)
        time.sleep(0.8 * SLOW)
        command(an, slot, 22)
        log.wait("PAT made held")
        time.sleep(1.6 * SLOW - (time.time() - rec.started))
        if action == "state":
            an.state_set(slot, str(state), timeout_ms=60000 * SLOW)
        elif action == "unload":
            an.source_unload(slot, timeout_ms=30000 * SLOW)
        elif action is not None:
            action()
        time.sleep(max(0.0, 2.4 * SLOW - (time.time() - rec.started)))
        if action != "unload":
            command(an, slot, 4)
        rate, events, acts = jack_events(rec)
        ons, offs = balance(events, 80)
        at = acts.get(script[0].split(":")[1]) if script else None
        # the off's way back is counted in periods: the master's message
        # goes out at the end of the cycle after its act, the library takes
        # it in a cycle later and its off goes out a period after it is
        # sent, and the master reads it in the cycle after that (five
        # periods, 107 ms at 1024 frames); 50 ms for the engine on top
        window = 6 * PERIOD + rate * 0.05
        prompt = at is None or any(at <= f <= at + window for f in offs)
        check(len(ons) >= 1 and len(ons) == len(offs) and offs[-1] >= ons[-1] and prompt,
              "%s: note 80 on %d times, off %d times, none left sounding%s"
              % (label, len(ons), len(offs), "; an off within %.0f ms of it (six %d-frame "
                 "periods and 50 ms)" % (window / rate * 1000, PERIOD) if at else "")
              + xrun_note())
        if action == "unload":
            an.source_load(slot, FIXTURE, jackname=name, timeout_ms=60000 * SLOW)
            log.wait("pattern fixture ready")
            time.sleep(0.3)
        command(an, slot, 4)
        log.wait("PAT removed")


def test_two_sources(an, log, a, b, names):
    print("-- two sources, each its own patterns on its own client")
    command(an, a, 1)
    log.wait("PAT made main")
    command(an, b, 10)
    log.wait("PAT made drums")
    rec_b = jacktest(names[b], seconds=3.5)
    rate, events, _ = jack_events(master(names[a], 120, 3.5))
    _, events_b, _ = jack_events(rec_b)
    ons_a = note_ons(events)
    ons_b = note_ons(events_b)
    check(ons_a and all(c == 1 and 60 <= n < 76 for _, n, c in ons_a),
          "slot %d's client: only its own notes (channel 1, 60-75): %d" % (a, len(ons_a)))
    check(ons_b and all(c == 10 and n in (36, 42) for _, n, c in ons_b),
          "slot %d's client: only its own (channel 10, kick 36 and hat 42): %d" % (b, len(ons_b)))
    spread, _, _ = grid_spread(ons_b, rate, 120, straight(0.25))
    spread, latency, _ = grid_spread(ons_b, rate, 120, straight(0.25))
    kicks = [int(round((tf / rate * 2 - latency / 500) / 0.25)) % 8 for tf, n, _ in ons_b
             if n == 36]
    check(spread < 1.0 and set(kicks) == {0, 3, 6},
          "slot %d's drums on the grid (within %.3f ms), the kick E(3, 8) on steps %s"
          % (b, spread, sorted(set(kicks))) + xrun_note())
    command(an, a, 4)
    command(an, b, 4)


def test_teardown(an, log, work, jack):
    print("-- teardown with the context: state restore, unload, reload")
    names = {3: "anton-pt-3" if jack else None, 7: "anton-pt-7" if jack else None}
    state = work / "teardown.json"
    an.state_get(3, str(state), timeout_ms=10000 * SLOW)
    base = patterns_active(an)
    command(an, 3, 1)
    log.wait("PAT made main")
    command(an, 7, 10)
    log.wait("PAT made drums")
    check(patterns_active(an) == base + 3, "three patterns made (slot 3's one, slot 7's two): %d"
          % patterns_active(an))
    an.state_set(3, str(state), timeout_ms=60000 * SLOW)
    time.sleep(0.2)
    check(patterns_active(an) == base + 2, "slot 3's state restored: its pattern gone, slot 7's "
          "two kept: %d" % patterns_active(an))
    an.source_unload(7, timeout_ms=30000 * SLOW)
    time.sleep(0.2)
    check(patterns_active(an) == base, "slot 7 unloaded: its patterns gone: %d"
          % patterns_active(an))
    an.source_load(7, FIXTURE, jackname=names[7],
                   timeout_ms=60000 * SLOW)
    command(an, 3, 1)
    log.wait("PAT made main")
    an.source_load(3, FIXTURE, jackname=names[3],
                   timeout_ms=60000 * SLOW)
    time.sleep(0.2)
    check(patterns_active(an) == base, "slot 3 reloaded: its pattern gone: %d"
          % patterns_active(an))


def test_purity(an, log):
    before = an.stats()["widgets"]["impure"]
    command(an, 3, 1)
    log.wait("PAT made main")
    command(an, 3, 20)
    time.sleep(0.1)
    an.request_paint(3, 2)
    painted = log.wait("PAT painted")
    command(an, 3, 21)
    made = log.wait("PAT made=")
    after = an.stats()["widgets"]["impure"]
    counted = {api: after["byApi"].get(api, 0) - before["byApi"].get(api, 0)
               for api in ("modulation.pattern", "pattern:set")}
    command(an, 3, 4)
    log.wait("PAT removed")
    return painted, made, counted


def child_refuse(lib):
    an = z.anton(lib)
    work = Path(tempfile.mkdtemp(prefix="anton-pattest-"))
    an.create(str(work), transport=z.ANTON_TRANSPORT_MIDI,
              paint_purity=z.ANTON_PAINT_PURITY_REFUSE)
    log = Log(an)
    an.source_load(3, FIXTURE, timeout_ms=60000 * SLOW)
    painted, made, counted = test_purity(an, log)
    print(json.dumps({"painted": painted, "made": made, "counted": counted}))
    an.destroy()


def test_pages(an, log, slot):
    print("-- pages.onChange and events.onPageChange in the background and on screen")
    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    log.clear()
    command(an, slot, 14)
    log.wait("PAT page")
    time.sleep(0.2)
    check(log.count("PAT onChange 2 1") == 1 and log.count("PAT onPageChange 2 1") == 1,
          "not on screen: pages.display(2) gave pages.onChange(2, 1) and "
          "events.onPageChange(2, 1), once each")
    log.clear()
    command(an, slot, 14)
    time.sleep(0.2)
    check(log.count("PAT onChange") == 0, "none for the page it is on")
    command(an, slot, 15)
    time.sleep(0.2)
    check(log.count("PAT onChange 1 2") == 1, "back to page 1: onChange(1, 2)")
    an.source_foreground(slot, timeout_ms=10000 * SLOW)
    time.sleep(0.2)
    log.clear()
    command(an, slot, 14)
    time.sleep(0.2)
    check(log.count("PAT onChange 2 1") == 1 and log.count("PAT onPageChange 2 1") == 1,
          "on screen the same, once each")
    command(an, slot, 15)
    an.source_foreground(-1, timeout_ms=10000 * SLOW)


def main():
    global SLOW
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--jack", action="store_true")
    parser.add_argument("--child", default=None)
    args = parser.parse_args()
    preload_sanitizer(args.lib)
    if needed_sanitizer(args.lib):
        SLOW = 3
    if args.child == "refuse":
        child_refuse(args.lib)
        return 0

    an = z.anton(args.lib)
    work = Path(tempfile.mkdtemp(prefix="anton-pattest-"))
    an.create(str(work), transport=z.ANTON_TRANSPORT_JACK if args.jack else z.ANTON_TRANSPORT_MIDI,
              lua_watchdog_ms=250 * SLOW)
    log = Log(an)
    names = {3: "anton-pt-3", 7: "anton-pt-7"}
    for slot in (3, 7):
        an.source_load(slot, FIXTURE, jackname=names[slot] if args.jack else None,
                       timeout_ms=60000 * SLOW)
    check(log.wait("pattern fixture ready") is not None, "the fixture loaded in slots 3 and 7")
    test_teardown(an, log, work, args.jack)
    painted, made, counted = test_purity(an, log)
    check(painted is not None and "made=true edited=true" in painted and made is not None
          and "made=true step1=30" in made and counted["modulation.pattern"] >= 1
          and counted["pattern:set"] >= 1,
          "warned: the paint's pattern made and its edit done, counted under "
          "modulation.pattern and pattern:set (%s)" % counted)
    child = subprocess.run([sys.executable, __file__, "--lib", args.lib, "--child", "refuse"],
                           capture_output=True, text=True, timeout=300 * SLOW)
    result = None
    for line in child.stdout.splitlines():
        if line.startswith("{"):
            result = json.loads(line)
    check(result is not None and result["made"] and "made=false step1=60" in result["made"]
          and result["counted"]["modulation.pattern"] >= 1,
          "refused (a child runtime): no pattern made and no edit from the paint, the calls "
          "counted: %s" % result)
    test_pages(an, log, 3)
    summary = {}
    if args.jack:
        if not build_jacktest():
            check(False, "build/jacktest could not be built")
        else:
            summary.update(test_grid(an, log, 3, names[3]))
            errors_before = [text for level, _, text in log.take() if level == z.ANTON_LOG_ERROR]
            spread, loads, late = test_load(an, log, 3, names[3])
            # what the other presets' loads logged is theirs
            log.clear()
            log.lines = [(z.ANTON_LOG_ERROR, 0, text) for text in errors_before]
            summary["during loads 1/16 120"] = spread
            test_note_offs(an, log, 3, names[3], work)
            test_two_sources(an, log, 3, 7, names)
            print("-- the grid, the largest offset from it (ms): " + ", ".join(
                "%s %.3f" % (k, v) for k, v in summary.items()))
    errors = [text for level, _, text in log.take() if level == z.ANTON_LOG_ERROR]
    check(not errors, "no error lines in the log: %s" % errors[:3])
    for slot in (3, 7):
        an.source_unload(slot, timeout_ms=30000 * SLOW)
    an.destroy()
    print("%d failure(s)" % len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
