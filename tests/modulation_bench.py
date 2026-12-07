#!/usr/bin/env python3
"""modulation_bench.py - how fast and how evenly a modulation reaches its
lane and its MIDI CC, through libanton (docs/modulation.md "Measured").

For each LFO preset, each condition, a window of --seconds:

- the lane (the data pipe "lfo" in Lua, the engine's pipe target): the
  library's tap timing (anton_lanes "timing", before the lane_rate
  throttle; lane_rate 2000 here): samples a second, the interval between
  arrivals (mean, sd, max), between the samples' own stamps, the largest
  step;
- with --jack, the 14-bit CC 1 on the source's midi_out, recorded by
  build/jacktest with JACK frame times: messages a second, the interval
  (mean, sd, 99th percentile, max) and the step in 14-bit units (mean, max).

Presets: "lua" (tests/fixtures/modulation/lualfo: the timer at its 10 ms,
the phase from the clock), "engine" (englfo: modulation.lfo with a pipe and
a parameter target), "sendlfo" (data/Send LFO.eproj: its 20 ms timer, CC
switched on, 14 bit). Conditions: "idle"; "load" (another preset loaded into
slot 1 again and again: each load holds the firmware thread a few ms);
"screen" (the screen switched between the LFO's source and Euclidean every
100 ms: a full repaint each time).

    tests/modulation_bench.py [--lib build/libanton.so] [--jack] [--seconds 5]
                              [--presets lua,engine,sendlfo] [--conditions idle,load,screen]
                              [--json FILE]
"""
import argparse
import json
import math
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

DATA = Path(os.environ.get("ANTON_DATA", REPO / "data"))
FIXTURES = HERE / "fixtures" / "modulation"
JACKTEST = REPO / "build" / "jacktest"
PRESETS = {
    "lua": FIXTURES / "lualfo.epr",
    "engine": FIXTURES / "englfo.epr",
    "sendlfo": DATA / "Send LFO.eproj",
}
EUCLIDEAN = DATA / "Euclidean 1.2.eproj"
LOAD_PRESETS = [DATA / "Euclidean 1.2.eproj", DATA / "CARTESIAN 1.0.eproj",
                HERE / "fixtures" / "engine" / "source.epr"]
JACKNAME = "anton-modbench"


def build_jacktest():
    source = HERE / "tools" / "jacktest.c"
    if JACKTEST.exists() and JACKTEST.stat().st_mtime >= source.stat().st_mtime:
        return True
    JACKTEST.parent.mkdir(parents=True, exist_ok=True)
    return subprocess.run(["cc", "-O2", "-o", str(JACKTEST), str(source), "-ljack", "-lm"],
                          stderr=subprocess.DEVNULL).returncode == 0


def stats(values):
    if not values:
        return None
    n = len(values)
    mean = sum(values) / n
    sd = math.sqrt(max(0.0, sum(v * v for v in values) / n - mean * mean))
    ordered = sorted(values)
    p99 = ordered[min(n - 1, int(round(0.99 * (n - 1))))]
    return {"n": n, "mean": mean, "sd": sd, "p99": p99, "max": ordered[-1]}


def cc14_samples(events, rate):
    """[(seconds, value)] of the 14-bit CC 1 on channel 1 (MSB then LSB)"""
    out, msb = [], None
    for frame, data in events:
        if len(data) == 3 and data[0] == 0xB0:
            if data[1] == 1:
                msb = data[2]
            elif data[1] == 33 and msb is not None:
                out.append((frame / rate, msb << 7 | data[2]))
    return out


def record_midi(seconds):
    process = subprocess.Popen([str(JACKTEST), JACKNAME, "--seconds", str(seconds), "--wait", "10"],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    return process


def parse_midi(process):
    out, _ = process.communicate(timeout=120)
    rate, events = 48000, []
    for line in out.splitlines():
        parts = line.split()
        if parts[:1] == ["rate"]:
            rate = int(parts[1])
        elif parts[:1] == ["ev"]:
            events.append((int(parts[1]), bytes(int(b, 16) for b in parts[4:])))
    return rate, events


class Disturbance(threading.Thread):
    """the condition: loads into slot 1, or screen switches, until stopped"""

    def __init__(self, an, kind, lfo_slot):
        super().__init__(daemon=True)
        self.an, self.kind, self.lfo_slot = an, kind, lfo_slot
        self.stop = threading.Event()
        self.count = 0

    def run(self):
        presets = [p for p in LOAD_PRESETS if p.exists()]
        k = 0
        while not self.stop.is_set():
            try:
                if self.kind == "load":
                    self.an.source_load(1, presets[k % len(presets)], timeout_ms=60000)
                    k += 1
                    self.count += 1
                    time.sleep(0.05)
                elif self.kind == "screen":
                    self.an.source_foreground(1 if self.count % 2 else self.lfo_slot)
                    self.count += 1
                    time.sleep(0.1)
                else:
                    time.sleep(0.05)
            except z.AntonError as error:
                print("  (disturbance: %s)" % error, flush=True)
                time.sleep(0.1)


def lane_timing(an, slot):
    for lane in an.lanes(slot):
        if lane["name"] == "lfo" or lane["name"] == "output":
            return lane
    return None


def measure(an, preset_name, condition, seconds, jack):
    result = {"preset": preset_name, "condition": condition}
    if condition == "screen":
        an.source_load(1, EUCLIDEAN, timeout_ms=60000)
    disturbance = Disturbance(an, condition, 0)
    disturbance.start()
    time.sleep(0.5)
    lane_timing(an, 0)  # the timing starts now
    recorder = record_midi(seconds + 1.0) if jack else None
    time.sleep(seconds)
    lane = lane_timing(an, 0)
    disturbance.stop.set()
    disturbance.join(timeout=60)
    result["disturbances"] = disturbance.count
    timing = lane and lane.get("timing")
    if timing:
        result["lane"] = {
            "rate": timing["intervals"] / seconds,
            "meanMs": timing["meanMs"], "sdMs": timing["sdMs"], "maxMs": timing["maxMs"],
            "stampSdMs": timing["stampSdMs"], "stampMaxMs": timing["stampMaxMs"],
            "maxStep": timing["maxStep"],
        }
    if recorder:
        rate, events = parse_midi(recorder)
        samples = cc14_samples(events, rate)
        if len(samples) > 2:
            span = samples[-1][0] - samples[0][0]
            intervals = [(b[0] - a[0]) * 1000 for a, b in zip(samples, samples[1:])]
            steps = [abs(b[1] - a[1]) for a, b in zip(samples, samples[1:])]
            result["midi"] = {
                "rate": (len(samples) - 1) / span if span > 0 else 0,
                "interval": stats(intervals),
                "step": stats(steps),
            }
    if condition in ("screen", "load"):
        try:
            an.source_foreground(-1)
            an.source_unload(1)
        except z.AntonError:
            pass
    return result


def prepare(an, name, path, jack):
    an.source_load(0, path, jackname=JACKNAME if jack else None, timeout_ms=60000)
    if name == "sendlfo":
        # Send LFO: CC on (SEND, control 26), 14 bit (BITS, 24: index 1),
        # every tick (CC RATE, 25: index 0); controller 1
        time.sleep(0.5)
        an.set_value(0, 24, 1)
        an.set_value(0, 25, 0)
        an.set_value(0, 23, 1)
        an.set_value(0, 26, 1)
    time.sleep(1.0)


def report_line(r):
    text = "%-8s %-7s" % (r["preset"], r["condition"])
    lane = r.get("lane")
    if lane:
        text += "  lane %6.1f/s interval sd %5.2f max %6.2f ms (stamp sd %5.2f) step %.4f" % (
            lane["rate"], lane["sdMs"], lane["maxMs"], lane["stampSdMs"], lane["maxStep"])
    else:
        text += "  lane -"
    midi = r.get("midi")
    if midi:
        text += " | CC14 %6.1f/s interval sd %5.2f p99 %6.2f max %6.2f ms step mean %5.1f max %4d" % (
            midi["rate"], midi["interval"]["sd"], midi["interval"]["p99"], midi["interval"]["max"],
            midi["step"]["mean"], midi["step"]["max"])
    return text


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--jack", action="store_true")
    parser.add_argument("--seconds", type=float, default=5.0)
    parser.add_argument("--presets", default="lua,engine,sendlfo")
    parser.add_argument("--conditions", default="idle,load,screen")
    parser.add_argument("--json", default=None)
    args = parser.parse_args()
    if args.jack and not build_jacktest():
        print("build/jacktest could not be built")
        return 1
    an = z.anton(args.lib)
    work = Path(tempfile.mkdtemp(prefix="anton-modbench-"))
    an.create(str(work), lane_rate=2000,
              transport=z.ANTON_TRANSPORT_JACK if args.jack else z.ANTON_TRANSPORT_MIDI)
    results = []
    for name in args.presets.split(","):
        path = PRESETS[name]
        if not path.exists():
            print("SKIP %s (%s missing)" % (name, path))
            continue
        try:
            prepare(an, name, path, args.jack)
        except z.AntonError as error:
            print("SKIP %s (%s)" % (name, error))
            continue
        for condition in args.conditions.split(","):
            if condition != "idle" and not EUCLIDEAN.exists():
                print("SKIP %s %s (no Euclidean in data/)" % (name, condition))
                continue
            r = measure(an, name, condition, args.seconds, args.jack)
            results.append(r)
            print(report_line(r), flush=True)
        an.source_unload(0)
    stats_json = an.stats()
    an.destroy()
    if args.json:
        Path(args.json).write_text(json.dumps({"results": results, "stats": stats_json}, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
