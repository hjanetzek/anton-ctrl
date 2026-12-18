# Plan: lane lookahead (samples published ahead of their time, revised when they change)

Status: plan (2026-12-18), approved by the owner; nothing built. WP1 of the LV2 modulation work:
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
