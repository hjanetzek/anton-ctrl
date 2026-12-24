# Plan: Lua off the timing path

Status: plan (2026-12-20, the owner's request); T0, T1, T2 built (2026-12-23, API 21, branch
wip/native-timing: "As built" below), T3, T4 open. Related: docs/native-sequencer-plan.md
§3 (S2, its open items), docs/lane-lookahead-plan.md (API 20), docs/modulation.md, LUA-API.md
(`midi.at`, `schedule`).

## 1. Goal

**No Lua call decides when a MIDI message leaves, and the audio thread never runs or waits for
Lua.** Lua stays for the UI, logic and configuration; what is time-critical is native, made ahead
or computed inside the audio cycle, and placed at its frame.

## 2. Where it stands

The audio thread is already Lua-free: the JACK clients' `process()` (host/linux/jackmidi.cpp) and
the LV2 plugin's `run()` (`anton_hostio_cycle`) both only call `MidiCycle::cycle`
(host/linux/midicycle.h), which exchanges lock-free single-producer rings: no lock, no allocation.
Lua runs on the firmware thread only (SCHED_OTHER). What its scheduling still decides:

| Output | Made by | Timing today |
| --- | --- | --- |
| Pattern steps (S1/S2) | native, ahead, in transport frames | exact, latency 0 |
| Modulation lanes (API 20) | native, ahead, revised | exact |
| Modulation MIDI targets (`parameter`, `control`: CC/NRPN) | native, at the 1 kHz tick on the firmware thread | firmware-thread jitter plus up to a period |
| `midi.at(time)` (the mk2's) | held as bytes, sent by the firmware's output timer at its time | firmware-thread jitter plus up to a period |
| `schedule.after`/`every`, `timer.onTick` sends | Lua at its time | Lua's lateness (`worstOverrun`) plus the above |
| `midi.on*` → `midi.send*` (transforms, mappings) | delivery thread → Lua → ring | one period at least, plus jitter |
| Lua `pipe.send`, `:trigger()` from Lua | Lua | LIVE (API 20) |

Jitter: ~1-2 ms idle, more under load (a repaint, another preset's load).

## 3. Work packages

### T0. Guard the rule (small)
- A thread marker for the real-time threads (`MidiCycle::cycle`'s callers set it); `ctx(L)` and the
  library's firmware entry points assert it is not set (debug builds and CI), so any future path
  that runs Lua in the audio thread aborts in the tests.
- `MidiCycle::cycle` under the allocation and lock counters of `lane_tryread_test` (glibc; skipped
  on musl, as there) in a JACK test, idle and during a load.

### T1. `midi.at` in frames
- A held message keeps its time in µs (the `schedule.now()` time, its fraction kept). The firmware
  thread moves each held message into the timed output ring once its time is within the **horizon**
  (one period + 2 ms; the same horizon option as the lanes, or a MIDI one beside it), stamped; the
  audio thread places it at its frame (as S2 places stamped messages; late ones at frame 0,
  counted).
- Not yet in the ring: cancellable as today (`midi.at` semantics unchanged: a preset suspended or
  reset drops them and sends note-offs). In the ring: committed; the note-off tracking covers
  them (a suspended preset's notes in the ring get their note-offs placed after them).
- The unit's own ports (the standalone's DIN/USB) keep the output timer.
- Optional, an Anton extension: `midi.at{ beat = b }`, held on the transport's position and
  placed as pattern steps are (a relocation or a stop drops a note on, plays offs), for scripts
  that sequence by hand.

### T2. Modulation MIDI targets in frames (S2's open item)
- The engine's CC/NRPN targets are functions of time like the lanes: made ahead to the horizon,
  stamped, placed at frames; a revision (API 20's events) drops the ring's not-yet-placed
  messages of that target from its time (the audio thread checks a per-target revision before
  placing) and the new ones follow.
- Coalesced per target per period (one CC per period per parameter at most, or per n frames for
  smoother curves at large periods); 14-bit pairs and NRPN as whole groups at one frame.

### T3. `schedule` ahead (opt-in)
- `schedule.after(ms, fn, ...)`/`every` with an option `{ ahead = true }`: `fn` runs up to the
  horizon **before** its due time, and everything it sends is stamped with the due time (an
  implicit `midi.at(due)`), so it lands at its frame. `every` re-arms from the due time when
  ahead (no drift; the mk2's re-arm from when it ran stays the default).
- Opt-in because a function run early sees the state of then (values, held notes); documented
  in LUA-API.md "Anton extensions". `timer.onTick` stays as it is (the mk2's).

### T4. Native MIDI transforms inside the cycle
For presets that transform input (the last row of §2): a small native processor per source,
**configured by Lua, run by the audio thread** in `MidiCycle::cycle` on input before it is handed
to the firmware, its output placed in the same cycle at the input's frame (latency 0).
- Stages (fixed set, fixed size): filter (port, channel, type, note/value range), channel map,
  transpose and scale quantize, velocity curve, CC remap and scale, split by note, chord (up to
  4 notes); an arpeggiator through the pattern engine (it is already a pattern generator,
  `arp`), fed the held notes.
- Configuration: Lua builds a description (`midi.transform{...}`, an Anton extension); the firmware
  thread compiles it into a fixed table and publishes it with one atomic pointer swap; the old
  table comes back through a ring for freeing (no allocation or free on the audio thread).
- Lua still sees the input (before or after the transform, chosen) for its UI, off the timing path.
- Note tracking: a changed transform releases the notes the old one turned on (as patterns do).
- Per-voice/MPE modulation is out of scope (zynthian's zynmod does it in its own cycle).

### T5. Measurements
`tests/pattern_test.py --jack`'s note-timing method for each: `midi.at` (onset vs its time),
modulation CCs (vs the engine's curve), `schedule` ahead, transforms (output frame minus input
frame: 0); idle and during another preset's load; the Arch VM with jackd2, then pipewire.

## 4. Order and owners
T0 first (it protects the rest), then T1 and T2 (S2's open items; anton-ctrl), T5 with each, then
T3, then T4 (the largest; worth it if transforming presets matter to the owner). Each package is an
API addition (stats counters at least) at its merge; LUA-API.md documents the Lua side.

## 5. Open points
1. One horizon for lanes and MIDI, or separate ones (a MIDI horizon only needs a period + jitter,
   lanes may want more for a slow reader).
2. `midi.at{beat}` (T1) and T3 overlap with S1 patterns: keep both, or point scripts at patterns?
3. T4's stage set: which transforms existing presets do in Lua today (a survey of data/'s
   scripts, kept local) decides the first set.
4. Whether the firmware thread gets a low real-time priority anyway (the owner's call): with T1-T4
   its jitter no longer reaches the output, which is the reason not to.

## 6. As built (T0-T2, API 21; 2026-12-23)

**T0, the guard.** `hostRealtimeThread` (host/bsp/hostapi.h, a thread_local): set by JACK's
`process()` (jackmidi.cpp: the process thread is real time for good) and for the duration of
`HostIo::cycle` (`HostRealtimeScope`: an LV2 `run()`'s thread may do other things between
cycles). With `ANTON_RT_GUARD` (CMake `RT_GUARD`, on in every build type but Release and
MinSizeRel, so in the default RelWithDebInfo and CI's builds) `ctx(L)` (luaContext.h: every Lua C
function that touches its preset) and the library's `submit()` (every call that waits for the
firmware thread) abort with a message on such a thread; anton_stats `"rtGuard"` says whether it
is built in. The cycle itself is checked by `tests/timing_rt_test.c` (ctest; CI arch and
alpine): a process thread drives a host-I/O port's `anton_hostio_cycle` (the same
`MidiCycle::cycle` as a JACK client's) every 256 frames, with malloc, calloc, realloc, the
aligned allocators, `pthread_mutex_lock`, the rwlocks, `pthread_cond_wait` and `sem_wait`
interposed and counted while inside (glibc only, not under a sanitizer, as
`lane_tryread_test`), idle, during other presets' loads into another slot, with midi.at and
modulations running and revised: 0 allocations, 0 locks.

**The horizon (open point 1): a MIDI horizon of its own, beside the lanes'.** `anton_options
.midi_horizon_us` (API 21): 0 (the default) is per source the output's period and 2 ms (its
JACK client's or host-I/O port's, `hostMidiTimedPeriodUs`), -1 turns it off (the output timer, API
20's timing), 1000-100000 sets it. Not `lane_lookahead_us`: that one serves the slowest lane
reader (up to 100 ms), is 0 (off) by default and is one for the process, while a MIDI message
handed over is committed (a midi.at note cannot be called back once in the ring), so its horizon
should be as short as the period allows, and per source.

**The output side** (host/linux/midicycle.cpp). A third ring per output, `aheadRings`, for the
messages made ahead (`hostMidiOutputAhead`: the sink's message carries its target's key and
revision, `midiAheadWord`); they need not come in time order (a revision goes back in time,
targets interleave), so the audio thread drains the ring into a fixed staging of its own (512
messages per output, time-ordered by insertion, stable for equal times) and merges its head with
the untimed ring's and the patterns' timed ring's by frame. A message stamped T goes at the frame
of T + the period (the latency every firmware message has), one after its cycle at frame 0
(`aheadLate`). Before staging and again before placing, `hostMidiAheadDropped(key, rev, time)`:
per key (1-256: a modulation's slot x 4 + its target; 0 midi.at's, never revised) a revision
number and, for the last 16 revisions, the time each voided from (host/bsp/hostmidi.cpp, atomics,
one writer); a message of revision r is void when a later one exists and its time is at or after
revision r + 1's start (16 or more revisions on: void anyway), counted in `aheadDropped`.

**T1, midi.at** (firmware-mk1/src/Lua/luaMidi.cpp). `midi.at(time)` keeps the time in us too
(`midiHoldUntilUs`: schedule.now()'s ms on the us clock, the fraction kept); the held list is
ordered by it. `midi_sendDue` (the output timer, every 250 us) hands each held message whose
time is within its context's horizon (`midiAheadHorizonUs(tag)`) to `midiAheadSend`, stamped
with its time, on every interface its send named; what no timed output takes stays held for the
timer, as before. Held, the mk2's semantics are kept (`midi_resetPending` drops it, its note offs
go); handed over it is committed, and a preset's end sends its note offs (`resetPending`'s and
`releaseSounding`'s) stamped at the latest time that context handed over (`lastAheadUs`) when that
is still ahead, so they land after its notes (same frame at worst, after them). `getPending()`
counts what is still held. The unit (no hooks) and ALSA keep the timer. anton_stats "midiAt".
`midi.at{beat=}` was not built.

**T2, parameter targets** (luaModulation.cpp `driveAhead`, docs/modulation.md "Parameter
targets in frames"). With a horizon for the context, at each tick the grid times up to the tick
plus the horizon not made yet are evaluated, coalesced as before (only a changed MIDI value; at
most one group per the target's `rate` interval, on the stamps: the "per target per period"
coalescing became per target per output interval, default 5 ms, so a large period does not make
the curve coarser), and each group's messages go stamped with the grid time (a 14-bit pair, an
NRPN or RPN: one stamp, one frame). Revisions: `askRevision`'s events (`:set`, triggers,
releases, notes), the parameter's stored value moved (the base), a synced one's transport key
changing (start, stop, relocation: from its time), the host's revise-all; `:stop`, `stopAll`,
suspension and the end void what is ahead. After a revision the coalescing goes on from the last
send the revision kept (the last 8 kept per target). anton_stats "modulation" `aheadSent`,
`aheadRevisions`; `modulation.stats()` the same. API 26: the `{expression = kind}` targets the same way,
mono (each value to the notes sounding at its time) and per note (each voice under its own key),
never before a note's on (docs/modulation.md "Expression targets", "Per-note modulation").

**T5, measured** (the Arch VM, jackd2's dummy driver, 256 frames at 48 kHz, 4 vCPUs on a
busy host, `tools/vm-test.sh --data timing`; `tests/timing_test.py --jack --compare`, pattern_test's
method: build/jacktest reads the source's midi_out, each onset against its scheduled time's grid,
its phase and step fitted, so the constant latency of a period is left out. Each onset is taken at
its frame's time by the server's clock (`jacktest --times`, `jack_frames_to_time`: the mapping a
client placing by time uses), not at frame / rate: a busy VM's dummy driver ran its frames up to
0.4% off CLOCK_MONOTONIC in one run, which moved perfectly placed onsets by up to 4.6 ms against a
nominal-rate grid. Loads: data/'s presets and the fixtures loaded into another slot over and over,
the firmware thread held up to 29 ms by one):

| | midi.at, idle | midi.at, loads | CC square edges, idle | CC square edges, loads |
| --- | --- | --- | --- | --- |
| API 21 (horizon: period + 2 ms) | 0.015 ms (239 notes) | 0.017 ms (320) | 0.012 ms (59) | 0.013 ms (79) |
| output timer (`midi_horizon_us = -1`) | 0.848 ms, 182 of 239 over 0.1 ms | 1.296 ms (p99 0.904) | 0.602 ms | 0.556 ms |

(largest offset from the grid; a frame is 0.021 ms; none missing; `aheadLate` 8 of 11660 messages,
half a frame or more after their cycle.) Through a host-I/O port (`build/timing_rt_test`, the same
VM): midi.at within 0.006 ms idle and 0.016 ms during 93 loads, the square's edges within 0.012 /
0.008 ms and across 20 revisions 0.012 ms, the 14-bit pairs all at one frame, no allocation and no
lock in 2400 cycles; on the host (x86 desktop, data/'s presets loading): the output timer's 0.9 ms
idle and 5.6 ms (midi.at) / 7.4 ms (CC) during loads against 0.02 ms with the horizon. pattern_test
--jack, modulation_test --jack, anton_test --jack and jack_test pass in the same VM. On CI's
runners a load holds the firmware thread past the horizon and a period now and then (notes and
edges late or skipped); the tests say so (the longest load block, the process thread's or the
server's missed cycles) and then check most of the grid only.

**Open.** pipewire's figures (only jackd2 measured); T3 (`schedule` ahead), T4 (transforms in
the cycle); `midi.at{beat=}` (skipped: S1 patterns cover sequencing by the beat). A stall of the
firmware thread longer than the horizon and a period still makes a message late (at frame 0,
counted): the horizon is short by choice.
