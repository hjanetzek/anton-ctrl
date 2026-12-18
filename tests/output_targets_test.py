#!/usr/bin/env python3
"""output_targets_test.py - the modulation target {output = N}
(firmware-mk1/LUA-API.md; docs/lv2-plugin-plan.md §12) in and outside
anton.lv2, through libanton without JACK:

- a slot with a host-I/O port when its preset is loaded (anton.lv2's): the
  outputs are the lanes "out1" .. "out3", labelled with the targets' names
  (Twin, Solo, Envelope), declared in the outputs' ranges (-1..1, -1..1,
  0..1), samples coming; no lane under a label;
- a slot without (zynthian's in-process engine, the standalone host): no
  "outN" lane; the modulation with a pipe of its own has that one only
  ("withpipe"); one that goes only to outputs has one ordinary lane named
  after its output (Solo; Envelope, the default name), declared in its own
  range (0..1 for both: a unipolar LFO, an envelope), samples coming;
- the shipped Basic LFO without a port: the lane "LFO" only.

    tests/output_targets_test.py [--lib build/libanton.so]
"""
import argparse
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
sys.path.insert(0, str(HERE))
import anton as z  # noqa: E402
import hostio  # noqa: E402

FIXTURE = HERE / "fixtures" / "modulation" / "outputs.epr"
failures = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def lanes_of(an, slot):
    return {l["name"]: l for l in an.lanes(slot)}


def sampled(an, seconds=0.5):
    names = set()
    end = time.time() + seconds
    while time.time() < end:
        samples, _ = an.read_lanes()
        names |= {(s[0], s[1]) for s in samples}
        time.sleep(0.02)
    return names


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    args = parser.parse_args()
    an = z.anton(args.lib)
    work = tempfile.mkdtemp(prefix="output_targets_test.")
    an.create(work)
    try:
        print("-- in anton.lv2: the slot's host-I/O port opened before the load")
        port = hostio.Port(an, 1)
        an.source_load(1, str(FIXTURE), timeout_ms=30000)
        time.sleep(0.3)
        lanes = lanes_of(an, 1)
        check(sorted(lanes) == ["out1", "out2", "out3", "withpipe"],
              "the lanes: withpipe and the outputs out1-out3 (%s)" % sorted(lanes))
        labels = {n: lanes[n].get("label") for n in ("out1", "out2", "out3") if n in lanes}
        check(labels == {"out1": "Twin", "out2": "Solo", "out3": "Envelope"},
              "their labels the targets' names (%s)" % labels)
        ranges = {n: lanes[n].get("declared") for n in ("out1", "out2", "out3") if n in lanes}
        check(ranges == {"out1": "-1..1", "out2": "-1..1", "out3": "0..1"},
              "declared in the outputs' ranges (%s)" % ranges)

        print("-- outside it: no host-I/O port on the slot")
        an.source_load(0, str(FIXTURE), timeout_ms=30000)
        time.sleep(0.3)
        lanes = lanes_of(an, 0)
        check(sorted(lanes) == ["Envelope", "Solo", "withpipe"],
              "no outN lane; withpipe, and a lane each for the output-only modulations by "
              "their names, Solo and Envelope (%s)" % sorted(lanes))
        ranges = {n: lanes[n].get("declared") for n in lanes}
        check(ranges.get("Solo") == "0..1" and ranges.get("Envelope") == "0..1",
              "those declared in their own ranges (%s)" % ranges)
        seen = sampled(an)
        check((0, "Solo") in seen and (0, "withpipe") in seen
              and not any(s == 0 and n.startswith("out") for s, n in seen),
              "samples on Solo and withpipe, none on an outN lane (%s)"
              % sorted(n for s, n in seen if s == 0))

        print("-- the shipped Basic LFO without a port")
        an.source_load(2, str(REPO / "presets" / "Automation" / "Basic_LFO.eproj"),
                       timeout_ms=60000)
        time.sleep(0.3)
        check(sorted(lanes_of(an, 2)) == ["LFO"], "only the lane LFO (%s)"
              % sorted(lanes_of(an, 2)))
        port.close()
    finally:
        an.destroy()
    print("%d FAILED" % len(failures) if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
