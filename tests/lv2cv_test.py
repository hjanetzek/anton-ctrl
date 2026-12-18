#!/usr/bin/env python3
"""lv2cv_test.py - anton.lv2's modulation outputs (docs/lv2-plugin-plan.md
§12, P3): the CV outputs lane_1 .. lane_4 rendered per frame in run() from the
plugin's own lane reader, the output control ports, the LANES section.

Without JACK: build/lv2_harness --cv on a bundle of the build's files plus
the preset Test/cvtest.epr (tests/fixtures/lv2/cvtest.lua): a sine at 2 Hz on
output 1 (bipolar) and on output 3 (unipolar: (sin + 1) / 2), a 0.1 Hz saw on
output 4 (its value the time since the LFOs' start: the test's clock at
every frame), output 2 unused. The harness records every block's outputs at
real time; here:

- each frame of outputs 1 and 3 its formula at the frame's time (output 4's
  clock) within a small tolerance, at blocks of 256, 64, 1000 and varying
  32-1024 frames; the clock advancing one frame's time a frame (the frames
  on the host-I/O cycle's clock), its steps at block boundaries;
- :set{ rate = 5 } (MIDI CC 20 into the preset): a clean switch, every frame
  before it on the 2 Hz formula, every frame after it (but for at most a
  millisecond's blend where the marker came ahead of the render position)
  on a 5 Hz one, nothing stale after it; at 256 frames and at varying blocks;
- :stop() (CC 21): the lane holds, its last value, the frames after constant;
- output 2 (no target) 0 on every frame;
- each control output the CV's value at its block's last frame;
- the harness's own checks: LANES (lanes 1, 3, 4 active with their target's
  names, 2 not; the ports' ranges) and the saved state (no port in it).

With --jack (a JACK server: JACK_DEFAULT_SERVER; in the VM anton-dev): jalv
with the shipped preset Basic LFO (its output 1, a sine), the CV ports
recorded from JACK by tests/tools/jackcv.c: each port's metadata signal-type
("CV" where jalv sets it), lane_1 a sine (its frequency and phase fitted, the
residual small, every cycle's frames consecutive), lanes 2-4 (no target) 0.

    tests/lv2cv_test.py [--build build] [--tolerance 0.002] [--jack]

Measured and printed: the worst error per scenario, the clock's steps, the
switch's delay after the command's frame.
"""
import argparse
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
RATE = 48000
FRAME_US = 1e6 / RATE
failures = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def make_bundle(build, into):
    """the build's bundle with the test preset beside the shipped ones"""
    src = build / "anton.lv2"
    bundle = into / "anton.lv2"
    bundle.mkdir()
    for entry in src.iterdir():
        if entry.name != "presets":
            (bundle / entry.name).symlink_to(entry.resolve())
    presets = bundle / "presets"
    presets.mkdir()
    if (src / "presets").is_dir():
        for bank in (src / "presets").iterdir():
            (presets / bank.name).symlink_to(bank.resolve())
    test = presets / "Test"
    test.mkdir()
    for name in ("cvtest.epr", "cvtest.lua"):
        (test / name).symlink_to(HERE / "fixtures" / "lv2" / name)
    return bundle


def read_dump(path):
    blocks = []
    data = path.read_bytes()
    at = 0
    while at + 12 + 8 + 16 <= len(data):
        tag, n, cc = struct.unpack_from("<iii", data, at)
        at += 12
        (call_us,) = struct.unpack_from("<d", data, at)
        at += 8
        ctl = struct.unpack_from("<4f", data, at)
        at += 16
        cv = []
        for _ in range(4):
            cv.append(struct.unpack_from("<%df" % n, data, at))
            at += 4 * n
        blocks.append({"tag": tag, "n": n, "cc": cc, "call": call_us, "ctl": ctl, "cv": cv})
    return blocks


def frames_of(blocks):
    """every frame: (scenario, block index, frame in block, time since the
    LFOs' start in seconds from the clock lane, unwrapped, out1, out2, out3,
    out4)"""
    out = []
    wraps = 0
    last = peak = None
    for k, b in enumerate(blocks):
        for i in range(b["n"]):
            c = b["cv"][3][i]
            # the saw's wrap (every 10 s) is interpolated over the
            # millisecond across it: those frames (falling) are left out
            falling = last is not None and c < last
            if peak is not None and c < peak - 0.5:
                wraps += 1
                peak = c
            peak = c if peak is None else max(peak, c)
            last = c
            if not falling:
                out.append((b["tag"], k, i, (c + wraps) * 10.0, b["cv"][0][i], b["cv"][1][i],
                            b["cv"][2][i], c))
    return out


def sine(f, t, phase=0.0):
    return math.sin(2 * math.pi * (f * t + phase))


def fit_phase(points, f):
    """the phase (cycles) of sin(2 pi (f t + phase)) best fitting points
    (least squares: v = a sin + b cos)"""
    ss = sc = cc = vs = vc = 0.0
    for t, v in points:
        s, c = math.sin(2 * math.pi * f * t), math.cos(2 * math.pi * f * t)
        ss, sc, cc, vs, vc = ss + s * s, sc + s * c, cc + c * c, vs + v * s, vc + v * c
    det = ss * cc - sc * sc
    a = (vs * cc - vc * sc) / det
    b = (vc * ss - vs * sc) / det
    return math.atan2(b, a) / (2 * math.pi)


def test_formula(frames, tol):
    print("-- the outputs against the LFOs' formulas at every frame's time")
    names = {1: "256", 2: "64", 3: "1000", 4: "varying 32-1024"}
    for tag, label in names.items():
        sel = [f for f in frames if f[0] == tag]
        worst1 = max(abs(f[4] - sine(2, f[3])) for f in sel)
        worst3 = max(abs(f[6] - (sine(2, f[3]) + 1) / 2) for f in sel)
        zero = all(f[5] == 0.0 for f in sel)
        check(len(sel) > RATE // 2 and worst1 <= tol,
              "blocks %s: output 1 (sine 2 Hz, bipolar) on its formula at each of %d frames "
              "(worst %.5f, at most %g)" % (label, len(sel), worst1, tol))
        check(worst3 <= tol / 2,
              "blocks %s: output 3 (the same on a unipolar output: (sin + 1) / 2), worst %.5f"
              % (label, worst3))
        check(zero, "blocks %s: output 2 (no target) 0 on every frame" % label)


def test_clock(frames, blocks):
    print("-- the frames' times (the clock lane): one frame's time a frame")
    inner, edge = 0.0, 0.0
    for a, b in zip(frames, frames[1:]):
        if a[0] == 0 or b[0] != a[0]:
            continue
        step = (b[3] - a[3]) * 1e6 - FRAME_US
        if b[1] == a[1] and b[2] == a[2] + 1:
            inner = max(inner, abs(step))
        elif b[1] == a[1] + 1 and b[2] == 0 and a[2] == blocks[a[1]]["n"] - 1:
            edge = max(edge, abs(step))
    check(inner < 1.5, "within blocks each frame %.3f us after the last (worst deviation %.2f us)"
          % (FRAME_US, inner))
    check(edge < 200, "at block boundaries (the cycle clock's corrections): worst %.1f us" % edge)
    # the frame 0 times against the harness's calls: constant but for the
    # delay-locked loop's smoothing of the calls' jitter
    offsets = []
    starts = {}
    for f in frames:
        if f[2] == 0:
            starts[f[1]] = f[3]
    for k, t in starts.items():
        if blocks[k]["tag"] != 0:
            offsets.append(t * 1e6 - blocks[k]["call"])
    mean = sum(offsets) / len(offsets)
    sd = math.sqrt(sum((o - mean) ** 2 for o in offsets) / len(offsets))
    worst = max(abs(o - mean) for o in offsets)
    print("   frame 0 against the run() call: sd %.1f us, worst %.1f us from the mean" % (sd, worst))
    check(worst < 2000, "frame 0's time follows the calls (worst %.1f us off their mean)" % worst)


def test_controls(blocks):
    print("-- the output control ports")
    bad = 0
    for b in blocks:
        for o in range(4):
            if b["ctl"][o] != b["cv"][o][b["n"] - 1]:
                bad += 1
    check(bad == 0, "each control output is its CV's value at the block's last frame (%d blocks, "
          "%d differ)" % (len(blocks), bad))


def test_set(frames, blocks, tag, label, tol):
    print("-- :set{ rate = 5 } (%s)" % label)
    sel = [f for f in frames if f[0] == tag]
    first = {}
    for idx, f in enumerate(sel):
        first.setdefault(f[1], idx)
    cmd = [first[k] for k in sorted(first) if blocks[k]["cc"] == 20]
    if not check(len(cmd) == 1, "the command's block"):
        return
    cmd = cmd[0]
    old_ok = all(abs(f[4] - sine(2, f[3])) <= tol for f in sel[:cmd])
    check(old_ok, "before the command every frame on the 2 Hz formula")
    k = cmd
    while k < len(sel) and abs(sel[k][4] - sine(2, sel[k][3])) <= tol:
        k += 1
    if not check(k < len(sel), "the curve changes after the command"):
        return
    delay_ms = (k - cmd) / RATE * 1000
    # the new curve: 5 Hz, its phase fitted on what comes 2 ms after the
    # switch (a marker ahead of the render position blends the last ms)
    after = sel[k + 96:]
    phase = fit_phase([(f[3], f[4]) for f in after], 5)
    worst_new = max(abs(f[4] - sine(5, f[3], phase)) for f in after)
    blend = 0
    j = k
    while j < len(sel) and abs(sel[j][4] - sine(5, sel[j][3], phase)) > tol:
        j += 1
        blend += 1
    stale = sum(1 for f in sel[j:] if abs(f[4] - sine(5, f[3], phase)) > tol)
    at_block = sel[k][2] == 0
    print("   switch %.2f ms after the command's frame 0, %s, %d frames blended" %
          (delay_ms, "at a block's frame 0 (the marker in the rendered past: from the render "
           "position)" if at_block else "inside a block (the marker ahead: at its time)", blend))
    check(blend <= RATE // 1000 + 1, "a clean switch: at most a millisecond between the curves "
          "(%d frames)" % blend)
    check(stale == 0 and worst_new <= tol,
          "after it every frame on the 5 Hz formula (worst %.5f), none stale (%d)" % (worst_new, stale))
    check(delay_ms < 30, "the switch within 30 ms of the command's frame (%.2f ms: MIDI in a cycle "
          "later, the engine's next tick, the next block)" % delay_ms)
    # output 3: the same switch
    worst3 = max(abs(f[6] - (sine(5, f[3], phase) + 1) / 2) for f in after)
    check(worst3 <= tol / 2, "output 3 switched with it (worst %.5f)" % worst3)


def test_stop(frames, blocks, tol):
    print("-- :stop(): the lane holds")
    sel = [f for f in frames if f[0] == 7]
    first = {}
    for idx, f in enumerate(sel):
        first.setdefault(f[1], idx)
    cmd = [first[k] for k in sorted(first) if blocks[k]["cc"] == 21]
    if not check(len(cmd) == 1, "the command's block"):
        return
    cmd = cmd[0]
    check(all(abs(f[4] - sine(2, f[3])) <= tol for f in sel[:cmd]),
          "before the command every frame on the 2 Hz formula")
    k = cmd
    while k < len(sel) and abs(sel[k][4] - sine(2, sel[k][3])) <= tol:
        k += 1
    if not check(k < len(sel), "the curve stops following the formula"):
        return
    # it holds from k (or within a ms of it)
    hold = sel[-1][4]
    j = len(sel) - 1
    while j > 0 and sel[j - 1][4] == hold:
        j -= 1
    jump = abs(sel[j][4] - sel[j - 1][4]) if j > 0 else 0
    check(j - k <= RATE // 1000 + 1, "held from the switch (%.2f ms after the command; %d frames "
          "after the switch)" % ((k - cmd) / RATE * 1000, j - k))
    check(len(sel) - j > RATE // 2, "the value held for the rest (%d frames at %.5f)" %
          (len(sel) - j, hold))
    check(jump <= 0.1, "no jump into the hold (%.5f: at most a millisecond of the curve)" % jump)
    hold3 = sel[-1][6]
    check(all(f[6] == hold3 for f in sel[j + RATE // 1000 + 1:]), "output 3 holds too (%.5f)" % hold3)


def test_back(frames, tol):
    print("-- made again: on the formula from its start")
    for tag in (6, 8):
        sel = [f for f in frames if f[0] == tag]
        # its first samples come a few ms after the command
        tail = sel[len(sel) // 3:]
        worst = max(abs(f[4] - sine(2, f[3])) for f in tail)
        check(worst <= tol, "scenario %d: on the 2 Hz formula again (worst %.5f)" % (tag, worst))


# --- JACK: jalv ---

def jackcv_build(build):
    exe = build / "jackcv"
    source = HERE / "tools" / "jackcv.c"
    if exe.exists() and exe.stat().st_mtime >= source.stat().st_mtime:
        return exe
    flags = subprocess.run(["pkg-config", "--cflags", "--libs", "jack"], capture_output=True,
                           text=True).stdout.split() or ["-ljack"]
    subprocess.run(["cc", "-O2", "-o", str(exe), str(source)] + flags, check=True)
    return exe


def fit_sine(t, v):
    """the frequency, amplitude, phase and worst residual of the sine best
    fitting v at times t (s): the frequency from the zero crossings, refined
    by a search on the least squares residual"""
    crossings = [t[i] for i in range(1, len(v)) if v[i - 1] < 0 <= v[i]]
    if len(crossings) < 2:
        return 0, 0, 0, 1
    f0 = (len(crossings) - 1) / (crossings[-1] - crossings[0])

    amp = max(abs(x) for x in v)
    some = list(zip(t, v))[::8]

    def residual(f, points=some):
        phase = fit_phase(points, f)
        return max(abs(x - amp * sine(f, y, phase)) for y, x in points), phase, amp

    best = (residual(f0), f0)
    step = f0 * 0.002
    for _ in range(20):
        for f in (best[1] - step, best[1] + step):
            r = (residual(f), f)
            if r[0][0] < best[0][0]:
                best = r
        step /= 2
    f = best[1]
    worst, phase, amp = residual(f, list(zip(t, v)))
    return f, amp, phase, worst


def test_jalv(build, tol):
    jalv = shutil.which("jalv")
    if not jalv:
        print("SKIP jalv: not installed")
        return
    exe = jackcv_build(build)
    path = build / "lv2path"
    path.mkdir(exist_ok=True)
    if not (path / "anton.lv2").exists():
        (path / "anton.lv2").symlink_to(build / "anton.lv2")
    env = dict(os.environ)
    env["LV2_PATH"] = "%s:%s" % (path, env.get("LV2_PATH", "/usr/lib/lv2"))
    client = "antoncvtest"
    print("-- jalv: Basic LFO (output 1), its CV ports recorded from JACK")
    process = subprocess.Popen([jalv, "-x", "-n", client, "urn:anton:lv2"], stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               env=env)
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "cv.raw"
        try:
            time.sleep(1.0)
            process.stdin.write("preset urn:anton:preset:automation:basic_lfo\n")
            process.stdin.flush()
            # (the host-I/O clock's delay-locked loop learns the server's
            # rate over its first seconds: at 1024 frames, 47 cycles a
            # second, about 4 s; the curve's phase in frames moves meanwhile)
            time.sleep(5.0)
            ports = ["lane_1", "lane_2", "lane_3", "lane_4"]
            rec = subprocess.run([str(exe), client, str(out), "3"] + ports, capture_output=True,
                                 text=True, timeout=60)
        finally:
            # SIGTERM with its input still open, and waited for before the
            # input closes (jalv 1.10 hangs at an end of input followed by
            # a SIGTERM)
            process.terminate()
            try:
                process.wait(timeout=30)
            except subprocess.TimeoutExpired:
                process.kill()
                check(False, "jalv ended on SIGTERM within 30 s")
            log, _ = process.communicate()
        if not check(rec.returncode == 0, "jackcv recorded %s (exit %d %s)"
                     % (client, rec.returncode, rec.stderr.strip())):
            print(log[-2000:])
            return
        lines = rec.stdout.splitlines()
        rate, period = [int(x) for x in lines[0].split()[1::2]]
        types = dict(l.split()[1:3] for l in lines if l.startswith("type "))
        print("   rate %d, period %d; signal-type %s" % (rate, period, types))
        check(all(types.get(p) in ("CV", "-") for p in ports),
              "the CV ports are JACK ports (%s); signal-type %s" %
              (", ".join(ports), "CV on each" if all(types.get(p) == "CV" for p in ports)
               else "not set by this jalv"))
        data = out.read_bytes()
    check("the preset loaded, Automation/Basic_LFO" in log,
          "jalv's preset command applied Basic LFO")
    at = 0
    frames, lanes = [], [[], [], [], []]
    gaps = 0
    last = None
    while at + 8 <= len(data):
        n, ft = struct.unpack_from("<II", data, at)
        at += 8
        if last is not None and (ft - last) & 0xFFFFFFFF != period:
            gaps += 1
        last = ft
        for p in range(4):
            lanes[p] += struct.unpack_from("<%df" % n, data, at)
            at += 4 * n
        frames += [ft + i for i in range(n)]
    # the cycles before jackcv's connections took effect (its first: zeros)
    start = 0
    while start < len(frames) and lanes[0][start] == 0.0:
        start += 1
    start -= start % period
    print("   %d frames before the connections took effect" % start)
    frames = frames[start:]
    lanes = [lane[start:] for lane in lanes]
    t = [(f - frames[0]) / rate for f in frames]
    check(len(t) > rate * 2 and gaps == 0, "%d frames, every cycle after the last (%d gaps)"
          % (len(t), gaps))
    f, amp, phase, worst = fit_sine(t, lanes[0])
    # the engine runs on CLOCK_MONOTONIC, the frames on the server's clock: a
    # dummy driver's period wanders against it (in a VM by up to about a
    # millisecond at 1024 frames), and the curve with it. So the sine is
    # fitted again over each 0.25 s (its phase), the frequency the whole's
    local = 0.0
    window = rate // 4
    for w in range(0, len(t) - window + 1, window):
        pts = list(zip(t[w:w + window], lanes[0][w:w + window]))
        ph = fit_phase(pts, f)
        local = max(local, max(abs(x - amp * sine(f, y, ph)) for y, x in pts))
    print("   lane_1: a sine of %.4f Hz, amplitude %.4f; worst residual %.5f over the whole "
          "(the server's clock against the engine's), %.5f within 0.25 s" % (f, amp, worst, local))
    check(f > 0 and amp > 0.2 and local <= max(tol, 0.003) and worst <= 0.02,
          "lane_1 follows the LFO (Basic LFO's sine) at every frame (worst %.5f within 0.25 s, "
          "%.5f over the whole)" % (local, worst))
    check(all(x == 0.0 for p in (1, 2, 3) for x in lanes[p]),
          "lanes 2-4 (no target in Basic LFO) 0 on every frame")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--build", default=str(REPO / "build"))
    parser.add_argument("--tolerance", type=float, default=0.002)
    parser.add_argument("--jack", action="store_true")
    args = parser.parse_args()
    build = Path(args.build).resolve()
    if args.jack:
        test_jalv(build, args.tolerance)
        print("%d FAILED" % len(failures) if failures else "all passed")
        return 1 if failures else 0
    harness = build / "lv2_harness"
    if not harness.exists() or not (build / "anton.lv2" / "anton.so").exists():
        print("SKIP no build/lv2_harness or anton.lv2")
        return 77
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        bundle = make_bundle(build, tmp)
        shm = tmp / "shm"
        shm.mkdir()
        env = dict(os.environ, ANTON_SHM_DIR=str(shm), XDG_RUNTIME_DIR=str(tmp))
        dump = tmp / "cv.dump"
        print("-- build/lv2_harness --cv (real time, no JACK)")
        out = subprocess.run([str(harness), str(bundle), "--cv", str(dump)], capture_output=True,
                             text=True, timeout=600, env=env)
        for line in out.stdout.splitlines():
            if line.startswith(("ok", "FAIL")):
                print("   " + line)
        check(out.returncode == 0, "lv2_harness --cv passed (exit %d)" % out.returncode)
        if out.returncode not in (0, 1):
            print(out.stderr[-3000:])
            return 1
        blocks = read_dump(dump)
    frames = frames_of(blocks)
    check(len(blocks) > 100, "%d blocks, %d frames recorded" % (len(blocks), len(frames)))
    test_formula(frames, args.tolerance)
    test_clock(frames, blocks)
    test_controls(blocks)
    test_set(frames, blocks, 5, "256 frames", args.tolerance)
    test_set(frames, blocks, 9, "varying blocks", args.tolerance)
    test_stop(frames, blocks, args.tolerance)
    test_back(frames, args.tolerance)
    print("%d FAILED" % len(failures) if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
