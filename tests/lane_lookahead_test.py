#!/usr/bin/env python3
"""lane_lookahead_test.py - lane lookahead through libanton (API next;
include/anton.h "Lane lookahead", docs/lane-lookahead-plan.md), without JACK
(the transport and the notes through a host-I/O port, include/anton_hostio.h,
driven from here at real time as a host's audio thread would):

- ahead for each kind (tests/fixtures/modulation/lookahead): a free LFO,
  the random and smooth random shapes, a table, steps with glide, all from
  one start: every sample AHEAD, made the reader's horizon ahead of its time
  (its availability against its stamp), one a millisecond per lane, each
  value its generator's formula at its stamp (the start found from a 0.1 Hz
  saw's value); the latest-value table still at now;
- revisions: :set{} (a marker, rev 1, from the first grid time after the
  call, then the samples again: the rule-applied curve the old rate before
  the marker and the new one from it, one sample a millisecond), :stop()
  (a marker, no sample after it), an envelope (zero ahead before its
  trigger; :trigger() a marker and the attack, decay and the sustain held
  ahead; :release() a marker and the release to 0); markers always before
  their revision's samples, every lane's lane_seq consecutive with the
  markers counted;
- the reader's rule as a host applies it (a test reader holding samples,
  truncating them at markers) giving every lane's curve without a gap or a
  duplicate;
- LIVE: a script's pipe.send, at its time;
- horizons per reader: the default reader at 30 ms, reader A at 5 ms,
  reader B at 0: none gets a sample further ahead than its horizon, each
  every sample; the engine's lookahead the largest open horizon
  (anton_stats), following closes and changes; a decimated reader (rules)
  gets every marker of its lane, a reader whose rules leave a lane out none;
- a stall of the firmware thread longer than the horizon: the samples for
  the stall's times missing, the rest published when it ends, none twice;
- synced lanes on the host transport (a host-I/O port): a ramp synced to
  the beat made ahead from the predicted position at 120 BPM; a tempo
  change (to 150), a relocation, a stop and a start each a marker, the
  samples after it on the new tempo or place; a note-triggered envelope: a
  note on and a note off at frames, each a marker;
- try_read: as read when not contended; a reader's rules changed in a loop
  from another thread: ANTON_EBUSY answers, no errors (tests/lane_tryread_test
  checks it from C with an allocation counter and TSan).

    tests/lane_lookahead_test.py [--lib build/libanton.so]
"""
import argparse
import ctypes
import math
import os
import struct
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

FIXTURE = HERE / "fixtures" / "modulation" / "lookahead.epr"
CMD = 6
RATE = 48000
failures = []
AHEAD = z.ANTON_LANE_AHEAD
LIVE = z.ANTON_LANE_LIVE
MARKER = z.ANTON_LANE_MARKER


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def now_us():
    return time.monotonic_ns() // 1000


def f32(x):
    return struct.unpack("f", struct.pack("f", x))[0]


# --- the generators (luaModulation.cpp), written again ---

M64 = (1 << 64) - 1


def hash_unit(seed, k):
    zz = (k * 0x9E3779B97F4A7C15 + ((seed << 32) & M64) + seed) & M64
    zz = ((zz ^ (zz >> 30)) * 0xBF58476D1CE4E5B9) & M64
    zz = ((zz ^ (zz >> 27)) * 0x94D049BB133111EB) & M64
    zz ^= zz >> 31
    return f32((zz >> 40) / 8388608.0 - 1.0)


def frac(c):
    return c - math.floor(c)


def formula(name, cycles):
    f = frac(cycles)
    k = math.floor(cycles)
    if name == "ref":
        return 2 * f - 1
    if name == "sine":
        return (math.sin(f * 2 * math.pi) + 1) / 2
    if name == "rnd":
        b = hash_unit(5, k)
        if f < 0.3:
            a = hash_unit(5, k - 1)
            return a + (b - a) * (1 - math.cos(f / 0.3 * math.pi)) * 0.5
        return b
    if name == "smooth":
        a, b = hash_unit(9, k), hash_unit(9, k + 1)
        return a + (b - a) * (1 - math.cos(f * math.pi)) * 0.5
    if name == "table":
        pts = [0, 1, 0.25, 0.5]
        x = f * 4
        i = min(int(x), 3)
        return pts[i] + (pts[(i + 1) % 4] - pts[i]) * (x - i)
    if name == "steps":
        pts = [0, 0.5, 1, 0.25]
        i = k % 4
        v = pts[i]
        if f < 0.25:
            prev = pts[(i + 3) % 4]
            return prev + (v - prev) * (f / 0.25)
        return v
    raise ValueError(name)


RATES = {"ref": 0.1, "sine": 2, "rnd": 7, "smooth": 3, "table": 1.5, "steps": 8}


# --- a host's reader: the rule applied ---

class RuleReader:
    """keeps per lane the highest rev seen and the samples held (time ->
    value): a marker of a higher rev drops the held samples at or after its
    time; a sample of a lower rev is stale"""

    def __init__(self):
        self.rev = {}
        self.held = {}
        self.stale = 0
        self.markers = {}
        self.unmarked = 0  # a sample of a higher rev without its marker before it
        self.dropped = {}

    def take(self, s):
        lane = s.lane_id
        held = self.held.setdefault(lane, {})
        if s.flags & MARKER:
            self.markers.setdefault(lane, []).append(s)
            if s.rev > self.rev.get(lane, 0):
                gone = [t for t in held if t >= s.time_us]
                for t in gone:
                    del held[t]
                self.dropped[lane] = self.dropped.get(lane, 0) + len(gone)
                self.rev[lane] = s.rev
            return
        if s.rev < self.rev.get(lane, 0):
            self.stale += 1
            return
        if s.rev > self.rev.get(lane, 0):
            self.unmarked += 1
            self.rev[lane] = s.rev
        held[s.time_us] = (s.value, s.rev, s.flags)

    def curve(self, lane):
        return sorted(self.held.get(lane, {}).items())


class Reading:
    """a reader polled every interval: its samples with when each was read"""

    def __init__(self, read):
        self.read = read
        self.got = []  # (read time, sample)
        read()  # (from now on: what the reader had waiting is left out)

    def poll(self):
        samples, _ = self.read()
        t = now_us()
        self.got += [(t, s) for s in samples]
        return samples


def poll_for(readings, seconds, interval=0.002):
    deadline = time.time() + seconds
    while time.time() < deadline:
        for r in readings:
            r.poll()
        time.sleep(interval)
    for r in readings:
        r.poll()


def command(an, value, slot=0):
    an.set_value(slot, CMD, 0)
    time.sleep(0.04)
    an.set_value(slot, CMD, value)
    time.sleep(0.04)


def lane_ids(an):
    return {name: lid for lid, name in an.lane_names(refresh=True).items()}


def lane_seqs_ok(samples):
    """every lane's lane_seq consecutive (markers counted)"""
    last = {}
    bad = 0
    for s in samples:
        if s.lane_id in last and s.lane_seq != last[s.lane_id] + 1:
            bad += 1
        last[s.lane_id] = s.lane_seq
    return bad


def ms_steps_ok(curve):
    """one sample a millisecond, no gap, no duplicate"""
    times = [t for t, _ in curve]
    return all(b - a == 1000 for a, b in zip(times, times[1:]))


# --- the free kinds ---

def test_free(an, log):
    print("-- ahead: an LFO, random, smooth random, a table, steps with glide (horizon 30 ms)")
    reading = Reading(an.read_lane_samples)
    reading.poll()
    command(an, 1)
    settled = now_us() + 100000  # (command() sleeps: what came meanwhile was read late)
    poll_for([reading], 1.5)
    ids = lane_ids(an)
    names = {v: k for k, v in ids.items()}
    got = [(t, s) for t, s in reading.got if names.get(s.lane_id) in RATES]
    samples = [s for _, s in got]
    check(len(samples) > 6 * 1300, "every lane's samples (%d)" % len(samples))
    # a modulation's first sample is its first tick's, made at its time (LIVE)
    firsts = {}
    for s in samples:
        firsts.setdefault(s.lane_id, s)
    flags_ok = all(s.flags & AHEAD and not s.flags & (LIVE | MARKER) and s.rev == 0
                   for s in samples if s is not firsts[s.lane_id])
    check(flags_ok and all(s.flags & LIVE for s in firsts.values()),
          "all AHEAD, revision 0, but each lane's first (its first tick's: LIVE)")
    margins = sorted(s.time_us - t for t, s in got if t > settled)
    p50, p1 = margins[len(margins) // 2], margins[len(margins) // 100]
    check(p1 > 20000 and margins[-1] <= 31000,
          "made ahead: availability before the stamp p50 %.1f ms, p1 %.1f ms, at most %.1f ms "
          "(the horizon 30 ms, read every 2 ms)" % (p50 / 1000, p1 / 1000, margins[-1] / 1000))
    check(lane_seqs_ok(samples) == 0, "each lane's lane_seq consecutive")
    for name in RATES:
        lane = sorted((s.time_us, s.value) for s in samples if s.lane_id == ids[name])
        odd = [((b[0] - a[0]) / 1000, (a[0] - lane[0][0]) / 1000) for a, b in zip(lane, lane[1:])
               if b[0] - a[0] != 1000]
        check(ms_steps_ok(lane) and len(lane) > 1300,
              "%s: one sample a millisecond (%d%s)" % (name, len(lane),
                                                       "; steps of ms at ms: %s" % odd[:5] if odd else ""))
    # the start on the lanes' clock from the 0.1 Hz saw's values
    ref = [s for s in samples if s.lane_id == ids["ref"]]
    starts = sorted(s.time_us - (s.value + 1) / 2 / 0.1 * 1e6 for s in ref)
    start = starts[len(starts) // 2]
    worst = {}
    for name, rate in RATES.items():
        err = 0
        for s in samples:
            if s.lane_id != ids[name]:
                continue
            # (a sample within microseconds of a step's edge: either side)
            e = min(abs(s.value - formula(name, rate * (s.time_us + d - start) / 1e6))
                    for d in (-3, 0, 3))
            err = max(err, e)
        worst[name] = err
    check(all(e < 2e-4 for e in worst.values()),
          "each value its generator's at its stamp: %s" % ", ".join(
              "%s %.1g" % kv for kv in worst.items()))
    table = {(slot, name): value for slot, name, value, _ in an.read_lanes()[0]}
    t = now_us()
    v = table.get((0, "sine"))
    expect = formula("sine", 2 * (t - start) / 1e6)
    check(v is not None and abs(v - expect) < 0.1,
          "the latest-value table at now, not ahead (%.3f, the sine now %.3f)" % (v or -1, expect))
    return ids, start


def test_revisions(an, log, ids, start):
    print("-- revisions: :set{}, :stop(), an envelope's trigger and release")
    rule = RuleReader()
    reading = Reading(an.read_lane_samples)
    reading.poll()
    before = now_us()
    command(an, 5)  # sine:set{ rate = 5 }
    after = now_us()
    poll_for([reading], 0.4)
    samples = [s for _, s in reading.got]
    for s in samples:
        rule.take(s)
    sine = ids["sine"]
    marks = [s for s in samples if s.lane_id == sine and s.flags & MARKER]
    check(len(marks) == 1 and marks[0].rev == 1 and before < marks[0].time_us <= after + 2000,
          ":set{} a marker of revision 1 from just after the call (%s)"
          % [(m.rev, m.time_us - before) for m in marks])
    if not marks:
        return
    t0 = marks[0].time_us
    idx = samples.index(marks[0])
    old_after = [s for s in samples[:idx] if s.lane_id == sine and s.time_us >= t0]
    new = [s for s in samples[idx:] if s.lane_id == sine and not s.flags & MARKER]
    check(old_after and all(s.rev == 0 for s in samples[:idx] if s.lane_id == sine),
          "before it, revision 0's samples, %d of them for its time and after (made ahead)"
          % len(old_after))
    check(new and new[0].time_us == t0 and all(s.rev == 1 for s in new)
          and all(b.time_us - a.time_us == 1000 for a, b in zip(new, new[1:])),
          "after it, revision 1's samples from its time on, one a millisecond (%d)" % len(new))
    curve = rule.curve(sine)
    check(ms_steps_ok(curve) and rule.stale == 0 and rule.unmarked == 0,
          "the rule applied: one curve, a sample a millisecond, %d held samples dropped at the "
          "marker, none stale" % rule.dropped.get(sine, 0))
    pre = [(t, v) for t, (v, r, f) in curve if t < t0]
    post = [(t, v) for t, (v, r, f) in curve if t >= t0]
    err_pre = max(abs(v - formula("sine", 2 * (t - start) / 1e6)) for t, v in pre) if pre else 1
    # after: 5 Hz, its phase the old one's at the call (fitted)
    best = (1, 0)
    for k in range(-2000, 2001):
        anchor = t0 + k  # the call's time, within 2 ms of the marker
        ph = 2 * (anchor - start) / 1e6
        e = max(abs(v - formula("sine", ph + 5 * (t - anchor) / 1e6)) for t, v in post[:200])
        best = min(best, (e, k))
    check(err_pre < 2e-4 and best[0] < 2e-4,
          "before the marker the 2 Hz sine (%.1g), from it 5 Hz from the phase it had at the call "
          "(%.1g, the call %d us before the marker)" % (err_pre, best[0], -best[1]))

    print("-- :stop(): a marker, nothing after it")
    reading = Reading(an.read_lane_samples)
    command(an, 6)
    poll_for([reading], 0.2)
    samples = [s for _, s in reading.got]
    for s in samples:
        rule.take(s)
    marks = [s for s in samples if s.lane_id == sine and s.flags & MARKER]
    check(len(marks) == 1 and marks[0].rev == 2, ":stop() a marker of revision 2")
    if marks:
        idx = samples.index(marks[0])
        check(not [s for s in samples[idx + 1:] if s.lane_id == sine],
              "no sample of the lane after it")
        curve = rule.curve(sine)
        check(curve and curve[-1][0] < marks[0].time_us,
              "the rule's curve ends before the marker's time (%d held samples dropped)"
              % (rule.dropped.get(sine, 0)))

    print("-- an envelope: zero ahead, then trigger and release")
    reading = Reading(an.read_lane_samples)
    command(an, 2)
    poll_for([reading], 0.2)
    env = lane_ids(an)["env"]
    command(an, 3)
    poll_for([reading], 0.4)
    command(an, 4)
    poll_for([reading], 0.4)
    samples = [s for _, s in reading.got if s.lane_id == env]
    rule = RuleReader()
    for s in samples:
        rule.take(s)
    marks = [s for s in samples if s.flags & MARKER]
    check(len(marks) == 2 and [m.rev for m in marks] == [1, 2],
          "a marker at the trigger (rev 1) and one at the release (rev 2): %s"
          % [m.rev for m in marks])
    if len(marks) == 2:
        curve = rule.curve(env)
        zero = [v for t, (v, r, f) in curve if t < marks[0].time_us]
        held = [(t, v) for t, (v, r, f) in curve if marks[0].time_us <= t < marks[1].time_us]
        rel = [(t, v) for t, (v, r, f) in curve if t >= marks[1].time_us]
        aheads = [s for s in samples if not s.flags & MARKER]
        check(zero and all(v == 0 for v in zero), "zero ahead before the trigger (%d)" % len(zero))
        peak = max((v for _, v in held), default=0)
        attack = [b[1] - a[1] for a, b in zip(held, held[1:]) if b[1] > a[1]]
        check(peak > 0.99 and attack and abs(max(attack) - 0.02) < 0.001
              and abs(held[-1][1] - 0.5) < 1e-6 and sum(1 for _, v in held if v == 0.5) > 100,
              "after the trigger: the attack (0.02 a ms) to 1, the decay, the sustain 0.5 held "
              "ahead (%d samples at 0.5)" % sum(1 for _, v in held if v == 0.5))
        check(rel and abs(rel[0][1] - 0.5) < 0.01 and rel[-1][1] == 0
              and all(b[1] <= a[1] for a, b in zip(rel, rel[1:]))
              and abs((rel[0][1] - rel[50][1]) - 0.5 * 50 / 200) < 0.01,
              "after the release: from 0.5 down to 0 in 200 ms")
        check(ms_steps_ok(curve) and rule.stale == 0 and rule.unmarked == 0,
              "one curve, a sample a millisecond, none stale")
        # the first of a revision is the tick's after the event, made at its
        # time (LIVE); the rest ahead
        firsts = [next((s for s in aheads if s.rev == r), None) for r in (0, 1, 2)]
        check(all(s.flags & AHEAD for s in aheads if s not in firsts),
              "the envelope's samples AHEAD, but each revision's first (the event's tick: %s)"
              % ["LIVE" if f and f.flags & LIVE else "AHEAD" for f in firsts])
    command(an, 11)


def test_live(an, log):
    print("-- LIVE: a script's pipe.send")
    reading = Reading(an.read_lane_samples)
    command(an, 9)
    poll_for([reading], 0.5)
    command(an, 10)
    live = lane_ids(an).get("live")
    samples = [(t, s) for t, s in reading.got if s.lane_id == live]
    check(len(samples) > 30 and all(s.flags & LIVE and not s.flags & AHEAD and s.rev == 0
                                    and s.time_us <= t for t, s in samples),
          "%d samples, each LIVE, revision 0, at its time (none ahead)" % len(samples))


def test_horizons(an, log):
    print("-- each reader's horizon: the default 30 ms, A 5 ms, B 0")
    command(an, 1)
    a = an.lane_reader(horizon_us=5000)
    b = an.lane_reader()
    readers = [Reading(an.read_lane_samples), Reading(a.read), Reading(b.read)]
    check(an.stats()["rings"]["lanes"]["samples"]["lookaheadUs"] == 30000,
          "the engine's lookahead the largest open horizon (30000)")
    for r in readers:
        r.poll()
    t0 = now_us() + 50000
    poll_for(readers, 0.8)
    t1 = now_us() - 50000
    ahead = []
    sets = []
    for r, h in zip(readers, (30000, 5000, 0)):
        lead = [s.time_us - t for t, s in r.got if not s.flags & MARKER]
        ahead.append(max(lead))
        sets.append({(s.lane_id, s.time_us) for t, s in r.got if t0 <= s.time_us <= t1})
    check(ahead[0] <= 30000 and ahead[1] <= 5000 and ahead[2] <= 0
          and ahead[0] > 20000 and ahead[1] > 2000,
          "none further ahead than its horizon: at most %.1f, %.1f, %.1f ms ahead"
          % tuple(x / 1000 for x in ahead))
    check(sets[0] and sets[0] == sets[1] == sets[2],
          "each every sample (%d in the middle of the window, the same in all three)" % len(sets[0]))
    an.lane_horizon(0)
    la = an.stats()["rings"]["lanes"]["samples"]["lookaheadUs"]
    b.horizon(12000)
    lb = an.stats()["rings"]["lanes"]["samples"]["lookaheadUs"]
    b.close()
    lc = an.stats()["rings"]["lanes"]["samples"]["lookaheadUs"]
    a.close()
    ld = an.stats()["rings"]["lanes"]["samples"]["lookaheadUs"]
    check((la, lb, lc, ld) == (5000, 12000, 5000, 0),
          "the lookahead follows: default to 0: %d, B to 12 ms: %d, B closed: %d, A closed: %d"
          % (la, lb, lc, ld))
    try:
        an.lane_horizon(100001)
        check(False, "a horizon over 100 ms refused")
    except z.AntonError as error:
        check(error.code == z.ANTON_EINVAL, "a horizon over 100 ms refused (EINVAL)")
    an.lane_horizon(30000)

    print("-- rules: a decimated reader gets every marker of its lane, one that leaves it out none")
    ids = lane_ids(an)
    L = z.LaneRule
    dec = an.lane_reader([L(lane_id=ids["sine"], max_rate_hz=50)], horizon_us=10000)
    other = an.lane_reader([L(lane_id=ids["ref"])], horizon_us=10000)
    rd, ro = Reading(dec.read), Reading(other.read)
    poll_for([rd, ro], 0.2)
    command(an, 5)
    poll_for([rd, ro], 0.3)
    dm = [s for _, s in rd.got if s.flags & MARKER]
    ds = [s for _, s in rd.got if not s.flags & MARKER]
    check(len(dm) == 1 and dm[0].lane_id == ids["sine"] and 40 <= len(ds) / 0.6 <= 60,
          "the decimated reader: the marker (%d) beside its 50 a second (%.0f)"
          % (len(dm), len(ds) / 0.6))
    check(not [s for _, s in ro.got if s.flags & MARKER or s.lane_id != ids["ref"]],
          "the reader of another lane: no marker")
    dec.close()
    other.close()
    command(an, 11)


def test_knobs(an, log):
    print("-- knobs: :set{} 100 times a second on four lanes")
    ids_before = lane_ids(an)
    L = z.LaneRule
    command(an, 18)
    ids = lane_ids(an)
    dec = an.lane_reader([L(lane_id=ids["k1"], max_rate_hz=50)], horizon_us=10000)
    rd = Reading(dec.read)
    poll_for([rd], 1.0)
    command(an, 19)
    marks = [s for _, s in rd.got if s.flags & MARKER]
    kept = [s.time_us for _, s in rd.got if not s.flags & MARKER]
    gaps = [b - a for a, b in zip(kept, kept[1:])]
    span = (kept[-1] - kept[0]) / 1e6 if len(kept) > 1 else 1
    check(len(marks) > 50 and gaps and min(gaps) >= 19500 and (len(kept) - 1) / span <= 50.5,
          "a reader decimated to 50 a second: %d markers, its samples still at most 50 a second "
          "(%.1f), never closer than its period (the closest %.1f ms)"
          % (len(marks), (len(kept) - 1) / span, min(gaps or [0]) / 1000))
    dec.close()

    print("-- the ring's cost: the same at a 100 ms horizon, read every 20 ms")
    an.lane_horizon(100000)
    before = an.stats()["modulation"]
    reading = Reading(an.read_lane_samples)
    command(an, 18)
    overflows = 0
    t0 = time.time()
    while time.time() < t0 + 1.0:
        samples, over = an.read_lane_samples()
        overflows += 1 if over else 0
        reading.got += [(now_us(), s) for s in samples]
        time.sleep(0.02)
    command(an, 19)
    after = an.stats()["modulation"]
    span = time.time() - t0
    ks = {lane_ids(an)["k%d" % i] for i in range(1, 5)}
    records = [s for _, s in reading.got if s.lane_id in ks]
    lost = [s for s in records if s.lost]
    revs = after["revisions"] - before["revisions"]
    again = after["revisedRecords"] - before["revisedRecords"]
    per_lane = {}
    for s in records:
        if s.flags & MARKER:
            per_lane[s.lane_id] = per_lane.get(s.lane_id, 0) + 1
    check(not lost and not overflows and again > 30000,
          "no record lost (%d records in %.1f s, %.0f a second; %d revisions, %d samples made "
          "again: a revision republishes the window, 100 at 100 ms)"
          % (len(records), span, len(records) / span, revs, again))
    check(per_lane and max(per_lane.values()) <= span * 1000 / 10 + 20,
          "at most one revision a lane per event tick (markers per lane: %s)"
          % sorted(per_lane.values()))
    an.lane_horizon(30000)
    command(an, 11)

    print("-- mixed senders: pipe.send on a modulation's pipe, logged once")
    log.clear()
    command(an, 20)
    time.sleep(0.1)
    command(an, 21)
    command(an, 21)
    time.sleep(0.1)
    lines = [l for _, _, l in log.take() if "both send" in l]
    check(len(lines) == 1, "one log line: %s" % lines)
    command(an, 11)


def test_stall(an, log):
    print("-- a stall of the firmware thread longer than the horizon (30 ms)")
    command(an, 1)
    reading = Reading(an.read_lane_samples)
    poll_for([reading], 0.2)
    missed0 = an.stats()["modulation"]["missed"]
    log.clear()
    command(an, 16)  # ~130 ms in one C call (more under a sanitizer)
    line = None
    deadline = time.time() + 10
    while not line and time.time() < deadline:
        poll_for([reading], 0.05)
        line = log.wait("MOD stall", 0.01)
    poll_for([reading], 0.2)
    missed = an.stats()["modulation"]["missed"] - missed0
    sine = lane_ids(an)["sine"]
    ss = [(t, s) for t, s in reading.got if s.lane_id == sine]
    times = [s.time_us for _, s in ss]
    gaps = [(a, b) for a, b in zip(times, times[1:]) if b - a > 10000]
    check(line and missed > 60, "the stall (%s; %d ticks missed)" % (line, missed))
    stall_ms = float(line.split("ms=")[1]) if line else 0
    check(len(gaps) == 1 and len(times) == len(set(times))
          and abs((gaps[0][1] - gaps[0][0]) / 1000 - (stall_ms - 30)) < 15
          and all(b > a for a, b in zip(times, times[1:])),
          "one gap, the times not reached before it ended (%.0f ms), none twice (%s)"
          % ((gaps[0][1] - gaps[0][0]) / 1000 if gaps else -1,
             [((b - a) / 1000, a - times[0]) for a, b in gaps]))
    if gaps:
        resumed = [(t, s) for t, s in ss if s.time_us >= gaps[0][1]]
        check(resumed and resumed[0][1].time_us <= resumed[0][0]
              and resumed[0][1].flags & LIVE and any(s.flags & AHEAD for _, s in resumed[1:40])
              # (a read may catch the tick's samples half pushed: the next reads have the rest)
              and max(s.time_us - t for t, s in resumed if t <= resumed[0][0] + 10000) > 20000,
              "resumed from the tick after it (LIVE), the horizon's samples at once (AHEAD)")
    command(an, 11)


# --- the host transport through a host-I/O port ---

class Host(threading.Thread):
    """a host's audio thread: 256-frame cycles at real time, the position
    every cycle (beats accumulated at the tempo while rolling); changes asked
    for by the test take effect at the next cycle, which notes when"""

    def __init__(self, port):
        super().__init__(daemon=True)
        self.port = port
        self.lock = threading.Lock()
        self.rolling = False
        self.bpm = 120.0
        self.beats = 0.0
        self.inputs = []
        self.running = True
        self.changes = []  # (monotonic us, what)

    def ask(self, what, **kw):
        with self.lock:
            self.pending = (what, kw)

    def run(self):
        n = 256
        t0 = time.monotonic()
        elapsed = 0
        self.pending = None
        while self.running:
            due = t0 + elapsed / RATE
            delay = due - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            with self.lock:
                p, self.pending = self.pending, None
                ins, self.inputs = self.inputs, []
            if p:
                what, kw = p
                if what == "tempo":
                    self.bpm = kw["bpm"]
                elif what == "locate":
                    self.beats = kw["beats"]
                elif what == "stop":
                    self.rolling = False
                elif what == "start":
                    self.rolling = True
                self.changes.append((now_us(), what))
            pos = hostio.anton_hostio_position()
            pos.rolling = 1 if self.rolling else 0
            pos.frame = elapsed
            pos.bbt = 1
            pos.bar = float(int(self.beats // 4))
            pos.bar_beat = self.beats - pos.bar * 4
            pos.beats_per_bar = 4
            pos.beat_unit = 4
            pos.bpm = self.bpm
            self.port.cycle(n, pos, ins)
            elapsed += n
            if self.rolling:
                self.beats += n / RATE * self.bpm / 60.0

    def note(self, data):
        with self.lock:
            self.inputs.append((10, 0, bytes(data)))


def slope_per_ms(samples):
    """the ramp's rise a millisecond (its wraps left out), median"""
    d = sorted(b.value - a.value for a, b in zip(samples, samples[1:])
               if b.time_us - a.time_us == 1000 and 0 <= b.value - a.value < 0.5)
    return d[len(d) // 2] if d else 0


def test_synced(an, log, port):
    print("-- synced: a ramp on the beat from the host's transport (a host-I/O port)")
    host = Host(port)
    host.start()
    try:
        time.sleep(0.2)
        host.ask("start")
        time.sleep(0.3)
        rule = RuleReader()
        reading = Reading(an.read_lane_samples)
        command(an, 7)
        poll_for([reading], 0.6)
        sync = lane_ids(an)["sync"]

        def events(what, wait=0.6, **kw):
            mark = len(reading.got)
            host.ask(what, **kw)
            poll_for([reading], wait)
            at = [t for t, w in host.changes if w == what][-1]
            got = [s for _, s in reading.got[mark:] if s.lane_id == sync]
            return at, got

        first = [s for _, s in reading.got if s.lane_id == sync]
        ahead = [s for s in first if not s.flags & MARKER]
        check(len(ahead) > 400 and all(s.flags & AHEAD for s in ahead[40:])
              and abs(slope_per_ms(ahead) - 0.002) < 2e-5,
              "rolling at 120 BPM: AHEAD, the ramp 2 beats a second (%.5f a ms)"
              % slope_per_ms(ahead))
        results = []
        for what, kw, slope in (("tempo", {"bpm": 150.0}, 0.0025), ("locate", {"beats": 33.5}, None),
                                ("stop", {}, None), ("start", {}, 0.0025)):
            at, got = events(what, **kw)
            marks = [s for s in got if s.flags & MARKER]
            after = [s for s in got if not s.flags & MARKER and marks and s.rev == marks[-1].rev]
            ok = bool(marks) and abs(marks[0].time_us - at) < 25000
            detail = "%d marker(s), the first %+.1f ms from the change" % (
                len(marks), (marks[0].time_us - at) / 1000 if marks else 0)
            if slope is not None:
                ok = ok and abs(slope_per_ms(after) - slope) < 3e-5
                detail += ", then %.5f a ms" % slope_per_ms(after)
            if what == "locate" and after:
                # 33.5 beats: the ramp half way through its beat at the relocation
                first_after = after[0]
                expect = frac(33.5 + (first_after.time_us - at) / 1e6 * 2.5)
                ok = ok and abs(first_after.value - expect) < 0.05
                detail += ", at the new place (%.3f, %.3f expected)" % (first_after.value, expect)
            results.append(ok)
            check(ok, "%s: %s" % (what, detail))
        for _, s in reading.got:
            if s.lane_id == sync:
                rule.take(s)
        check(rule.stale == 0 and rule.unmarked == 0 and ms_steps_ok(rule.curve(sync)),
              "the rule applied: one curve a sample a millisecond, every revision after its marker")
        command(an, 11)

        print("-- an envelope from notes at frames")
        reading = Reading(an.read_lane_samples)
        command(an, 8)
        poll_for([reading], 0.2)
        host.note([0x90, 60, 127])
        poll_for([reading], 0.3)
        host.note([0x80, 60, 0])
        poll_for([reading], 0.3)
        env = lane_ids(an)["noteenv"]
        samples = [s for _, s in reading.got if s.lane_id == env]
        marks = [s for s in samples if s.flags & MARKER]
        rule = RuleReader()
        for s in samples:
            rule.take(s)
        curve = rule.curve(env)
        check(len(marks) == 2 and max(v for _, (v, r, f) in curve) > 0.99
              and abs(curve[-1][1][0]) < 1e-6 and ms_steps_ok(curve),
              "a note on and a note off: a marker each (%d), the attack to 1, the release to 0"
              % len(marks))
        command(an, 11)
    finally:
        host.running = False
        host.join()


class ClockHost(threading.Thread):
    """a host's audio thread feeding MIDI clock (24 a quarter at 120 BPM) into
    DIN 1 at its frames, after a Start; clocking False: the clock stops
    (no Stop), the cycles go on"""

    def __init__(self, port):
        super().__init__(daemon=True)
        self.port = port
        self.running = True
        self.clocking = True
        self.started = False
        self.last_clock_us = 0

    def run(self):
        n = 256
        per = RATE * 60.0 / 120.0 / 24.0  # frames a pulse
        t0 = time.monotonic()
        elapsed = 0
        next_clock = float(n)
        while self.running:
            due = t0 + elapsed / RATE
            delay = due - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            ins = []
            if not self.started:
                ins.append((0, z.ANTON_PORT_DIN1, bytes([0xFA])))
                self.started = True
            while next_clock < elapsed + n:
                if self.clocking:
                    ins.append((int(next_clock - elapsed), z.ANTON_PORT_DIN1, bytes([0xF8])))
                    self.last_clock_us = now_us() + int((next_clock - elapsed) / RATE * 1e6)
                next_clock += per
            self.port.cycle(n, None, ins)
            elapsed += n


def test_clock_lost(an, log, port):
    print("-- a MIDI clock that stops without a Stop: the synced lane held")
    host = ClockHost(port)
    host.start()
    try:
        time.sleep(1.0)
        reading = Reading(an.read_lane_samples)
        command(an, 7)
        poll_for([reading], 1.0)
        sync = lane_ids(an)["sync"]
        ahead = [s for _, s in reading.got if s.lane_id == sync and not s.flags & MARKER]
        check(len(ahead) > 500 and sum(1 for s in ahead if s.flags & AHEAD) > len(ahead) * 0.9
              and abs(slope_per_ms(ahead) - 0.002) < 1e-4,
              "on the clock: AHEAD, the ramp 2 beats a second (%.5f a ms)" % slope_per_ms(ahead))
        mark = len(reading.got)
        host.clocking = False
        time.sleep(0.005)
        poll_for([reading], 0.4)
        last = host.last_clock_us
        got = [s for _, s in reading.got[mark:] if s.lane_id == sync]
        marks = [s for s in got if s.flags & MARKER]
        rule = RuleReader()
        for _, s in reading.got:
            if s.lane_id == sync:
                rule.take(s)
        curve = rule.curve(sync)
        detect = 2 * 20833 + 10000
        # (from the last pulse's arrival: a host-I/O cycle hands its input over at the cycle's
        # end, up to a period after the frame; and the tick's millisecond)
        slack = 256 / RATE * 1e6 + 2000
        after = [s for s in got[got.index(marks[0]) + 1:]] if marks else []
        check(len(marks) == 1 and -2000 <= marks[0].time_us - (last + detect) <= slack
              and not after,
              "a marker %.1f ms after the last pulse (detection: 2 pulses + 10 ms = %.1f ms), "
              "nothing after it" % (((marks[0].time_us - last) / 1000) if marks else -1,
                                    detect / 1000))
        check(curve and curve[-1][0] <= last + detect + slack,
              "the rule's curve ends there: no prediction played past the dead clock for longer "
              "than the detection (%.1f ms after the last pulse)" % ((curve[-1][0] - last) / 1000))
        mark = len(reading.got)
        host.clocking = True
        poll_for([reading], 0.4)
        again = [s for _, s in reading.got[mark:] if s.lane_id == sync and not s.flags & MARKER]
        check(len(again) > 200, "the clock back: the samples again (%d)" % len(again))
        stats = an.stats()["modulation"]
        check(stats.get("clockLosses", 0) >= 1, "counted (anton_stats modulation clockLosses %s)"
              % stats.get("clockLosses"))
    finally:
        host.running = False
        host.join()


def test_try_read(an, log):
    print("-- try_read: as read; EBUSY while another thread changes the reader's rules")
    command(an, 1)
    r = an.lane_reader(horizon_us=8000)
    time.sleep(0.1)
    got, over = r.try_read()
    check(got is not None and len(got) > 300 and not over,
          "uncontended: the samples (%d)" % len(got or []))
    stop = [False]
    changes = [0]

    def churn():
        L = z.LaneRule
        while not stop[0]:
            r.rules([L(slot=0)] * 64)
            r.rules([])
            changes[0] += 2

    thread = threading.Thread(target=churn)
    thread.start()
    busy = reads = 0
    errors = []
    longest = 0
    deadline = time.time() + 1.0
    while time.time() < deadline:
        t = time.perf_counter()
        try:
            samples, _ = r.try_read()
        except z.AntonError as error:
            errors.append(error)
            samples = []
        longest = max(longest, time.perf_counter() - t)
        if samples is None:
            busy += 1
        else:
            reads += 1
    stop[0] = True
    thread.join()
    # (EBUSY needs the two calls to overlap: from Python rarely; the C test,
    # tests/lane_tryread_test.c, counts them under a tighter loop)
    check(reads > 0 and not errors,
          "%d answers ANTON_EBUSY, %d reads, no error, %d rule changes (the longest call %.2f ms "
          "with Python's overhead)" % (busy, reads, changes[0], longest * 1000))
    stats = [x for x in an.stats()["rings"]["lanes"]["samples"]["readers"]]
    check(any(x.get("busy", 0) >= busy for x in stats),
          "anton_stats counts them (%s)" % [x.get("busy") for x in stats])
    r.close()
    command(an, 11)


class Log:
    def __init__(self, an):
        self.an = an
        self.lines = []

    def take(self):
        self.lines += self.an.read_log()[0]
        return self.lines

    def wait(self, text, seconds=3.0):
        deadline = time.time() + seconds
        while time.time() < deadline:
            for _, _, line in self.take():
                if text in line:
                    return line
            time.sleep(0.02)
        return None

    def clear(self):
        self.take()
        self.lines = []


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
    supp = HERE / "anton-tsan.supp"
    env.setdefault("TSAN_OPTIONS", "halt_on_error=1:second_deadlock_stack=1:suppressions=%s" % supp)
    print("(running again with LD_PRELOAD=%s)" % path, flush=True)
    os.execve(sys.executable, [sys.executable] + sys.argv, env)


def midi_clock_main(args):
    """the MIDI clock part: a runtime of its own (one a process), ANTON_TRANSPORT_MIDI"""
    an = z.anton(args.lib)
    work = tempfile.mkdtemp(prefix="lane_lookahead_test.")
    an.create(work, transport=z.ANTON_TRANSPORT_MIDI, lane_lookahead_us=30000)
    log = Log(an)
    try:
        an.source_load(0, str(FIXTURE))
        port = hostio.Port(an, 0, RATE)
        time.sleep(0.2)
        test_clock_lost(an, log, port)
        port.close()
    finally:
        an.destroy()
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--midi-clock", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.midi_clock:
        return midi_clock_main(args)
    preload_sanitizer(args.lib)
    an = z.anton(args.lib)
    if not hasattr(an.libanton, "anton_lane_reader_try_read"):
        print("SKIP: the library has no lane lookahead")
        return 77
    work = tempfile.mkdtemp(prefix="lane_lookahead_test.")
    an.create(work, transport=z.ANTON_TRANSPORT_JACK, lane_lookahead_us=30000)
    log = Log(an)
    try:
        an.source_load(0, str(FIXTURE))
        port = hostio.Port(an, 0, RATE)
        time.sleep(0.2)
        ids, start = test_free(an, log)
        test_revisions(an, log, ids, start)
        test_live(an, log)
        test_horizons(an, log)
        test_knobs(an, log)
        test_stall(an, log)
        test_try_read(an, log)
        test_synced(an, log, port)
        port.close()
    finally:
        an.destroy()
    child = subprocess.run([sys.executable, __file__, "--lib", args.lib, "--midi-clock"],
                           capture_output=True, text=True)
    sys.stdout.write(child.stdout)
    if child.returncode != 0:
        failures.append("the MIDI clock part (exit %d)%s" % (child.returncode,
                        (": " + child.stderr[-400:]) if child.stderr else ""))
    if failures:
        print("%d FAILED" % len(failures))
        for f in failures:
            print("  " + f)
        return 1
    print("all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
