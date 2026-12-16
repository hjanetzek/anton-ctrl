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
    within 1 ms of the transport's sixteenths where the master reads them
    (the latency, their median offset, within LATENCY_MS: the notes are
    made ahead from the transport's position and go out at the frame where
    the cycle's transport reaches their beat, S2), each step's note on its
    step (phase-locked to the bar); eighth triplets and swung sixteenths at
    93 BPM, dotted quarters, ratchets and micro timing at 174 BPM, each on
    its own grid; probability: the steps a note played on are the ones
    p:render gives for its seed; the roll's first steps (made once the
    engine has seen the roll start) at most two periods late;
  - the transport moving: a tempo change mid-roll (the notes made ahead at
    the old tempo go out where the new one puts their beat), a relocation
    while rolling and a stop and a continue elsewhere (no note for the old
    place after it, the new place's steps on its grid, its first ones at
    most two periods late);
  - the same grid while other presets load into another slot over and
    over (the firmware thread stalls for milliseconds: the notes go out
    ahead, stamped, and land on their frames);
  - every note on gets its note off: a note sounding on (tied) ended by
    p:stop(), mute, remove, the transport stopping, All Notes Off into the
    source's Port 1 in, a state restore and an unload: as many offs as ons
    of it on midi_out, the off soon after;
  - two sources, each with its own patterns on its own client only;
  - MIDI clock as the transport (a child runtime with
    ANTON_TRANSPORT_MIDI, build/jacktest --clock as an external master into
    the source's Port 1 in, another reading its midi_out): every note on at
    the frame of its clock pulse (the latency within LATENCY_MS, the notes
    within 1 ms: the steps are made ahead from the pulses' arrivals, locked
    onto, two periods earlier than they arrive), the first ones after the
    Start as soon as the engine has it (at most three periods late).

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
# the note ons' median offset from the transport's grid (ms): a few samples
LATENCY_MS = 0.1
JACKTEST = REPO / "build" / "jacktest"
DATA = Path(os.environ.get("ANTON_DATA", REPO / "data"))
LOAD_PRESETS = [DATA / "Euclidean 1.2.eproj", DATA / "CARTESIAN 1.0.eproj",
                HERE / "fixtures" / "engine" / "source.epr", HERE / "fixtures" / "modulation" / "modtest.epr"]
CMD = 1  # the fixture's command control
failures = []
SLOW = 1
PERIOD = 256  # the JACK server's, frames (jack_events)
XRUNS = []  # the master's skipped cycles in the last recording: [(frame, periods)]
TRACE = []  # the master's cycles in the last recording: [(frame, rolling, transport frame)]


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
    global PERIOD, XRUNS, TRACE
    out, _ = process.communicate(timeout=120 * SLOW)
    if os.environ.get("PATTERN_DUMP"):
        with open(os.environ["PATTERN_DUMP"], "a") as f:
            f.write("=== %s\n%s" % (" ".join(process.args[1:]), out))
    rate, events, acts = 48000, [], {}
    cycles = []
    TRACE = []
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
            TRACE.append((int(parts[1]), parts[2] == "1", int(parts[3])))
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


def grid_spread(onsets, rate, bpm, grid, skip_beats=1.0, tempo=None):
    """onsets [(transport frame, ...)], grid(beats) -> the nearest grid
    position: how far each note on is from its place on the transport's
    grid where the master reads it (ms; nothing taken out: the notes are
    made ahead and go out at the frame of their beat); (spread: the
    largest, latency: their median, offsets). tempo: (beats(frame),
    bpm(beats)) for a tempo map (a constant bpm without). The onsets of the
    roll's first beat are left out (roll_start's)"""
    beats_of, bpm_at = tempo or ((lambda f: f / rate * bpm / 60.0), (lambda b: bpm))
    beats = [beats_of(o[0]) for o in onsets]
    beats = [b for b in beats if b >= skip_beats]
    if not beats:
        return 99.0, 99.0, []
    offsets = [(b - grid(b)) * 60000.0 / bpm_at(b) for b in beats]
    latency = sorted(offsets)[len(offsets) // 2]
    return max(abs(o) for o in offsets), latency, offsets


def roll_start(onsets, rate, bpm, grid, until_beats=1.0):
    """the note ons of the roll's first beat: their offsets from the grid
    (ms): the first steps after a start are made once the engine has seen
    the roll start (a cycle of the server later), so they go out as soon as
    they can, up to two periods late"""
    beats = [o[0] / rate * bpm / 60.0 for o in onsets]
    return [(b - grid(b)) * 60000.0 / bpm for b in beats if b < until_beats]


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


def master(target, bpm, seconds, *script, inputs=False):
    """build/jacktest as the timebase master (BBT in whole ticks, no frame
    offset: the follower finds the frames within a tick) and the reader of
    target's midi_out; without inputs (no actions into the target) nothing
    goes back into the target, so the server runs the target before it in
    every cycle"""
    return jacktest(target, "--master", bpm, "--trace", "--bbt-offset",
                    *([] if inputs else ["--no-input"]), "0.2:locate=0", "0.5:start", *script,
                    seconds=seconds)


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
    print("-- the grid: note ons on the transport's steps (JACK timebase master, BBT in ticks)")
    results = {}
    # a 16-step pattern of sixteenths, each step its own note, at 120 BPM
    command(an, slot, 1)
    log.wait("PAT made main")
    lates0 = an.stats()["modulation"]
    rate, events, _ = jack_events(master(name, 120, 4))
    ons = note_ons(events, 1)
    spread, latency, _ = grid_spread(ons, rate, 120, straight(0.25))
    steps_ok = all(n == 60 + int(round((tf / rate * 2) / 0.25)) % 16 for tf, n, _ in ons)
    check(len(ons) >= 20 and spread < 1.0 and abs(latency) <= LATENCY_MS and steps_ok,
          "120 BPM, 1/16: %d note ons each within %.3f ms of the transport's sixteenths "
          "(latency %.3f ms, at most %.1f), each step's note on its step from the bar: %s"
          % (len(ons), spread, latency, LATENCY_MS, steps_ok) + xrun_note())
    first = roll_start(ons, rate, 120, straight(0.25))
    check(first and all(-1.0 < o <= 2 * PERIOD / rate * 1000 + 1.0 for o in first),
          "the roll's first beat: %s ms late (made once the engine saw the roll start; at most "
          "two %d-frame periods)" % (", ".join("%.2f" % o for o in first), PERIOD))
    results["idle 1/16 120"] = spread
    results["latency 1/16 120"] = latency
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
    # the swung ones: every second one half a step late
    late_ones = [((tf / rate * 93 / 60) / 0.25) % 2 for tf, _, _ in sw]
    halves = sum(1 for x in late_ones if 1.3 < x < 1.7)
    check(len(trip) >= 8 and s1 < 1.0 and abs(l1) <= LATENCY_MS,
          "93 BPM, 1/8T: %d within %.3f ms of the triplet grid (latency %.3f ms)"
          % (len(trip), s1, l1) + xrun_note())
    check(len(sw) >= 10 and s2 < 1.0 and abs(l2) <= LATENCY_MS and halves >= len(sw) // 2 - 2,
          "93 BPM, 1/16 swing 0.5: %d within %.3f ms of the swung grid (latency %.3f ms), %d of "
          "them half a step late" % (len(sw), s2, l2, halves) + xrun_note())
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
    s3, l3, _ = grid_spread(dot, rate, 174, straight(1.5))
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
    s4, l4, _ = grid_spread(feat, rate, 174, feature_grid)
    ratchets = sum(1 for tf, n, _ in feat if n == 64)
    played66 = set(int(round((tf / rate * 174 / 60) / 0.5)) for tf, n, _ in feat if n == 66)
    window = set(k for k in expected if k <= max(played66 or {0}))
    check(len(dot) >= 3 and s3 < 1.0 and abs(l3) <= LATENCY_MS,
          "174 BPM, 1/4.: %d within %.3f ms of the dotted grid (latency %.3f ms)"
          % (len(dot), s3, l3) + xrun_note())
    check(len(feat) >= 10 and s4 < 1.0 and abs(l4) <= LATENCY_MS and ratchets >= 9,
          "174 BPM, 1/8 with ratchets (3 a step: %d notes) and micro timing (+-1/4 step): "
          "within %.3f ms of their places (latency %.3f ms)" % (ratchets, s4, l4) + xrun_note())
    check(played66 and played66 == window,
          "probability 0.5 (seed 7): the steps note 66 played on %s are the ones p:render gives "
          "%s" % (sorted(played66), sorted(window)))
    results["idle 1/4. 174"] = s3
    results["idle features 174"] = s4
    command(an, slot, 4)
    log.wait("PAT removed")
    return results


def moves(trace):
    """the transport frames the master's transport started rolling at or
    jumped to while rolling (a start, a continue, a relocation)"""
    out = []
    prev = None
    for frame, rolling, tf in trace:
        if rolling and (prev is None or not prev[1] or tf != prev[2] + (frame - prev[0])):
            out.append(tf)
        prev = (frame, rolling, tf)
    return out


def off_grid(ons, rate, moved, beats_of, bpm_at, step=0.25, length=16, base=60):
    """the note ons of the main pattern (note base + its step) not on the
    transport's grid: more than 1 ms off it, but the first ones after a
    start or a jump (the master's moves), which may come up to two periods
    late; or the wrong note for their step (one made for a place left).
    (bad ones, the latest after a move (ms), how many were late)"""
    late_ok = 2 * PERIOD / rate * 1000 + 1.0
    bad, latest, late = [], 0.0, 0
    for tf, n, _ in ons:
        b = beats_of(tf)
        k = int(round(b / step))
        o = (b - k * step) * 60000.0 / bpm_at(b)
        after = any(0 <= tf - m <= 2 * PERIOD + rate * 0.001 for m in moved)
        if n != base + k % length:
            bad.append((tf, n, "step %d" % (k % length)))
        elif abs(o) >= 1.0 and not (after and -1.0 < o <= late_ok):
            bad.append((tf, n, "%.2f ms" % o))
        elif abs(o) >= 1.0:
            late += 1
            latest = max(latest, o)
    return bad, latest, late


def test_moves(an, log, slot, name):
    print("-- the transport moving: a tempo change, a relocation, a stop and a continue")
    command(an, slot, 1)
    log.wait("PAT made main")
    # a tempo change mid-roll (120 to 150 BPM at transport frame 100000, a
    # third into a beat): the notes made ahead at 120 go where 150 puts them
    change = 100000
    rate, events, _ = jack_events(master(name, 120, 4, "--tempo-change", "%d:150" % change))
    ons = note_ons(events, 1)
    at = change / rate * 2

    def beats_of(f):
        return f / rate * 2 if f < change else at + (f - change) / rate * 2.5
    bad, latest, late = off_grid(ons, rate, moves(TRACE), beats_of,
                                 lambda b: 120 if b < at else 150)
    after = [tf for tf, _, _ in ons if tf > change]
    check(len(after) >= 10 and not bad,
          "120 to 150 BPM at beat %.2f: %d note ons, %d after the change, each within 1 ms of its "
          "place on the tempo map (but the roll's first, %d late, at most %.2f ms): %s"
          % (at, len(ons), len(after), late, latest, bad[:4]) + xrun_note())

    def straight_beats(f):
        return f / rate * 2

    # a relocation while rolling: to transport frame 50000 (beat 2.08) at
    # 2.0 s (beat 3), the Song Position the next sixteenth (2.25)
    rate, events, _ = jack_events(master(name, 120, 4, "2.0:locate=50000"))
    ons = note_ons(events, 1)
    moved = moves(TRACE)
    bad, latest, late = off_grid(ons, rate, moved, straight_beats, lambda b: 120)
    after = [tf for tf, n, _ in ons if moved and tf >= 50000 and tf < 60000]
    check(len(moved) >= 2 and not bad and after and min(after) >= 54000 - rate * 0.001,
          "a relocation while rolling (to frame 50000, beat 2.08): every note on on its step's "
          "place (the first after the start and the jump %d late, at most %.2f ms), none for "
          "the old place, the new place from its next sixteenth (frame %s): %s"
          % (late, latest, min(after) if after else None, bad[:4]) + xrun_note())

    # a stop at 1.9 s, a locate to frame 79200 (beat 3.3) and a start
    # elsewhere (Continue at the next sixteenth, 3.5) at 2.3 s
    rate, events, acts = jack_events(master(name, 120, 4, "1.9:stop", "2.1:locate=79200",
                                            "2.3:start"))
    ons = note_ons(events, 1)
    stopped = [e for e in events if not e[3] and len(e[2]) == 3 and e[2][0] & 0xF0 == 0x90
               and e[2][2] > 0]
    moved = moves(TRACE)
    bad, latest, late = off_grid(ons, rate, moved, straight_beats, lambda b: 120)
    after = [tf for tf, _, _ in ons if tf >= 79200]
    first_after = min(after) if after else None
    check(not stopped and not bad and after and first_after >= 84000 - rate * 0.001
          and first_after <= 84000 + 2 * PERIOD + rate * 0.001,
          "a stop and a continue at beat 3.3: no note on while stopped (%d), every note on on its "
          "step's place (the first ones after a start %d late, at most %.2f ms), the first after "
          "the continue the sixteenth at 3.5 (frame %s): %s"
          % (len(stopped), late, latest, first_after, bad[:4]) + xrun_note())
    command(an, slot, 4)
    log.wait("PAT removed")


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
    check(len(ons) >= 30 and spread < 1.0 * SLOW and abs(latency) <= LATENCY_MS
          and loads.count >= 3,
          "120 BPM, 1/16 during %d loads (%s): %d note ons within %.3f ms of the grid "
          "(latency %.3f ms); %d made late (after their time) by the engine"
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
        rec = master(name, 120, 3.2, *script, inputs=True)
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
    rec_b = jacktest(names[b], "--no-input", seconds=3.5)
    rate, events, _ = jack_events(master(names[a], 120, 3.5))
    _, events_b, _ = jack_events(rec_b)
    ons_a = note_ons(events)
    ons_b = note_ons(events_b)
    check(ons_a and all(c == 1 and 60 <= n < 76 for _, n, c in ons_a),
          "slot %d's client: only its own notes (channel 1, 60-75): %d" % (a, len(ons_a)))
    check(ons_b and all(c == 10 and n in (36, 42) for _, n, c in ons_b),
          "slot %d's client: only its own (channel 10, kick 36 and hat 42): %d" % (b, len(ons_b)))
    spread, latency, _ = grid_spread(ons_b, rate, 120, straight(0.25))
    kicks = [int(round((tf / rate * 2) / 0.25)) % 8 for tf, n, _ in ons_b if n == 36]
    check(spread < 1.0 and abs(latency) <= LATENCY_MS and set(kicks) == {0, 3, 6},
          "slot %d's drums on the grid (within %.3f ms, latency %.3f ms), the kick E(3, 8) on "
          "steps %s" % (b, spread, latency, sorted(set(kicks))) + xrun_note())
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


def child_clock(lib):
    """a runtime on MIDI clock (ANTON_TRANSPORT_MIDI): a 16-step pattern of
    sixteenths against build/jacktest's clock at 120 BPM into Port 1 in;
    the note ons' frames against their pulses' (JSON)"""
    an = z.anton(lib)
    work = Path(tempfile.mkdtemp(prefix="anton-pattest-"))
    an.create(str(work), transport=z.ANTON_TRANSPORT_MIDI, lua_watchdog_ms=250 * SLOW)
    log = Log(an)
    name = "anton-pt-clk"
    an.source_load(3, FIXTURE, jackname=name, timeout_ms=60000 * SLOW)
    log.wait("pattern fixture ready")
    command(an, 3, 1)
    log.wait("PAT made main")
    reader = jacktest(name, "--no-input", seconds=5.5)
    time.sleep(0.3)
    sender = subprocess.Popen([str(JACKTEST), name, "--clock", "120", "--no-read", "--seconds",
                               str(5.0 * SLOW), "--wait", "20", "0.5:clockstart",
                               "4.5:clockstop"], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True)
    out, _ = sender.communicate(timeout=120 * SLOW)
    rate, events, _ = jack_events(reader)
    clk0 = per_pulse = None
    for line in out.splitlines():
        if line.startswith("clk0 "):
            clk0, per_pulse = int(line.split()[1]), float(line.split()[2])
    result = {"period": PERIOD, "rate": rate, "clk0": clk0, "offsets": [], "first": [],
              "wrong": []}
    if clk0 is not None:
        step = 6 * per_pulse
        for frame, _, d, _ in events:
            if len(d) == 3 and d[0] & 0xF0 == 0x90 and d[2] > 0:
                k = int(round(((frame - clk0) & 0xFFFFFFFF) / step))
                off = (((frame - clk0) & 0xFFFFFFFF) - k * step) / rate * 1000
                if d[1] != 60 + k % 16:
                    result["wrong"].append((k, d[1]))
                (result["first"] if k < 4 else result["offsets"]).append(round(off, 4))
    command(an, 3, 4)
    an.source_unload(3, timeout_ms=30000 * SLOW)
    an.destroy()
    print(json.dumps(result))


def test_midi_clock(lib):
    print("-- MIDI clock as the transport: an external master into Port 1 in")
    child = subprocess.run([sys.executable, __file__, "--lib", lib, "--child", "clock"],
                           capture_output=True, text=True, timeout=300 * SLOW)
    result = None
    for line in child.stdout.splitlines():
        if line.startswith("{"):
            result = json.loads(line)
    if not check(result is not None and result["clk0"] is not None,
                 "the child ran (%s)" % (child.stderr.strip().splitlines()[-1:] or "")):
        return None
    offsets, first = result["offsets"], result["first"]
    latency = sorted(offsets)[len(offsets) // 2] if offsets else 99.0
    spread = max(abs(o) for o in offsets) if offsets else 99.0
    period_ms = result["period"] / result["rate"] * 1000
    check(len(offsets) >= 24 and abs(latency) <= LATENCY_MS and spread < 1.0
          and not result["wrong"],
          "120 BPM, 1/16 on MIDI clock: %d note ons within %.3f ms of their pulses' frames "
          "(latency %.3f ms), each step's note on its step: %s"
          % (len(offsets), spread, latency, result["wrong"][:4] or "yes"))
    check(first and all(-1.0 < o <= 3 * period_ms + 1.0 for o in first),
          "the first beat after the Start: %s ms late (the Start reaches the engine a period "
          "after its frame; at most three %d-frame periods)"
          % (", ".join("%.2f" % o for o in first), result["period"]))
    return spread, latency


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
    if args.child == "clock":
        child_clock(args.lib)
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
            test_moves(an, log, 3, names[3])
            errors_before = [text for level, _, text in log.take() if level == z.ANTON_LOG_ERROR]
            spread, loads, late = test_load(an, log, 3, names[3])
            # what the other presets' loads logged is theirs
            log.clear()
            log.lines = [(z.ANTON_LOG_ERROR, 0, text) for text in errors_before]
            summary["during loads 1/16 120"] = spread
            test_note_offs(an, log, 3, names[3], work)
            test_two_sources(an, log, 3, 7, names)
            clock = test_midi_clock(args.lib)
            if clock:
                summary["MIDI clock 1/16 120"] = clock[0]
                summary["latency MIDI clock"] = clock[1]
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
