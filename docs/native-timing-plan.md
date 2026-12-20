# Plan: Lua off the timing path

Status: plan (2026-12-20, the owner's request); nothing built. Related: docs/native-sequencer-plan.md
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
