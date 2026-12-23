#!/usr/bin/env python3
"""timing_test.py - MIDI in frames through a source's JACK client
(docs/native-timing-plan.md T1, T2, T5; tests/timing_rt_test.c is the same
through a host-I/O port, without JACK):

- midi.at: the fixture (tests/fixtures/timing) sends a note every 12.5 ms
  with midi.at ahead of its time; build/jacktest reads the source's
  midi_out with each event's frame. Each onset against its scheduled time
  (the grid S + k * 12.5 ms, its phase the onsets' median): within
  MAX_SPREAD_MS (a frame and the stamp's rounding) idle and while other
  presets load into another slot, none missing;
- a modulation's square at 10 Hz on CC 74: its edges on the 50 ms grid the
  same way, idle and during the loads; the 14-bit CC 1's pairs at one frame;
- with --compare, the same in a child runtime with midi_horizon_us = -1 (the
  firmware's output timer, API 20's behaviour): the figures only.

    tests/timing_test.py --jack [--lib build/libanton.so] [--compare]

Without --jack: a skip (77). JACK tests run in the test VM (tools/vm-test.sh),
never on a host with the owner's audio setup.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton as z  # noqa: E402
import pattern_test as pt  # noqa: E402

FIXTURE = HERE / "fixtures" / "timing" / "timing.epr"
MAX_SPREAD_MS = 0.1
STEP_MS = 12.5
EDGE_MS = 50.0
CMD = 6
failures = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def command(an, slot, value):
    an.set_value(slot, CMD, 0)
    time.sleep(0.03)
    an.set_value(slot, CMD, value)
    time.sleep(0.03)


RATES = []  # each grid's fitted step against the scheduled one (ppm)


def grid(frames, rate, step_ms):
    """how far each onset (its frame's time by the server's clock, us:
    jack_frames_to_time, the mapping a client placing by time uses, so a
    dummy driver's frames running off CLOCK_MONOTONIC in a busy VM do not
    count) is from a grid of step_ms: (count, largest ms, p99 ms, over
    MAX_SPREAD_MS, missing). The grid is fitted (least squares over the
    steps): its phase, and its step (RATES: how far off the scheduled one)"""
    frames = [f for f in frames if f is not None]
    rate = 1e6  # (the times are us)
    if len(frames) < 3:
        return len(frames), 99.0, 99.0, len(frames), 0
    step = step_ms * rate / 1000.0
    base = frames[0]
    ks = [round((f - base) / step) for f in frames]
    n = len(frames)
    mk, mf = sum(ks) / n, sum(f - base for f in frames) / n
    sxx = sum((k - mk) ** 2 for k in ks)
    slope = sum((k - mk) * (f - base - mf) for k, f in zip(ks, frames)) / sxx if sxx else step
    RATES.append((slope / step - 1.0) * 1e6)
    offs, missing, last = [], 0, None
    for k, f in zip(ks, frames):
        x = f - base - (mf + (k - mk) * slope)
        offs.append(abs(x) / rate * 1000.0)
        if last is not None and k > last + 1:
            missing += k - last - 1
        last = k
    s = sorted(offs)
    return n, s[-1], s[min(len(s) - 1, len(s) * 99 // 100)], \
        sum(1 for o in offs if o > MAX_SPREAD_MS), missing


def note_times(events):
    """the note ons' times (us, the server's clock)"""
    return [t for _, t, d in events if len(d) == 3 and d[0] == 0x90 and d[2] > 0]


def edge_times(events):
    out, last = [], None
    for _, t, d in events:
        if len(d) == 3 and d[0] == 0xB0 and d[1] == 74:
            if last is not None and d[2] != last:
                out.append(t)
            last = d[2]
    return out


def pairs(events):
    ccs = [(f, d) for f, _, d in events if len(d) == 3 and d[0] == 0xB0 and d[1] in (1, 33)]
    n = split = 0
    for i, (f, d) in enumerate(ccs):
        if d[1] == 1:
            n += 1
            if i + 1 >= len(ccs) or ccs[i + 1][1][1] != 33 or ccs[i + 1][0] != f:
                split += 1
    return n, split


def disturbed(an, what):
    """the firmware thread held by a load longer than the horizon and a
    period (2 periods + 2 ms), or the server missing cycles: the late and
    missing ones are the machine's then (said; only most of them checked)"""
    block = float(an.stats()["firmware"].get("longestLoadBlockMs", 0))
    limit = 2.0 * pt.PERIOD * 1000.0 / 48000 + 2.0
    yes = block > limit or bool(pt.XRUNS)
    print("(%s: the longest load held the firmware thread %.1f ms (the horizon and a period: %.1f)%s%s)"
          % (what, block, limit, pt.xrun_note(), ": late and missing ones are the machine's" if yes else ""),
          flush=True)
    return yes


def events_of(process):
    """pattern_test's jack_events, each event with its frame's time by the
    server's clock as well (jacktest --times): [(frame, usecs, bytes)]; the
    rate, and pt.PERIOD and pt.XRUNS set"""
    out, _ = process.communicate(timeout=120 * pt.SLOW)
    rate, events, cycles = 48000, [], []
    for line in out.splitlines():
        parts = line.split()
        if parts[:1] == ["rate"]:
            rate = int(parts[1])
            if parts[2:3] == ["period"]:
                pt.PERIOD = int(parts[3])
        elif parts[:1] == ["ev"]:
            events.append([int(parts[1]), None, bytes(int(b, 16) for b in parts[4:])])
        elif parts[:1] == ["et"] and events:
            events[-1][1] = int(parts[1])
        elif parts[:1] == ["tp"]:
            cycles.append(int(parts[1]))
    pt.XRUNS = [(a, (b - a) // pt.PERIOD - 1) for a, b in zip(cycles, cycles[1:])
                if b - a > pt.PERIOD]
    return rate, events


def recorder(name, seconds):
    return pt.jacktest(name, "--no-input", "--trace", "--times", seconds=seconds)


def record(name, seconds):
    return events_of(recorder(name, seconds))


def run(lib, horizon, timed_checks):
    """one runtime: the figures {what: (count, largest, p99, over, missing)}"""
    an = z.anton(lib)
    work = Path(tempfile.mkdtemp(prefix="anton-timing-"))
    an.create(str(work), transport=z.ANTON_TRANSPORT_INTERNAL, midi_horizon_us=horizon)
    log = pt.Log(an)
    name = "anton-tt-3"
    an.source_load(3, FIXTURE, jackname=name, timeout_ms=60000)
    check(log.wait("timing fixture ready") is not None, "the fixture loaded (horizon %d)" % horizon)
    figures = {}

    command(an, 3, 1)
    log.wait("TIM at on")
    time.sleep(0.4)
    rate, events = record(name, 3)
    figures["midi.at idle"] = grid(note_times(events), rate, STEP_MS)
    loads = pt.Loads(an)
    proc = recorder(name, 4)
    time.sleep(0.5)
    loads.start()
    rate, events = events_of(proc)
    loads.stop.set()
    loads.join(timeout=60)
    figures["midi.at loads"] = grid(note_times(events), rate, STEP_MS)
    rough = {"midi.at loads": disturbed(an, "midi.at during loads")}
    an.source_unload(1, timeout_ms=30000)
    command(an, 3, 2)
    log.wait("TIM at off")

    command(an, 3, 3)
    log.wait("TIM mod on")
    time.sleep(0.3)
    rate, events = record(name, 3)
    figures["CC idle"] = grid(edge_times(events), rate, EDGE_MS)
    n, split = pairs(events)
    loads = pt.Loads(an)
    proc = recorder(name, 4)
    time.sleep(0.5)
    loads.start()
    rate, events = events_of(proc)
    loads.stop.set()
    loads.join(timeout=60)
    figures["CC loads"] = grid(edge_times(events), rate, EDGE_MS)
    rough["CC loads"] = disturbed(an, "the square during loads")
    an.source_unload(1, timeout_ms=30000)
    command(an, 3, 5)
    stats = an.stats()
    source = [s for s in stats["sources"] if s["slot"] == 3][0]
    jack = source.get("jack", {})

    print("-- horizon %d, period %d frames at %d Hz (%s loads): %s" % (
        horizon, pt.PERIOD, rate, loads.count, json.dumps(
            {k: "%d onsets, largest %.3f ms, p99 %.3f ms, %d over %.1f, %d missing" % (
                v[0], v[1], v[2], v[3], MAX_SPREAD_MS, v[4]) for k, v in figures.items()})),
        flush=True)
    print("   the onsets' fitted step against the scheduled one: %s ppm" % ", ".join(
        "%+.0f" % r for r in RATES[-4:]), flush=True)
    print("   jack: aheadPlaced %s aheadLate %s aheadDropped %s; midiAt %s; firmware "
          "longestStallMs %s" % (jack.get("aheadPlaced"), jack.get("aheadLate"),
                                 jack.get("aheadDropped"), stats.get("midiAt"),
                                 stats["firmware"].get("longestStallMs")), flush=True)
    if timed_checks:
        c, big, p99, over, missing = figures["midi.at idle"]
        check(c >= 200 and big <= MAX_SPREAD_MS and missing == 0,
              "midi.at idle: %d notes within %.3f ms of their scheduled times' grid, %d missing"
              % (c, big, missing) + pt.xrun_note())
        c, big, p99, over, missing = figures["midi.at loads"]
        check(c >= 250 and over * 20 <= c and missing == 0 if not rough["midi.at loads"]
              else c >= 200 and over * 5 <= c,
              "midi.at during loads: %d notes, %d over %.1f ms (p99 %.3f), %d missing"
              % (c, over, MAX_SPREAD_MS, p99, missing) + pt.xrun_note())
        c, big, p99, over, missing = figures["CC idle"]
        check(c >= 50 and big <= MAX_SPREAD_MS and missing == 0 and n >= 200 and split == 0,
              "CC 74 square idle: %d edges within %.3f ms of the 50 ms grid, %d missing; 14-bit "
              "CC 1: %d pairs, %d not at one frame" % (c, big, missing, n, split) + pt.xrun_note())
        c, big, p99, over, missing = figures["CC loads"]
        check(c >= 60 and over * 20 <= c and missing == 0 if not rough["CC loads"]
              else c >= 50 and over * 5 <= c,
              "CC 74 square during loads: %d edges, %d over %.1f ms (p99 %.3f), %d missing"
              % (c, over, MAX_SPREAD_MS, p99, missing) + pt.xrun_note())
    an.source_unload(3, timeout_ms=30000)
    an.destroy()
    return figures


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--jack", action="store_true")
    parser.add_argument("--compare", action="store_true")
    parser.add_argument("--horizon", type=int, default=0)
    parser.add_argument("--child", action="store_true")
    args = parser.parse_args()
    if not args.jack:
        print("skip: tests/timing_test.py needs --jack (a JACK server: the test VM)")
        return 77
    if not pt.build_jacktest():
        check(False, "build/jacktest could not be built")
        return 1
    run(args.lib, args.horizon, timed_checks=args.horizon >= 0 and not args.child)
    if args.compare and not args.child:
        print("-- the same with the output timer (midi_horizon_us = -1), for comparison")
        subprocess.run([sys.executable, __file__, "--jack", "--lib", args.lib, "--horizon", "-1",
                        "--child"], timeout=600)
    print("%d failure(s)" % len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
