# Plan: lane lookahead (samples published ahead of their time, revised when they change)

Status: built on `wip/lane-lookahead` (2026-12-18), "API next" in include/anton.h (numbered at
the merge, 20 if nothing else claims it), ABI 1; see "As built" at the end. Plan approved by the
owner (2026-12-18). WP1 of the LV2 modulation work:
zynthian-host builds it (a wip branch, the next API number), anton-zynthian reviews the header
before the merge. WP2: electra-engine's native renderer `zynlibs/zynmod` consumes it. WP3:
anton.lv2's P3 (CV lanes in `run()`) shares its "value at time t" evaluation.

Background: docs/modulation.md (the native engine: values computed from time at 1 kHz),
include/anton.h "Timestamped lanes" (API 13), lane rules and readers (API 14),
docs/patterns.md "Timing (S2)" (steps made ahead on a predicted transport),
docs/lv2-plugin-plan.md §4.

## 1. Why

zynmod renders modulation at exact frames in its JACK process callback. Lane samples reach it
after their time (the firmware thread's tick, then the ring: about 5 ms median, 10 ms p99 through
Python's poll; the stamps themselves are exact). Rendering at frame accuracy then costs a delay of
one period plus that jitter (~7 ms). The native engine's values are a function of its parameters
and time (or the transport position), so it can publish them **ahead**: the renderer then has
every sample before its frame, with no added latency.

## 2. What can be made ahead

| Source | Ahead | Notes |
| --- | --- | --- |
| LFO, free rate | yes | phase from time |
| LFO, synced | yes | phase from the predicted transport position (S2's prediction) |
| random / smooth random | yes | already deterministic: `hashUnit(seed, cycle index)` |
| table shapes, steps (with glide) | yes | functions of the phase |
| envelope, after its trigger | yes, until its release | sustain is assumed until the release event, which revises (§3) |
| envelope triggered by notes or Lua | no, until triggered | the trigger is an event: its samples are published (revised) from the trigger's time |
| Lua `pipe.send` | no | samples exist only when sent: published at their time, flagged `LIVE` |

## 3. Semantics

- **Horizon:** `lane_lookahead_us` in `anton_options` (0: off, today's behaviour; the host sets about
  one period plus 2 ms, e.g. 8000 at 256 frames and 48 kHz; capped at 100 ms). At each tick
  (1 ms) the engine publishes each running modulation's sample for `now + lookahead` (on enable or
  a modulation's start: every sample of the window at once).
- **Flags** in the sample: `AHEAD` (computed before its time, a prediction that holds unless
  revised), `LIVE` (a sample made at its time: Lua, or a trigger's first).
- **Revision, per lane:** a `u32 rev` in each sample, starting at 0. An event that changes the
  lane's future increments the lane's `rev` and re-publishes the lane from the event's time `t0`
  to `now + lookahead` with the new `rev`, in increasing time. Events:
  - a parameter change from Lua (`:set{}`), effective at its time (the next tick);
  - `:trigger()`, `:release()`, `:stop()`, a note that triggers or releases an envelope;
  - for synced lanes: a transport relocation, a tempo change, Start, Stop, Continue (from the
    event's frame, mapped to the library's clock). On Stop a synced lane does what it does today
    after Stop, and that is what the revised samples say;
  - a stall of the firmware thread longer than the horizon: the samples missing for times not yet
    reached are published when it resumes (the past stays missing, as missed ticks today).
- **A reader's rule:** keep per lane the highest `rev` seen. A sample with a higher `rev`:
  drop the lane's held samples with time ≥ that sample's time, then take it (and set the lane's
  `rev`). A sample with a lower `rev` than the lane's: stale, drop it. Equal: take it. Samples
  before a revision's `t0` stay valid: a revision never reaches into the past.
- `lane_seq` (API 14) keeps counting every published sample of the lane, revisions included;
  `LOST` keeps its meaning (ring overflow).
- Lane rules and decimation (API 14) apply to ahead samples as to others; a decimated reader
  receives the revised samples on its grid.

## 4. The RT-safe read

`anton_lane_reader_try_read(reader, anton_lane_slim *, max, int *overflow)`:
- the same result as `anton_lane_reader_read` when it gets the reader's lock with try-lock;
  otherwise (a concurrent `anton_lane_reader_rules` on the same reader) it returns
  `ANTON_EBUSY` with no samples, at once;
- no allocation, no wait, no system call that blocks: the ring is lock-free; the JACK frame
  mapping uses `jack_time_to_frames` and the per-256-sample offset measurement
  (`clock_gettime`, `jack_get_time`), which are real-time safe;
- callable from a JACK process callback; one thread per reader at a time (as today).

## 5. API

- `anton_options.lane_lookahead_us` (appended; `struct_size`);
- `anton_lane_slim` and `anton_lane_stamped` gain `rev` (in reserved space, so the sizes stay);
  `flags` bits `ANTON_LANE_AHEAD`, `ANTON_LANE_LIVE`;
- `anton_lane_reader_try_read`;
- the API number at the merge (zynthian-host: 20); anton.py gains the fields and `try_read` isn't
  wrapped (it's for C callers);
- the latest-value table (`anton_read_lanes`) keeps showing the value at *now*, not ahead.

## 6. Tests and measurements

- an LFO, a synced LFO across a tempo change and a relocation, steps, random, an envelope with a
  trigger and a release: every sample published ahead by the horizon (its publish time vs its
  stamp), values equal to the engine's at their time, revisions from the event's time onward with
  the reader's rule giving the same curve as without lookahead;
- `try_read` under a concurrent rules change (EBUSY, never blocks), TSan clean;
- `tests/modulation_bench.py` gains the **delivery latency** (a sample's availability in the ring
  minus its stamp: p50/p99, idle and during loads): negative by the horizon with lookahead, and
  measured today without it;
- the CI long run's stress and TSan jobs include the new checks.

## 7. Open points

1. The horizon per runtime or per reader (a renderer and a Python reader want different ones; the
   ring is shared, so per runtime with readers ignoring `AHEAD` samples they don't want?).
2. Whether the firmware thread should get a low real-time priority as well (the owner's call: a
   heavy script would then compete with audio threads; the watchdog caps a pass at 250 ms).

## As built (wip/lane-lookahead)

Three decisions of zynmod's (the consumer) changed the plan; they are in the header
(include/anton.h "Lane lookahead"), which is the reference:

1. **Explicit revision markers.** A revision is a record of its own in the stream, before its
   samples: `ANTON_LANE_MARKER` in the slim record's flags, `time_us`/`jack_frames` the time the
   lane changes from, `rev` the new revision, `value` 0 and meaningless. A reader drops its held
   samples of the lane at or after the marker's time (clamped to its own render position: a
   marker in a reader's past means "from now") even when no sample follows (`:stop()`, a
   suspended source: the lane holds). Each sample keeps its `rev` (u32, in the structs' former
   `reserved`). `lane_seq` counts markers too (a gap is records lost, `ANTON_LANE_LOST` on the
   next one handed out); rules and decimation never drop a marker of a lane the reader takes (a
   decimated lane's grid starts again at the marker).
2. **The horizon per reader, filtered at the read.** Each reader has its own
   (`anton_lane_reader_horizon`; the default reader's `anton_lane_horizon`, starting at
   `anton_options.lane_lookahead_us`; an opened reader 0). The engine computes ahead to the
   largest horizon of the open readers (at most 100 ms; `runtimeSetLaneLookahead`). A reader is
   handed a record only once its time is within its horizon: the ones further ahead wait in the
   reader (a fixed array of 4096 records per reader, allocated when it opens; more are lost with
   `ANTON_LANE_LOST`) and come at a later read, in the order read. A marker read drops the
   reader's held records it revises (an older revision at or after its time), as the rule
   would: those are not lost (a gap in `lane_seq` ending at the marker). So a short-horizon
   reader never holds far-future samples, and a 0-horizon reader gets every sample at its time.
3. **Each sample's `time_us` and `jack_frames` for its own (future) time.** `time_us` is the
   engine's grid time; `jack_frames` is mapped at the read, as before, but from a **cycle clock**
   the runtime's JACK clients publish every process cycle (the cycle's first frame, its start
   and the next cycle's start: JACK's DLL estimates from `jack_get_cycle_times`, moved to
   CLOCK_MONOTONIC by the offset measured in that cycle), as `jack_time_to_frames` maps: a
   future time is extrapolated at the cycle's rate (off by the DLL's rate error over the
   distance: under a frame at 100 ms). The old mapping (a client's `jack_time_to_frames` under
   the clients' list lock) was not real-time safe. **A jump of the mapping** (a cycle more than
   1 ms from where the last cycle's clock put it: an xrun resetting the DLL, a server restart,
   freewheeling) is counted (`anton_stats` "rings" "lanes" "samples" "frameJumps") and has the
   engine revise every lane made ahead from its next tick (a marker and the samples again,
   mapped anew): the frames handed out before it are off by the jump. The firmware clock's own
   refinement (API 13: a later, better reading of the micros()-to-CLOCK_MONOTONIC offset moves
   later stamps once, a few us, tens in a VM) is a stated tolerance, no marker.

Also as built:

- **Flags.** Every sample is `ANTON_LANE_AHEAD` (its time was in the future when the library
  took it) or `ANTON_LANE_LIVE` (at or after its time: a script's `pipe.send`, the engine's
  without a horizon, the first sample of a modulation or of a revision, which is the tick's
  after the event, and the first after a stall). `ANTON_LANE_LOST` and `ANTON_LANE_JACK_FRAMES`
  as before.
- **The firmware → host interface.** `hostPipeRecord(bank, slot, name, value, timeUs, kind)`
  (`host/core/runtime.h`; `pipe_recordOut` in luaPipe.cpp, interrupt-safe), apart from
  `hostPipeOut` (the latest-value table and the control port's lane tap, at now). The library's
  record tap gives each record its lane's id, `lane_seq` (its `records` count) and revision
  (one more at each marker, per lane in the library: a new modulation on the same pipe keeps
  the lane's numbering), and AHEAD or LIVE by its time against now. The engine reads
  `hostLaneLookaheadUs()` and `hostLaneReviseGen()` at each tick.
- **The engine** (luaModulation.cpp `publishLanes`): per modulation the last grid time published
  (`publishedUs`), a revision asked for by the main loop (`reviseFromUs`, from the first grid
  time at or after the event), a synced one's line at its last revision. At each tick: the
  revision (a marker when something at or after its time was published, then from there), then
  the grid times up to the tick plus the lookahead (a synced rolling lane not past the
  prediction's hold). Its time from: `max(event's grid time, tick)`; a stall: from the tick.
- **Synced lanes** take their samples from a line (`SyncLine`): the host's anchor
  (`transport_hostAnchor`, as S2's patterns) while it rolls, else the counted pulses as the
  clock's lock has the last one at its tempo; stopped, where it stopped run on at the last
  tempo. The line's key (the anchor's generation, or the follower's epoch) changing is a
  revision from the event's time; a drift of more than 0.5 ms at the furthest sample published
  (a tempo change) one from the tick. The value at now (the table, a parameter target's MIDI,
  `valueAt`) is still the counted pulses' (`transport_beatsAt`), as before: the two agree to
  the clock's own jitter.
- **The lock-free read.** The readers no longer take the lane table's lock: a directory of the
  table's ids, slots and names (a seqlock of atomics per entry, written under the lock) gives
  them; `anton_stats` reads the readers' figures from atomics, never a reader's lock.
  `anton_lane_reader_try_read` try-locks the reader (`ANTON_EBUSY`, no samples, while
  `_rules`, `_horizon` or `_close` of the same reader holds it), allocates nothing, logs
  nothing, sets no error text, calls nothing but `clock_gettime`.
- **Python** (zynlibs/anton/anton.py): `create(lane_lookahead_us=)`, `lane_horizon()`,
  `lane_reader(rules, horizon_us)`, `LaneReader.horizon()`, `LaneReader.try_read()` (for the
  tests: Python is no real-time caller), `LaneSample.rev` and `.flags`, the flag constants;
  the new calls optional (absent in an API 19 library).
- **Tests.** `tests/lane_lookahead_test.py` (ctest, no JACK; the transport and notes through a
  host-I/O port): ahead for each kind with each value its formula at its stamp, revisions on
  `:set{}`, `:stop()`, an envelope's trigger and release, LIVE for `pipe.send`, per-reader
  horizons and the engine's lookahead following them, markers through decimation and not to a
  reader without the lane, a stall longer than the horizon, try_read contended from Python,
  a synced ramp across a tempo change, a relocation, a stop and a start, a note-triggered
  envelope; the reader's rule applied by a test reader. `tests/lane_tryread_test.c` (ctest; TSan
  build): try_read every millisecond from a "process" thread against a thread changing the
  reader's rules and horizon: `ANTON_EBUSY` answers, no error, no allocation inside (an
  interposed malloc counter), the stream's order. `tests/modulation_bench.py --lookahead US`:
  the delivery latency and margin.

### Follow-up (anton-zynthian's review, before the merge as API 20)

- **Decimation across a marker** never above the rule's rate: the first sample after a marker
  at once only when the last one handed out is a period back, else at the grid point at or
  after that (tested: :set{} at 100 Hz, a 50 Hz reader: at most 50 a second, none closer than
  20 ms).
- **The ring's cost of revisions:** at most one revision a lane a tick (the tick takes every
  event since the last together); a revision republishes the window (8 samples at 8 ms, 100
  at 100 ms). Counted: anton_stats "modulation" `revisedRecords`; each lane's `rev` in
  anton_lanes. Tested: four lanes with :set{} 100 times a second at a 100 ms horizon, about
  42000 records a second, read every 20 ms: none lost. The bound: a reader must read at least
  every 8192 / (records a second): ~180 ms there.
- **A MIDI clock stopping without Stop:** lost when no pulse arrived for two pulses plus 10 ms
  (52 ms at 120 BPM, from the pulse's arrival, up to a period after its frame): a marker, no
  samples until pulses come again (`clockLosses`). Tested through a host-I/O port's DIN 1 input
  under ANTON_TRANSPORT_MIDI: the marker 57-58 ms after the last pulse's frame. The host's
  transport (its anchor) has no such detection: a host that stops giving positions leaves the
  prediction to its 250 ms hold.
- **Mixed senders** on one pipe: by publication, not time; logged once per lane.
- **Held records:** lanes x horizon (ms) <= ~4096 a reader (40 lanes at 100 ms).

### Measured (`tests/modulation_bench.py --lookahead`, 5 s windows, the engine's 1 kHz LFO)

The delivery latency: a sample's availability to a reader polled every 0.5 ms (within that)
minus its stamp; "load": presets loaded into a second slot over and over. The host: x86
desktop, no JACK; the VM: Arch test VM `anton-dev` (4 vCPUs, KVM), a dummy jackd at 256 frames,
48 kHz, with `--jack`.

| | horizon | p50 | p99 | max | ahead: margin p50 / p1 / min |
| --- | --- | --- | --- | --- | --- |
| host, idle | 0 | +0.46 ms | +0.75 ms | +1.01 ms | - |
| host, load | 0 | +0.41 ms | +0.93 ms | +1.88 ms | - |
| host, idle | 8 ms | -7.49 ms | -7.19 ms | -7.11 ms | 7.49 / 7.19 / 7.11 ms |
| host, load | 8 ms | -7.58 ms | -3.13 ms | +0.38 ms | 7.58 / 3.13 / -0.38 ms |
| VM + JACK, idle | 0 | +0.32 ms | +0.61 ms | +0.87 ms | - |
| VM + JACK, load | 0 | +0.44 ms | +0.89 ms | +1.56 ms | - |
| VM + JACK, idle | 8 ms | -7.58 ms | -7.28 ms | -7.14 ms | 7.58 / 7.28 / 7.14 ms |
| VM + JACK, load | 8 ms | -7.54 ms | -2.40 ms | +1.23 ms | 7.54 / 2.77 / -0.47 ms |

Without a horizon a sample comes about half a tick after its stamp (the tick's own lateness);
with 8 ms it is there 7.1-7.6 ms before its time, and under load (a preset's load holding the
firmware thread up to 8 ms) at least 2.4-3.1 ms before it for 99%: one sample in 5000 came
0.4-0.5 ms late (a stall over the horizon), 5 in 5000 of the VM's were published LIVE after a
stall. The ring's completeness under load rose from 96.5-96.7% (missed ticks) to 100%: a stall
shorter than the horizon loses no sample. A script's `pipe.send` (LIVE) is unchanged: +0.3 ms
p50, +0.6-0.7 ms p99. (The bench's lane-table rate under load is low in both runs: a slim read
of a new lane's id refreshes the names through `anton_lanes`, which restarts its "timing".)

### Open points (not decided here)

1. **A real-time priority for the firmware thread** (§7.2): the owner's call. With the
   lookahead, a stall shorter than the horizon costs nothing; a longer one (a heavy preset load,
   measured up to 8 ms on a desktop, more on a Pi) leaves a gap a host must hold over.
2. (Done in the follow-up, see below.)
3. (Documented in the follow-up, see below.)
4. **The first sample of a revision is LIVE** (the event's tick, published at its time): the
   event's effect cannot be published before it happens; a renderer sees a revision at most a
   tick (1 ms) plus its read interval after the event.
