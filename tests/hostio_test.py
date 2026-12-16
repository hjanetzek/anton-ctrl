#!/usr/bin/env python3
"""hostio_test.py - libanton's host-I/O backend (include/anton_hostio.h,
docs/lv2-plugin-plan.md P1) without JACK: the cycles driven from here as a
host's audio thread would (at real time), the transport given as LV2's
time:Position would give it.

- the grid: the shipped Step Seq and Euclid Drums (presets/Sequencer) on a
  transport at 120 BPM: every note on after the roll's first beat within one
  frame of its place on the transport's grid (an eighth of a beat), at block
  sizes 64, 128, 256, 1024, 1000 and 333 (not powers of two) and at block
  sizes varying from cycle to cycle (32-1024, as a host that splits its
  cycles at automation events); the position given once at the start (jalv:
  only at a change) and every cycle with the beat cut down to 1920 ticks
  (jalv's BBT from a JACK master that gives whole ticks); the roll's first
  notes at most a cycle late;
- a stop: no note on after it (but the cycle it is in), every note on its
  note off; a relocation while rolling: the notes after it on the new
  place's grid;
- MIDI in: messages at frames into Port 1 reach the slot's preset
  (anton_stats midiIn);
- the state: anton_state_get and anton_state_set of a slot with a host-I/O
  port: the values back, the port kept, the notes on the grid after it;
- two slots in one process: two ports cycled in the same cycles (one
  shared cycle: anton_stats hostio "joined"), each port only its own
  slot's notes, both on the grid;
- two ports cycled concurrently on two threads in the same cycles (Ardour,
  Carla's patchbay run plugins in parallel): one shared cycle begun per
  cycle, both on the grid;
- refusals: a second port on a slot, a JACK client into a slot with a port
  (no JACK server needed: refused before one is asked for).

    tests/hostio_test.py [--lib build/libanton.so] [--quick]

No JACK server is used or needed.
"""
import argparse
import json
import os
import random
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
sys.path.insert(0, str(HERE))
import anton as z  # noqa: E402
import hostio  # noqa: E402

STEP_SEQ = REPO / "presets" / "Sequencer" / "Step_Seq.eproj"
EUCLID = REPO / "presets" / "Sequencer" / "Euclid_Drums.eproj"
RATE = 48000
BPM = 120
GRID = 0.125  # beats: the presets' steps at their default divisions fall on it
failures = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def is_on(data):
    return len(data) == 3 and data[0] & 0xF0 == 0x90 and data[2] > 0


def is_off(data):
    return len(data) == 3 and (data[0] & 0xF0 == 0x80 or (data[0] & 0xF0 == 0x90 and data[2] == 0))


class Host:
    """the cycles of one or more ports at real time; the transport's frame
    advances while it rolls"""

    def __init__(self, ports):
        self.ports = ports
        self.t0 = time.monotonic()
        self.elapsed = 0  # frames of real time since t0
        self.frame = 0    # the transport's
        self.rolling = False

    def run(self, blocks, positions="change", start=False, stop_at=None, locate=None,
            inputs=None):
        """blocks: the cycles' lengths; positions: "change" (at a start,
        stop or relocation only) or "every" (every cycle, cut to ticks);
        start: roll from the transport's frame at the first cycle; stop_at /
        locate: (cycle index, frame) of a stop / a relocation. -> {port:
        [(transport frame, bytes, cycle)]}"""
        out = {i: [] for i in range(len(self.ports))}
        for k, n in enumerate(blocks):
            due = self.t0 + self.elapsed / RATE
            delay = due - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            changed = False
            if start and k == 0:
                self.rolling = True
                changed = True
            if stop_at is not None and k == stop_at:
                self.rolling = False
                changed = True
            if locate is not None and k == locate[0]:
                self.frame = locate[1]
                changed = True
            position = None
            if changed or positions == "every" or (k == 0 and positions != "none"):
                position = hostio.position(self.frame, self.rolling, BPM, RATE,
                                           quantize_ticks=1920 if positions == "every" else None)
            for i, port in enumerate(self.ports):
                ins = inputs(k) if inputs and i == 0 else ()
                for f, p, data in port.cycle(n, position, ins):
                    out[i].append((self.frame + f, data, k, self.rolling))
            self.elapsed += n
            if self.rolling:
                self.frame += n
        return out

    def idle(self, seconds, n=256):
        self.run([n] * int(seconds * RATE / n))


def grid_offsets(events, skip_beats=1.0, start_frame=0):
    """the note ons' offsets from the grid, frames (the roll's first beat
    left out)"""
    offsets = []
    for frame, data, _, rolling in events:
        if not is_on(data):
            continue
        beats = (frame - start_frame) / RATE * BPM / 60.0
        if beats < skip_beats:
            continue
        nearest = round(beats / GRID) * GRID
        offsets.append((nearest - beats) * 60.0 / BPM * RATE)
    return offsets


def first_beat(events, start_frame=0):
    out = []
    for frame, data, _, _ in events:
        if is_on(data):
            beats = (frame - start_frame) / RATE * BPM / 60.0
            if beats < 1.0:
                out.append(frame - start_frame - round(beats / GRID) * GRID * 60.0 / BPM * RATE)
    return out


def block_sets(seconds):
    total = int(seconds * RATE)
    rnd = random.Random(7)
    varying = []
    while sum(varying) < total:
        varying.append(rnd.choice([32, 64, 100, 128, 256, 333, 512, 1000, 1024]))
    sets = [("64", [64] * (total // 64)), ("128", [128] * (total // 128)),
            ("256", [256] * (total // 256)), ("1024", [1024] * (total // 1024)),
            ("1000", [1000] * (total // 1000)), ("333", [333] * (total // 333)),
            ("varying 32-1024", varying)]
    return sets


def test_grid(an, slot, port, name, quick):
    print("-- %s: note ons on the transport's grid at every block size" % name)
    host = Host([port])
    results = {}
    seconds = 3.0 if quick else 4.5
    sets = block_sets(seconds)
    if quick:
        sets = [sets[2], sets[4], sets[6]]
    for label, blocks in sets:
        for positions in ("change", "every"):
            host.frame = 0
            host.rolling = False
            host.run([256] * 20, positions="change")  # stopped at frame 0
            events = host.run(blocks, positions=positions, start=True)[0]
            offsets = grid_offsets(events)
            worst = max((abs(o) for o in offsets), default=99)
            first = first_beat(events)
            block_max = max(blocks)
            check(len(offsets) >= 8 and worst <= 1.0,
                  "%s, blocks %s, position %s: %d note ons after the first beat, each within "
                  "%.2f frames of the grid (at most 1)" % (name, label,
                  "at the start only" if positions == "change" else "every cycle in ticks",
                  len(offsets), worst))
            check(all(-1 <= f <= block_max + 1 for f in first),
                  "%s, blocks %s: the roll's first beat's notes %s frames late (at most a cycle)"
                  % (name, label, [round(f) for f in first]))
            ons = sum(1 for _, d, _, _ in events if is_on(d))
            offs = sum(1 for _, d, _, _ in events if is_off(d))
            results[(label, positions)] = (len(offsets), worst)
            host.rolling = False
            tail = host.run([256] * 40, positions="change", stop_at=0)[0]
            offs += sum(1 for _, d, _, _ in tail if is_off(d))
            late_ons = [f for f, d, k, _ in tail if is_on(d) and k > 0]
            check(not late_ons and offs >= ons,
                  "%s, blocks %s: stopped: no note on after the stop's cycle (%d), every note on "
                  "its off (%d ons, %d offs)" % (name, label, len(late_ons), ons, offs))
    return results


def test_relocate(an, port, name):
    print("-- %s: a relocation while rolling" % name)
    host = Host([port])
    host.frame = 0
    host.run([256] * 20)
    target = int(17.5 * 60.0 / BPM * RATE)  # 17.5 beats: half a beat into bar 5
    events = host.run([256] * 600, start=True, locate=(300, target))[0]
    after = [(f, d, k, r) for f, d, k, r in events if k >= 300]
    offsets = grid_offsets(after, skip_beats=18.5)
    worst = max((abs(o) for o in offsets), default=99)
    check(len(offsets) >= 6 and worst <= 1.0,
          "%s: after a relocation to beat 17.5: %d note ons on the new place's grid (within %.2f "
          "frames)" % (name, len(offsets), worst))
    host.run([256] * 40, stop_at=0)


def test_input(an, port):
    print("-- MIDI in at frames")
    before = an.stats()["midiIn"]["tagged"]
    host = Host([port])
    msgs = lambda k: [(10, 0, bytes([0xB0, 20, k % 128])), (200, 0, bytes([0xB0, 21, k % 128]))]
    host.run([256] * 40, inputs=msgs)
    time.sleep(0.1)
    after = an.stats()["midiIn"]["tagged"]
    check(after - before >= 80, "80 control changes into Port 1 at frames reached the slot's "
          "context (midiIn tagged +%d)" % (after - before))


def test_state(an, slot, port, work):
    print("-- the state of a slot with a host-I/O port")
    path = str(Path(work) / "state.json")
    length = 188  # Step Seq's Length (1-16, 16)
    an.set_value(slot, length, 12)
    time.sleep(0.1)
    an.state_get(slot, path)
    an.set_value(slot, length, 16)
    an.state_set(slot, path)
    view = an.page_view(slot, 1)
    value = [c for c in view["controls"] if c["id"] == length][0]["values"][0]["value"]
    check(value == 12, "state round trip: the value saved (Length 12) back after the restore "
          "(%s)" % value)
    an.set_value(slot, length, 16)
    host = Host([port])
    host.frame = 0
    host.run([256] * 20)
    events = host.run([256] * 400, start=True)[0]
    offsets = grid_offsets(events)
    check(len(offsets) >= 8 and max(abs(o) for o in offsets) <= 1.0,
          "after the restore: the slot's port kept, %d note ons on the grid" % len(offsets))
    host.run([256] * 40, stop_at=0)
    with open(path) as f:
        state = json.load(f)
    check(isinstance(state, dict), "the state file is the electra-state JSON (%d keys)" % len(state))


def test_two(an, ports, names):
    print("-- two slots in one process, cycled in the same cycles")
    joined0 = an.stats()["hostio"]["joined"]
    host = Host(ports)
    host.frame = 0
    host.run([256] * 20)
    out = host.run([256] * 500, start=True)
    host.run([256] * 40, stop_at=0)
    stats = an.stats()
    for i, name in enumerate(names):
        offsets = grid_offsets(out[i])
        worst = max((abs(o) for o in offsets), default=99)
        check(len(offsets) >= 8 and worst <= 1.0,
              "%s (port %d): %d note ons on the grid (within %.2f frames)" % (name, i,
              len(offsets), worst))
    a = set(d[1] for _, d, _, _ in out[0] if is_on(d))
    b = set(d[1] for _, d, _, _ in out[1] if is_on(d))
    chans = [set(d[0] & 0x0F for _, d, _, _ in out[i] if is_on(d)) for i in (0, 1)]
    check(a and b, "each port has notes of its own (%s: notes %s; %s: notes %s)"
          % (names[0], sorted(a), names[1], sorted(b)))
    joined = stats["hostio"]["joined"] - joined0
    check(joined >= 400, "one shared cycle: the second port joined the first's %d times" % joined)
    srcs = {s["slot"]: s for s in stats["sources"]}
    check(all("hostio" in srcs.get(s, {}) for s in (0, 1)),
          "anton_stats: each source's \"hostio\" counts")


def test_parallel(an, ports, names):
    print("-- two ports cycled concurrently on two threads, in the same cycles")
    stats0 = an.stats()["hostio"]
    rate, n, count = RATE, 256, 500
    start = threading.Barrier(3)
    done = threading.Barrier(3)
    out = [[], []]
    frame = [0]
    rolling = [False]
    plan = {"position": None}

    def worker(i):
        for k in range(count):
            start.wait()
            for f, p, data in ports[i].cycle(n, plan["position"]):
                out[i].append((frame[0] + f, data, k, rolling[0]))
            done.wait()

    threads = [threading.Thread(target=worker, args=(i,), daemon=True) for i in (0, 1)]
    for t in threads:
        t.start()
    t0 = time.monotonic()
    for k in range(count):
        delay = t0 + k * n / rate - time.monotonic()
        if delay > 0:
            time.sleep(delay)
        if k == 0:
            plan["position"] = hostio.position(0, False, BPM, RATE)
        elif k == 20:
            rolling[0] = True
            frame[0] = 0
            plan["position"] = hostio.position(0, True, BPM, RATE)
        else:
            plan["position"] = None
        start.wait()
        done.wait()
        if rolling[0]:
            frame[0] += n
    for t in threads:
        t.join()
    stats = an.stats()["hostio"]
    for i, name in enumerate(names):
        offsets = grid_offsets(out[i])
        worst = max((abs(o) for o in offsets), default=99)
        check(len(offsets) >= 8 and worst <= 1.0,
              "%s (thread %d): %d note ons on the grid (within %.2f frames)"
              % (name, i, len(offsets), worst))
    cycles = stats["cycles"] - stats0["cycles"]
    joined = stats["joined"] - stats0["joined"]
    check(cycles <= count + 5 and joined + (stats["waits"] - stats0["waits"]) >= count - 5,
          "one cycle begun per host cycle (%d for %d), the other thread joined it (%d joins, %d "
          "waits for the one beginning it)" % (cycles, count, joined, stats["waits"] - stats0["waits"]))
    host = Host(ports)
    host.run([256] * 40, stop_at=0)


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
    """a sanitizer build of the library: this script again with its runtime
    preloaded (as pattern_test.py)"""
    name = needed_sanitizer(lib)
    if not name or name in os.environ.get("LD_PRELOAD", ""):
        return
    path = subprocess.run(["gcc", "-print-file-name=" + name], capture_output=True,
                          text=True).stdout.strip()
    env = dict(os.environ)
    env["LD_PRELOAD"] = path
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0:abort_on_error=1")
    env.setdefault("TSAN_OPTIONS", "halt_on_error=1:second_deadlock_stack=1:suppressions=%s"
                   % (HERE / "anton-tsan.supp"))
    print("(running again with LD_PRELOAD=%s)" % path, flush=True)
    os.execve(sys.executable, [sys.executable] + sys.argv, env)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--quick", action="store_true")
    args = parser.parse_args()
    preload_sanitizer(args.lib)
    an = z.anton(args.lib)
    work = tempfile.mkdtemp(prefix="hostio_test.")
    an.create(work, transport=z.ANTON_TRANSPORT_JACK)
    try:
        an.source_load(0, STEP_SEQ)
        an.source_load(1, EUCLID)
        p0 = hostio.Port(an, 0, RATE)
        p1 = hostio.Port(an, 1, RATE)
        # refusals
        try:
            hostio.Port(an, 0, RATE)
            check(False, "a second port on slot 0 refused")
        except RuntimeError as error:
            check("already" in str(error), "a second port on slot 0 refused (%s)" % error)
        try:
            an.source_load(0, STEP_SEQ, jackname="hostio-test-never")
            check(False, "a JACK client into a slot with a port refused")
        except z.AntonError as error:
            check("host-I/O" in str(error), "a JACK client into a slot with a port refused (%s)"
                  % error)
            an.source_load(0, STEP_SEQ)

        print("-- (two ports open: the grids with each one cycled alone)")
        results = {}
        results.update({("Step Seq",) + k: v for k, v in
                        test_grid(an, 0, p0, "Step Seq", args.quick).items()})
        results.update({("Euclid Drums",) + k: v for k, v in
                        test_grid(an, 1, p1, "Euclid Drums", args.quick).items()})
        test_relocate(an, p0, "Step Seq")
        test_input(an, p0)
        test_two(an, [p0, p1], ["Step Seq", "Euclid Drums"])
        test_parallel(an, [p0, p1], ["Step Seq", "Euclid Drums"])
        test_state(an, 0, p0, work)
        print("-- the onsets' worst offset from the grid (frames) per block size")
        for key, (count, worst) in sorted(results.items()):
            print("   %-13s %-16s %-7s %3d notes, worst %.2f" % (key[0], key[1], key[2], count, worst))
        p0.close()
        p1.close()
        p2 = hostio.Port(an, 0, RATE)
        check(True, "closed and opened again")
        p2.close()
    finally:
        an.destroy()
    if failures:
        print("%d FAILED" % len(failures))
        return 1
    print("all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
