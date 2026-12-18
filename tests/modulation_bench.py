#!/usr/bin/env python3
"""modulation_bench.py - how fast and how evenly a modulation reaches its
lane and its MIDI CC, through libanton (docs/modulation.md "Measured").

For each LFO preset, each condition, a window of --seconds:

- the lane (the data pipe "lfo" in Lua, the engine's pipe target): the
  library's tap timing (anton_lanes "timing", before the lane_rate
  throttle; lane_rate 2000 here): samples a second, the interval between
  arrivals (mean, sd, max), between the samples' own stamps, the largest
  step;
- the timestamped samples (anton_read_lane_samples, API 13), read every
  100 ms as zynthian's tick would: samples a second, the completeness (on
  the engine's 1 ms grid: the samples there of those its stamps span; the
  ring's own losses, its overflow), the stamps' spacing (sd, max) and
  their accuracy: off the 1 ms grid (the engine), and the largest
  difference of a value from the LFO's 1 Hz sine at its stamp (the phase
  fitted) as a time error (us; a script's sine is of schedule.now(), whole
  milliseconds, its stamp the time of pipe.send);
- the delivery latency (API next, lane lookahead): a reader of its own,
  of horizon --lookahead (us; 0: none, the default), polled every 0.5 ms
  from a thread: each sample's availability (when a read handed it out,
  within the poll's half millisecond) minus its stamp, p50, p99 and max
  (positive: after its time; negative: ahead of it, by up to the horizon),
  and for the samples made ahead (ANTON_LANE_AHEAD) the margin (stamp minus
  availability: p1, p50, min); the runtime's lane_lookahead_us the same
  (the engine computes ahead to the largest horizon);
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
                              [--json FILE] [--lookahead US]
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


class DeliveryReader(threading.Thread):
    """a reader of its own of slot's lane, of a horizon, polled every 0.5 ms:
    each sample's availability against its stamp"""

    def __init__(self, an, slot, horizon_us):
        super().__init__(daemon=True)
        self.an, self.slot = an, slot
        self.reader = an.lane_reader([z.LaneRule(slot=slot)], horizon_us=horizon_us)
        self.stop = threading.Event()
        self.late, self.margins, self.ahead, self.live = [], [], 0, 0

    def run(self):
        self.reader.read()
        while not self.stop.wait(0.0005):
            samples, _ = self.reader.read()
            t = time.monotonic_ns() // 1000
            for x in samples:
                if x.name not in ("lfo", "output") or x.flags & z.ANTON_LANE_MARKER:
                    continue
                self.late.append(t - x.time_us)
                if x.flags & z.ANTON_LANE_AHEAD:
                    self.ahead += 1
                    self.margins.append(x.time_us - t)
                else:
                    self.live += 1
        self.reader.close()


def percentiles(values, *ps):
    values = sorted(values)
    return [values[min(len(values) - 1, int(p / 100 * len(values)))] / 1000 for p in ps]


class SampleReader(threading.Thread):
    """the timestamped samples of slot's lane, read every 100 ms"""

    def __init__(self, an, slot):
        super().__init__(daemon=True)
        self.an, self.slot = an, slot
        self.stop = threading.Event()
        self.samples, self.overflows, self.reads = [], 0, 0

    def run(self):
        self.an.read_lane_samples()
        while not self.stop.wait(0.1):
            samples, overflowed = self.an.read_lane_samples()
            self.reads += 1
            self.overflows += 1 if overflowed else 0
            self.samples += [x for x in samples
                             if x.slot == self.slot and x.name in ("lfo", "output")
                             and not x.flags & z.ANTON_LANE_MARKER]


def sine_error_us(samples, rate):
    """the largest difference of a unipolar sine of rate (Hz) fitted through
    the samples (least squares) from a sample, as a time error in us (at
    the sine's steepest)"""
    t0 = samples[0].time_us
    ss = sc = cc = ys = yc = 0.0
    for x in samples:
        w = 2 * math.pi * rate * (x.time_us - t0) / 1e6
        sn, cs, y = math.sin(w), math.cos(w), 2 * x.value - 1
        ss, sc, cc, ys, yc = ss + sn * sn, sc + sn * cs, cc + cs * cs, ys + y * sn, yc + y * cs
    det = ss * cc - sc * sc
    if det == 0:
        return None
    a, b = (ys * cc - yc * sc) / det, (yc * ss - ys * sc) / det
    phase = math.atan2(b, a)
    worst = max(abs(x.value - (math.sin(2 * math.pi * rate * (x.time_us - t0) / 1e6 + phase) + 1) / 2)
                for x in samples)
    return worst / (math.pi * rate) * 1e6


def ring_figures(reader, seconds, preset_name):
    samples = reader.samples
    if len(samples) < 3:
        return None
    intervals = [(b.time_us - a.time_us) / 1000 for a, b in zip(samples, samples[1:])]
    seqs = [x.seq for x in samples]
    figures = {
        "rate": len(samples) / seconds,
        "interval": stats(intervals),
        "overflows": reader.overflows,
        "inOrder": all(b > a for a, b in zip(seqs, seqs[1:]))
        and all(i > 0 for i in intervals),
    }
    if preset_name == "engine":
        span = (samples[-1].time_us - samples[0].time_us) // 1000 + 1
        figures["complete"] = len(samples) / span
        figures["offGridUs"] = max(abs((x.time_us - samples[0].time_us) % 1000) for x in samples)
    if preset_name in ("engine", "lua"):
        figures["sineErrorUs"] = sine_error_us(samples, 1.0)
    return figures


def lane_timing(an, slot):
    for lane in an.lanes(slot):
        if lane["name"] == "lfo" or lane["name"] == "output":
            return lane
    return None


def measure(an, preset_name, condition, seconds, jack, lookahead=0):
    result = {"preset": preset_name, "condition": condition}
    if condition == "screen":
        an.source_load(1, EUCLIDEAN, timeout_ms=60000)
    disturbance = Disturbance(an, condition, 0)
    disturbance.start()
    time.sleep(0.5)
    lane_timing(an, 0)  # the timing starts now
    recorder = record_midi(seconds + 1.0) if jack else None
    reader = SampleReader(an, 0)
    reader.start()
    delivery = DeliveryReader(an, 0, lookahead)
    delivery.start()
    time.sleep(seconds)
    lane = lane_timing(an, 0)
    reader.stop.set()
    reader.join(timeout=10)
    delivery.stop.set()
    delivery.join(timeout=10)
    result["ring"] = ring_figures(reader, seconds, preset_name)
    if delivery.late:
        p50, p99, worst = percentiles(delivery.late, 50, 99, 100)
        result["delivery"] = {"horizonUs": lookahead, "p50Ms": p50, "p99Ms": p99, "maxMs": worst,
                              "ahead": delivery.ahead, "live": delivery.live}
        if delivery.margins:
            m0, m1, m50 = percentiles(delivery.margins, 0, 1, 50)
            result["delivery"].update({"marginMinMs": m0, "marginP1Ms": m1, "marginP50Ms": m50})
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
    ring = r.get("ring")
    if ring:
        text += "\n                  ring %6.1f/s interval sd %5.2f max %6.2f ms%s%s%s%s" % (
            ring["rate"], ring["interval"]["sd"], ring["interval"]["max"],
            " complete %.2f%%" % (100 * ring["complete"]) if "complete" in ring else "",
            " off-grid %d us" % ring["offGridUs"] if "offGridUs" in ring else "",
            " sine-at-stamp %.1f us" % ring["sineErrorUs"] if ring.get("sineErrorUs") is not None
            else "",
            " overflows %d%s" % (ring["overflows"], "" if ring["inOrder"] else " OUT OF ORDER"))
    d = r.get("delivery")
    if d:
        text += "\n                  delivery (horizon %.1f ms) p50 %+6.2f p99 %+6.2f max %+6.2f ms" % (
            d["horizonUs"] / 1000, d["p50Ms"], d["p99Ms"], d["maxMs"])
        if "marginP50Ms" in d:
            text += "; ahead %d (live %d) margin p50 %.2f p1 %.2f min %.2f ms" % (
                d["ahead"], d["live"], d["marginP50Ms"], d["marginP1Ms"], d["marginMinMs"])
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
    parser.add_argument("--lookahead", type=int, default=0,
                        help="the lane lookahead (us): the delivery reader's horizon and "
                             "lane_lookahead_us")
    args = parser.parse_args()
    if args.jack and not build_jacktest():
        print("build/jacktest could not be built")
        return 1
    an = z.anton(args.lib)
    work = Path(tempfile.mkdtemp(prefix="anton-modbench-"))
    an.create(str(work), lane_rate=2000,
              transport=z.ANTON_TRANSPORT_JACK if args.jack else z.ANTON_TRANSPORT_MIDI,
              lane_lookahead_us=args.lookahead)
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
            r = measure(an, name, condition, args.seconds, args.jack, args.lookahead)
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
