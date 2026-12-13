#!/usr/bin/env python3
"""modulation_test.py - the modulation engine through libanton
(docs/modulation.md; the generators, sync, the parameter's MIDI out and the
API's errors are tests/modulation.sim's):

- two sources (tests/fixtures/modulation/modtest in slots 3 and 7), each
  with its own modulation on its pipe "lfo": both lanes in the table with
  their slots, each at the engine's 1 kHz before the throttle (anton_lanes
  "timing", every interval 1 ms by its stamp), published at the higher
  lane_rate (1000 here), anton_stats "modulation";
- teardown with the context: a state restore (the script makes its own
  again: still one per source), an unload (its lane and its modulations
  gone, the other source's running on), a reload;
- paint purity: a paint that makes a modulation is warned (counted under
  "modulation.lfo") and the modulation made; refused in a child runtime
  (none made);
- the Lua watchdog untouched: a callback target that never returns is cut
  by the watchdog as any Lua is (counted, logged), and the engine's samples
  go on at 1 kHz meanwhile;
- with --jack: the parameter's MIDI out on its source's client only, at
  most at its rate (a saw at 50 a second: never two CCs within 20 ms, each
  a new value) and none on the other source's; a square synced to the beat
  under a JACK timebase master that changes tempo (100 to 150 BPM): every
  edge on the master's beat or half beat after the change (phase-locked to
  the transport, not to the time at a tempo); an envelope triggered by the
  notes into the source's input.

    tests/modulation_test.py [--lib build/libanton.so] [--jack]
    tests/modulation_test.py --lib build-asan/libanton.so [--jack]
    tests/modulation_test.py --lib build-tsan/libanton.so [--jack]
"""
import argparse
import json
import math
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton as z  # noqa: E402

FIXTURE = HERE / "fixtures" / "modulation" / "modtest.epr"
JACKTEST = REPO / "build" / "jacktest"
CMD = 6  # the fixture's command control
failures = []
SLOW = 1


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

    def clear(self):
        self.take()
        self.lines = []


def command(an, slot, value):
    """the fixture's command(): CMD to 0 and then to the scenario's number
    (value functions run in the map's pass, every 25 ms: each change gets
    its own pass)"""
    an.set_value(slot, CMD, 0)
    time.sleep(0.06)
    an.set_value(slot, CMD, value)
    time.sleep(0.06)


def lane(an, slot, name="lfo"):
    for entry in an.lanes(slot):
        if entry["name"] == name and entry["slot"] == slot:
            return entry
    return None


def modulation_stats(an):
    return an.stats()["modulation"]


def test_two_sources(an, log, jack):
    print("-- two sources, each with its own modulation on its pipe")
    for slot in (3, 7):
        an.source_load(slot, FIXTURE, jackname=("anton-mt-%d" % slot) if jack else None,
                       timeout_ms=60000 * SLOW)
    time.sleep(0.3)
    stats = modulation_stats(an)
    check(stats["active"] == 2 and stats["rate"] == 1000,
          "anton_stats modulation: 2 active at 1000 Hz: %s" % stats)
    # the range the modulation declares (reported whatever has been seen)
    first = lane(an, 3)
    check(first is not None and first["range"] == "0..1" and first["declared"] == "0..1",
          "the declared range: %s" % str(first and (first["range"], first["declared"])))
    for slot in (3, 7):
        lane(an, slot)  # the timing from now
    t0 = time.time()
    seqs = {}
    while time.time() - t0 < 1.0:
        samples, _ = an.read_lanes()
        for slot, name, _, seq in samples:
            seqs.setdefault((slot, name), []).append(seq)
        time.sleep(0.005)
    span = time.time() - t0
    for slot in (3, 7):
        entry = lane(an, slot)
        timing = entry and entry["timing"]
        check(entry is not None and entry["range"] == "0..1" and entry["declared"] == "0..1",
              "slot %d's lane lfo, its own slot, range 0..1 (declared by the modulation): %s"
              % (slot, entry and (entry["range"], entry["declared"])))
        rate = timing["intervals"] / span if timing else 0
        # on the grid: each stamp a whole number of ms after the last (one
        # when no tick was missed; a sanitizer's build may miss a few)
        check(timing is not None and rate >= 900 / SLOW and rate <= 1100
              and abs(timing["stampMeanMs"] - 1) < 0.05 * SLOW
              and (timing["stampMaxMs"] <= 1.001 or SLOW > 1),
              "slot %d: %.0f samples/s, every stamp 1 ms apart (mean %.3f, max %.3f ms)"
              % (slot, rate, timing["stampMeanMs"] if timing else 0,
                 timing["stampMaxMs"] if timing else 0))
        seq = seqs.get((slot, "lfo"), [])
        published = (seq[-1] - seq[0]) / span if len(seq) > 1 else 0
        check(published >= 700,
              "slot %d: published at the higher lane_rate: %.0f a second (lane_rate 1000; 200 "
              "by default)" % (slot, published))
    command(an, 3, 1)
    line = log.wait("MOD stats")
    check(line is not None and "active=1 all=2" in line, "the script sees its own: %s" % line)


def test_teardown(an, log, work, jack):
    print("-- teardown with the context: state restore, unload, reload")
    state = work / "slot3.json"
    an.state_get(3, str(state))
    command(an, 3, 3)  # a second modulation in slot 3
    log.wait("MOD saw made")
    check(modulation_stats(an)["active"] == 3, "slot 3's second modulation: 3 active")
    samples7 = lane(an, 7)["samples"]
    an.state_set(3, str(state), timeout_ms=60000 * SLOW)
    time.sleep(0.3)
    check(modulation_stats(an)["active"] == 2,
          "after slot 3's state restore: 2 active (its old ones ended, its script made its LFO "
          "again): %s" % modulation_stats(an)["active"])
    check(lane(an, 7)["samples"] > samples7 + 200, "slot 7 ran on meanwhile")
    an.source_unload(7, timeout_ms=30000 * SLOW)
    time.sleep(0.2)
    check(modulation_stats(an)["active"] == 1 and lane(an, 7) is None,
          "slot 7 unloaded: its modulation and its lane gone (1 active)")
    s3 = lane(an, 3)["samples"]
    time.sleep(0.3)
    check(lane(an, 3)["samples"] >= s3 + 250, "slot 3 runs on")
    command(an, 3, 3)
    log.wait("MOD saw made")
    an.source_load(3, FIXTURE, jackname="anton-mt-3" if jack else None, timeout_ms=60000 * SLOW)
    time.sleep(0.2)
    check(modulation_stats(an)["active"] == 1, "slot 3 reloaded: only its onReady LFO (1 active)")


def test_purity(an, log, mode_name):
    print("-- paint purity: a paint that makes a modulation (%s)" % mode_name)
    before = an.stats()["widgets"]["impure"]
    command(an, 3, 6)
    time.sleep(0.1)
    an.request_paint(3, 5)
    painted = log.wait("MOD painted")
    if painted is None:
        print("  (log: %s)" % [t for _, _, t in log.take()][-8:])
    command(an, 3, 7)
    made = log.wait("MOD made=")
    after = an.stats()["widgets"]["impure"]
    counted = after["byApi"].get("modulation.lfo", 0) - before["byApi"].get("modulation.lfo", 0)
    return painted, made, counted


def test_watchdog(an, log):
    print("-- the Lua watchdog untouched: a callback that never returns")
    cuts0 = an.stats()["luaWatchdog"]["cuts"]
    lane(an, 3)
    command(an, 3, 2)
    log.wait("MOD loop made")
    time.sleep(2.5)
    entry = lane(an, 3)
    stats = an.stats()
    cuts = stats["luaWatchdog"]["cuts"] - cuts0
    check(cuts >= 2, "the watchdog cut the callback %d times (as any Lua)" % cuts)
    check(stats["modulation"]["errors"] >= 2, "the engine counted the callback's errors: %d"
          % stats["modulation"]["errors"])
    rate = entry["timing"]["intervals"] / 2.5 if entry and entry["timing"] else 0
    check(rate >= 600, "the engine's samples went on meanwhile: %.0f a second" % rate)
    command(an, 3, 9)
    line = log.wait("MOD loops=")
    check(line is not None and int(line.split("=")[1]) >= 2, "the callback ran again: %s" % line)
    command(an, 3, 5)
    log.wait("MOD stopped")


def build_jacktest():
    source = HERE / "tools" / "jacktest.c"
    if JACKTEST.exists() and JACKTEST.stat().st_mtime >= source.stat().st_mtime:
        return True
    JACKTEST.parent.mkdir(parents=True, exist_ok=True)
    return subprocess.run(["cc", "-O2", "-o", str(JACKTEST), str(source), "-ljack", "-lm"],
                          stderr=subprocess.DEVNULL).returncode == 0


def jacktest(target, *args, seconds=3.0):
    return subprocess.Popen([str(JACKTEST), target, "--seconds", str(seconds * SLOW), "--wait", "20"]
                            + [str(a) for a in args], stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True)


def jack_events(process):
    out, _ = process.communicate(timeout=120 * SLOW)
    rate, events = 48000, []
    for line in out.splitlines():
        parts = line.split()
        if parts[:1] == ["rate"]:
            rate = int(parts[1])
        elif parts[:1] == ["ev"]:
            events.append((int(parts[1]), int(parts[2]), bytes(int(b, 16) for b in parts[4:]),
                           parts[3] == "1"))
    return rate, events


def cc74(events, rolling_only=False):
    return [(f, tf, d[2]) for f, tf, d, rolling in events
            if len(d) == 3 and d[0] == 0xB0 and d[1] == 74 and (rolling or not rolling_only)]


def tempo_map_beats(frame, rate, bpm, change_frame, change_bpm):
    if frame < change_frame:
        return frame / rate * bpm / 60.0
    return change_frame / rate * bpm / 60.0 + (frame - change_frame) / rate * change_bpm / 60.0


def test_jack(an, log):
    print("-- JACK: the parameter's MIDI out (owner, rate, on change); sync under a tempo change")
    if not build_jacktest():
        check(False, "build/jacktest could not be built")
        return
    an.source_load(7, FIXTURE, jackname="anton-mt-7", timeout_ms=60000 * SLOW)
    time.sleep(0.3)
    mine = jacktest("anton-mt-3", seconds=2.5)
    other = jacktest("anton-mt-7", seconds=2.5)
    time.sleep(0.5)
    command(an, 3, 3)  # the saw, 50 a second
    rate, events = jack_events(mine)
    _, others = jack_events(other)
    command(an, 3, 5)
    ccs = cc74(events)
    gaps = [(b[0] - a[0]) / rate * 1000 for a, b in zip(ccs, ccs[1:])]
    repeats = sum(1 for a, b in zip(ccs, ccs[1:]) if a[2] == b[2])
    # 20 ms apart by the engine's stamps; their JACK frames within a
    # millisecond and a half of that (when each went out)
    check(len(ccs) >= 50 and gaps and min(gaps) >= 18.5 and repeats == 0,
          "slot 3's client: %d CC 74 of the saw, never two within 20 ms (min %.1f ms by the "
          "JACK frames), none repeating a value" % (len(ccs), min(gaps) if gaps else 0))
    check(not cc74(others), "slot 7's client: none of them (%d)" % len(cc74(others)))

    # sync: a square on the beat, the master at 100 BPM then 150 from frame 48000
    change, bpm, later = 48000, 100.0, 150.0
    command(an, 3, 4)
    log.wait("MOD beat made")
    master = jacktest("anton-mt-3", "--master", bpm, "--tempo-change", "%d:%g" % (change, later),
                      "--bbt-offset", "0.2:locate=0", "0.5:start", seconds=5)
    rate, events = jack_events(master)
    command(an, 3, 5)
    edges = cc74(events, rolling_only=True)
    beats = [(tempo_map_beats(tf, rate, bpm, change, later), v) for _, tf, v in edges]
    after = [(b, v) for b, v in beats if b > change / rate * bpm / 60.0 + 1.0]
    # 127 on the beat, 0 on its half: the offset from there in beats; their
    # constant latency (a JACK period) taken out as the median
    offsets = [((b - (0 if v == 127 else 0.5)) + 0.5) % 1 - 0.5 for b, v in after]
    latency = sorted(offsets)[len(offsets) // 2] if offsets else 0
    spread = max((abs(o - latency) for o in offsets), default=1) * 60.0 / later
    if os.environ.get("MODTEST_DEBUG"):
        print("  edges:", [("%.3f" % b, v) for b, v in beats])
    check(len(after) >= 8 and spread < 0.004 * SLOW,
          "%d edges of the synced square after the tempo change, each on the master's beat or "
          "half beat within %.4f s (latency %.4f beats)" % (len(after), spread, latency))

    # an envelope from the notes into the source's input
    command(an, 3, 8)
    log.wait("MOD envelope made")
    notes = jacktest("anton-mt-3", "0.5:note=60", "1.5:note=62", seconds=2.5)
    rate, events = jack_events(notes)
    command(an, 3, 5)
    values = [v for _, _, v in cc74(events)]
    # its first sample is up to a millisecond after the note (1 - 0.005 of
    # the decay gone): 126 or 127
    peaks = sum(1 for i, v in enumerate(values) if v >= 120 and (i == 0 or values[i - 1] < 60))
    check(peaks == 2 and values and values[-1] == 0,
          "the envelope: CUTOFF up to the top at each of the two notes and back to 0 (%d peaks, "
          "%d CCs)" % (peaks, len(values)))
    an.source_unload(7, timeout_ms=30000 * SLOW)


def child_refuse(lib):
    """a child runtime with paint purity refused"""
    an = z.anton(lib)
    work = Path(tempfile.mkdtemp(prefix="anton-modtest-"))
    an.create(str(work), transport=z.ANTON_TRANSPORT_MIDI, paint_purity=z.ANTON_PAINT_PURITY_REFUSE)
    log = Log(an)
    an.source_load(3, FIXTURE, timeout_ms=60000 * SLOW)
    painted, made, counted = test_purity(an, log, "refused")
    print(json.dumps({"painted": painted, "made": made, "counted": counted}))
    an.destroy()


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
    work = Path(tempfile.mkdtemp(prefix="anton-modtest-"))
    an.create(str(work), lane_rate=1000,
              transport=z.ANTON_TRANSPORT_JACK if args.jack else z.ANTON_TRANSPORT_MIDI)
    log = Log(an)
    test_two_sources(an, log, args.jack)
    test_teardown(an, log, work, args.jack)
    painted, made, counted = test_purity(an, log, "warned")
    check(painted is not None and "made=true" in painted and made is not None
          and "made=true running=true" in made and counted >= 1,
          "warned: the paint's modulation made and running, counted under modulation.lfo (%d)"
          % counted)
    child = subprocess.run([sys.executable, __file__, "--lib", args.lib, "--child", "refuse"],
                           capture_output=True, text=True, timeout=300 * SLOW)
    result = None
    for line in child.stdout.splitlines():
        if line.startswith("{"):
            result = json.loads(line)
    check(result is not None and result["made"] and "made=false" in result["made"]
          and result["counted"] >= 1,
          "refused (a child runtime): no modulation made from the paint, the call counted: %s"
          % result)
    test_watchdog(an, log)
    if args.jack:
        test_jack(an, log)
    errors = [text for level, _, text in log.take() if level == z.ANTON_LOG_ERROR
              and "watchdog" not in text and "modulation callback" not in text]
    check(not errors, "no error lines in the log (but the watchdog's): %s" % errors[:3])
    an.source_unload(3, timeout_ms=30000 * SLOW)
    an.destroy()
    print("%d failure(s)" % len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
