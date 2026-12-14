#!/usr/bin/env python3
"""modulation_test.py - the modulation engine through libanton
(docs/modulation.md; the generators, sync, the parameter's MIDI out and the
API's errors are tests/modulation.sim's):

- two sources (tests/fixtures/modulation/modtest in slots 3 and 7), each
  with its own modulation on its pipe "lfo": both lanes in the table with
  their slots, each at the engine's 1 kHz before the throttle (anton_lanes
  "timing", every interval 1 ms by its stamp), published at the higher
  lane_rate (1000 here), anton_stats "modulation";
- timestamped lanes (anton_read_lane_samples, API 13): both sources'
  LFOs read in bursts every 100 ms: every sample there, in order, each
  stamp 1 ms after the last on the engine's grid, each value the sine at
  its stamp (the phase fitted, the shape and rate the fixture's), the
  latest-value table's samples among them, the two lanes' ids apart; the
  ring overflowing when not read (the oldest lost, the gap in seq); a Lua
  LFO's pipe.send samples (tests/fixtures/modulation/lualfo) with the time
  of the send; an unloaded source's samples gone, also those not yet read,
  its lane's id not used again; with --jack, the JACK frame times of the
  samples those of a client of the test's own (jack_time_to_frames) and
  on CLOCK_MONOTONIC as JACK's clock is;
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
LUALFO = HERE / "fixtures" / "modulation" / "lualfo.epr"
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


def sine_fit(samples, rate):
    """the phase of a unipolar sine of rate (Hz) through the samples (least
    squares: 2v - 1 = a sin + b cos, whatever their spacing) and the largest
    difference of a sample from it"""
    t0 = samples[0].time_us
    ss = sc = cc = ys = yc = 0.0
    for s in samples:
        w = 2 * math.pi * rate * (s.time_us - t0) / 1e6
        sn, cs, y = math.sin(w), math.cos(w), 2 * s.value - 1
        ss, sc, cc, ys, yc = ss + sn * sn, sc + sn * cs, cc + cs * cs, ys + y * sn, yc + y * cs
    det = ss * cc - sc * sc
    a, b = (ys * cc - yc * sc) / det, (yc * ss - ys * sc) / det
    phase = math.atan2(b, a)
    worst = 0.0
    for s in samples:
        w = 2 * math.pi * rate * (s.time_us - t0) / 1e6
        worst = max(worst, abs(s.value - (math.sin(w + phase) + 1) / 2))
    return phase, worst


def read_bursts(an, seconds, interval=0.1):
    """the timestamped samples read every interval for seconds"""
    got, overflowed = [], False
    deadline = time.time() + seconds
    while time.time() < deadline:
        time.sleep(interval)
        samples, over = an.read_lane_samples()
        got += samples
        overflowed = overflowed or over
    return got, overflowed


def test_samples(an, jack):
    print("-- timestamped lanes: both sources' LFOs read in bursts every 100 ms")
    an.read_lane_samples()
    missed0 = modulation_stats(an)["missed"]
    latest = []
    got, overflowed = [], False
    deadline = time.time() + 2.0
    while time.time() < deadline:
        time.sleep(0.1)
        latest += an.read_lanes()[0]
        samples, over = an.read_lane_samples()
        got += samples
        overflowed = overflowed or over
    missed = modulation_stats(an)["missed"] - missed0
    check(not overflowed and got, "%d samples in 2 s, no overflow" % len(got))
    seqs = [s.seq for s in got]
    check(all(b == a + 1 for a, b in zip(seqs, seqs[1:])),
          "the ring's seq consecutive over both lanes (every sample handed out once, in order)")
    ids = {}
    for slot in (3, 7):
        mine = [s for s in got if s.slot == slot and s.name == "lfo"]
        entry = lane(an, slot)
        ids[slot] = entry and entry["id"]
        check(mine and entry is not None and all(s.lane_id == entry["id"] for s in mine),
              "slot %d: its samples carry its lane's id (anton_lanes \"id\" %s)"
              % (slot, entry and entry["id"]))
        if not mine:
            continue
        gaps = [b.time_us - a.time_us for a, b in zip(mine, mine[1:])]
        # a tick the engine missed (a stall; it counts them, anton_stats
        # "modulation" "missed") leaves a whole number of ms: every sample
        # the engine made is there
        absent = sum(g // 1000 - 1 for g in gaps if g > 0)
        check(len(mine) >= 1900 / SLOW and all(g > 0 and g % 1000 == 0 for g in gaps)
              and absent <= missed and missed <= 20 * SLOW * SLOW,
              "slot %d: %d samples in order, each stamp a whole ms after the last, 1 ms but "
              "for the ticks the engine missed (%d absent, %d missed)"
              % (slot, len(mine), absent, missed))
        _, worst_all = sine_fit(mine, 2.0)
        check(worst_all < 1e-5,
              "slot %d: every value the 2 Hz unipolar sine at its stamp (largest difference "
              "%.2g)" % (slot, worst_all))
        now = time.monotonic_ns() // 1000
        check(0 < now - mine[-1].time_us < 300000 * SLOW,
              "slot %d: time_us on CLOCK_MONOTONIC (the last %.1f ms before the read's end)"
              % (slot, (now - mine[-1].time_us) / 1000))
        values = {s.value for s in mine}
        published = [v for sl, n, v, _ in latest if sl == slot and n == "lfo"]
        inside = sum(1 for v in published if v in values)
        check(published and inside >= len(published) - 2,
              "slot %d: the latest-value table's samples among them (%d of %d)"
              % (slot, inside, len(published)))
    check(ids.get(3) and ids.get(7) and ids[3] != ids[7], "the two lanes' ids apart: %s" % ids)
    if jack:
        test_samples_jack(an, got)
    return ids


def jack_probe():
    """a JACK client of the test's own (ctypes): jack_get_time,
    jack_time_to_frames, the sample rate"""
    import ctypes
    import ctypes.util
    lib = ctypes.CDLL(ctypes.util.find_library("jack") or "libjack.so.0")
    lib.jack_client_open.restype = ctypes.c_void_p
    lib.jack_client_open.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_void_p]
    lib.jack_get_time.restype = ctypes.c_uint64
    lib.jack_time_to_frames.restype = ctypes.c_uint32
    lib.jack_time_to_frames.argtypes = [ctypes.c_void_p, ctypes.c_uint64]
    lib.jack_get_sample_rate.restype = ctypes.c_uint32
    lib.jack_get_sample_rate.argtypes = [ctypes.c_void_p]
    lib.jack_activate.argtypes = [ctypes.c_void_p]
    lib.jack_last_frame_time.restype = ctypes.c_uint32
    lib.jack_last_frame_time.argtypes = [ctypes.c_void_p]
    lib.jack_client_close.argtypes = [ctypes.c_void_p]
    client = lib.jack_client_open(b"anton-mt-probe", 1, None)  # JackNoStartServer
    if client:
        lib.jack_activate(client)
    return lib, client


def jack_clock(lib):
    """JACK's clock against CLOCK_MONOTONIC: (its name, jack_get_time() minus
    CLOCK_MONOTONIC in us, read now). jackd2 reads CLOCK_MONOTONIC_RAW,
    pipewire-jack CLOCK_MONOTONIC: apart by what NTP has slewed since the boot
    (a second in a VM minutes after its boot), so time_us goes to
    jack_time_to_frames with this offset, as the library maps it"""
    best = None
    for _ in range(5):
        before = time.monotonic_ns() // 1000
        jack_now = lib.jack_get_time()
        raw = time.clock_gettime_ns(time.CLOCK_MONOTONIC_RAW) // 1000
        after = time.monotonic_ns() // 1000
        if best is None or after - before < best[0]:
            best = (after - before, int(jack_now) - (before + after) // 2, int(jack_now) - raw)
    _, mono_offset, raw_offset = best
    if abs(mono_offset) < 1000:
        return "CLOCK_MONOTONIC", mono_offset
    if abs(raw_offset) < 1000:
        return "CLOCK_MONOTONIC_RAW", mono_offset
    return None, mono_offset


def test_samples_jack(an, got):
    print("-- timestamped lanes: the JACK frame times")
    lib, client = jack_probe()
    if not check(bool(client), "a JACK client of the test's own"):
        return
    try:
        time.sleep(0.2)
        name, offset = jack_clock(lib)
        check(name is not None, "JACK's clock is CLOCK_MONOTONIC or CLOCK_MONOTONIC_RAW: %s "
              "(%d us from CLOCK_MONOTONIC)" % (name, offset))
        rate = lib.jack_get_sample_rate(client)
        # read every 100 ms for 0.3 s, each read's samples mapped by the test's client right
        # after it: jack_time_to_frames is the current cycle's timer, so only the reads with
        # the library's mapping and the test's in the same cycle are compared (another
        # cycle's estimate differs by a few frames where the period jitters, as in a VM)
        recent, worst, slope, compared = [], 0, 0.0, 0
        deadline = time.time() + 0.3
        while time.time() < deadline or (compared < 2 and time.time() < deadline + 2):
            time.sleep(0.1)
            cycle = lib.jack_last_frame_time(client)
            samples, _ = an.read_lane_samples()
            _, offset = jack_clock(lib)
            mine = [lib.jack_time_to_frames(client, s.time_us + offset) for s in samples]
            recent += samples
            framed = [s for s in samples if s.jack_frames is not None]
            if lib.jack_last_frame_time(client) == cycle:
                compared += 1
                for s, m in zip(samples, mine):
                    if s.jack_frames is not None:
                        worst = max(worst, abs((s.jack_frames - m + 2**31) % 2**32 - 2**31))
            # one read's samples are mapped with one offset and one cycle's timer: frames
            # and time_us at the rate, across up to 100 ms, less what JACK's estimate of the
            # period is off (500 ppm of the span allowed: the dummy driver's in a VM)
            if framed:
                first = framed[0]
                span = framed[-1].time_us - first.time_us
                slope = max([slope] + [abs(((s.jack_frames - first.jack_frames) % 2**32)
                                           - (s.time_us - first.time_us) * rate / 1e6)
                                       - span * rate / 1e6 * 5e-4
                                       for s in framed])
        framed = [s for s in recent if s.jack_frames is not None]
        check(recent and len(framed) == len(recent),
              "every sample with its JACK frame time (%d of %d)" % (len(framed), len(recent)))
        if not framed:
            return
        check(worst <= 2 and compared, "the frame times those of jack_time_to_frames(time_us "
              "+ JACK's offset) of the test's client, mapped after the read in its cycle "
              "(within %d frames, %d reads)" % (worst, compared))
        check(slope <= 2, "the frame times of a read consistent with time_us at %d Hz (within "
              "%.1f frames beyond 500 ppm)" % (rate, slope))
    finally:
        lib.jack_client_close(client)


def test_sample_overflow(an):
    print("-- timestamped lanes: the ring overflowing when not read")
    drained, _ = read_bursts(an, 0.1, 0.05)
    last = drained[-1].seq if drained else -1
    before = an.stats()["rings"]["lanes"]["samples"]
    capacity = before["capacity"]
    deadline = time.time() + 30 * SLOW
    while time.time() < deadline:
        time.sleep(0.25)
        if an.stats()["rings"]["lanes"]["samples"]["pushed"] - before["pushed"] > capacity + 1000:
            break
    pushed = an.stats()["rings"]["lanes"]["samples"]["pushed"] - before["pushed"]
    samples, overflowed = an.read_lane_samples()
    after = an.stats()["rings"]["lanes"]["samples"]
    lost = after["lost"] - before["lost"]
    seqs = [s.seq for s in samples]
    # (the samples that came while it was read are read too)
    check(overflowed and len(samples) >= capacity - 50 and lost >= pushed - capacity - 50
          and samples and samples[-1].seq - last == len(samples) + lost,
          "not read for %d samples: overflowed, %d read (the ring holds %d), %d lost (the "
          "oldest), every one since the last read either" % (pushed, len(samples), capacity, lost))
    check(samples and seqs[0] == last + 1 + lost
          and all(b == a + 1 for a, b in zip(seqs, seqs[1:])),
          "the newest kept, in order: the first seq %d after the last read (%d) and the gap of "
          "the lost" % (seqs[0] if seqs else -1, last))
    samples, overflowed = read_bursts(an, 0.3)
    check(samples and not overflowed, "read again: no overflow (%d samples)" % len(samples))


def test_lua_samples(an, jack):
    print("-- timestamped lanes: a Lua LFO's pipe.send samples (lualfo, slot 9)")
    an.source_load(9, LUALFO, jackname="anton-mt-9" if jack else None, timeout_ms=60000 * SLOW)
    an.read_lane_samples()
    got, _ = read_bursts(an, 1.6)
    now = time.monotonic_ns() // 1000
    mine = [s for s in got if s.slot == 9 and s.name == "lfo"]
    gaps = [(b.time_us - a.time_us) / 1000 for a, b in zip(mine, mine[1:])]
    check(len(mine) >= 120 / SLOW and all(g > 0 for g in gaps)
          and abs(sum(gaps) / max(1, len(gaps)) - 10) < 1.0 * SLOW,
          "%d samples, in order, about 10 ms apart by their stamps (mean %.2f ms)"
          % (len(mine), sum(gaps) / max(1, len(gaps))))
    if mine:
        _, worst_all = sine_fit(mine, 1.0)
        # the script's phase from schedule.now() (whole ms), the stamp
        # micros() at the send: up to 1 ms apart, 2 pi / 2 * 1 ms of a 1 Hz sine
        check(worst_all < 0.006 * SLOW,
              "each value the script's 1 Hz sine at its stamp, the time of the send (largest "
              "difference %.4f)" % worst_all)
        check(all(s.time_us < now for s in mine), "no stamp after the read")
    an.source_unload(9, timeout_ms=30000 * SLOW)


def test_samples_teardown(an, jack, ids):
    print("-- timestamped lanes: an unloaded source's samples gone, its id not used again")
    an.read_lane_samples()
    time.sleep(0.3)  # slot 7's samples queued, not read
    an.source_unload(7, timeout_ms=30000 * SLOW)
    time.sleep(0.2)
    samples, _ = an.read_lane_samples()
    check(samples and not [s for s in samples if s.slot == 7]
          and all(s.slot == 3 for s in samples),
          "after slot 7's unload: none of its samples, also of those queued before (%d of "
          "slot 3's)" % len(samples))
    an.source_load(7, FIXTURE, jackname="anton-mt-7" if jack else None, timeout_ms=60000 * SLOW)
    time.sleep(0.3)
    samples, _ = an.read_lane_samples()
    seven = {s.lane_id for s in samples if s.slot == 7}
    entry = lane(an, 7)
    check(entry is not None and seven == {entry["id"]} and entry["id"] not in ids.values(),
          "slot 7 loaded again: its lane a new id (%s, was %s)" % (seven, ids.get(7)))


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
    ids = test_samples(an, args.jack)
    test_sample_overflow(an)
    test_lua_samples(an, args.jack)
    test_samples_teardown(an, args.jack, ids)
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
