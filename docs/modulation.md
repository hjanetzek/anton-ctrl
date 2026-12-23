# The modulation engine (step 1: native generators)

An Anton extension of the firmware (`firmware-mk1/apps/controller/src/Lua/luaModulation.cpp`;
the units' firmware has no such module): LFOs, envelopes and step sequences computed
natively at a fixed rate, while a preset's Lua only sets them up and changes their
parameters. TODO.md "High-rate modulation without Lua in the hot path", step 1 of the plan
(the next steps are at the end).

## Why

Modulation used to be computed sample by sample in preset Lua: Send LFO's `timer.onTick`
computes the waveform and calls `pipe.send` (and `midi.sendControlChange`), 50 times a second.
That is capped by `timer.setPeriod` (10 ms at the least: 100 Hz), runs on the firmware thread
between paints, MIDI and preset loads, and every sample waits for the main loop: a preset
loaded into another slot (zynthian loading a chain) held a Lua LFO for up to 90-100 ms (measured
below), a jump of a quarter of its range.

## Design

**Rate: 1 kHz, from the MIDI clock's interrupt.** `runMidiClock` (every 250 µs, the
interrupt that already sends the internal clock's pulses and `midi.at`'s held messages) calls
`runMidiClockHook`, the engine's `modulation_tick`. On each millisecond of the grid
(`micros64` rounded down to a multiple of 1000 µs) it computes every running modulation's
value *at that exact time*. A tick the interrupt could not take (the main loop held it) is
skipped and counted (`missed`), not caught up: its value would only be overwritten.

**Phase from time, never accumulated.** A free-running generator's phase is
`anchorPhase + rate × (t − anchorUs)`; the anchor moves only when Lua changes the rate (to
the phase it had then, so nothing jumps), on `start=` and on `trigger()`. A synced one's is
the transport's position in beats divided by the beats a cycle. So when the interrupt runs late
the values are still the waveform's at their stamps; jitter moves when a sample is delivered,
never what it is. `m:valueAt(ms)` evaluates the same pure function at any time.

**Threading.** Two halves, as the MIDI clock has them:

- the interrupt (`modulation_tick`): computes, then drives what is safe from an interrupt: a
  parameter's MIDI message (`MidiOutput::sendNow`, as `midi.at` does; the DIN line takes a
  whole message or none of it), a pipe's sample out to the host (`pipe_sampleOut` →
  `hostPipeOut`, ANTON_HOST only). It reads what the main loop writes with interrupts masked,
  allocates nothing, calls no Lua, touches no display.
- the main loop (`modulation_run`, from `Controller::runScheduled` every millisecond): reads
  each parameter target's stored value (the base it modulates around) from the map, hands a
  pipe's latest sample to the firmware's own subscribers (`pipe_sampleLocal`: Lua
  subscriptions and performances' dataPipe references, at most 100 a second, since their
  functions are Lua) and calls the Lua callback targets at their low rate.

On the host the "interrupts" are cooperative (host/bsp/hostcore.cpp): they ran between main
loop tasks, inside `delay()` and at the display's preempt points. Preempt points were added so
that Lua no longer holds them up, as it cannot on the unit: the Lua count hook (every 1000 VM
instructions; `host/bsp/hostluawatch.cpp`, now set on every state, the watchdog on or off) and,
under ANTON_HOST, every 32 of Lua's collector steps, its sweeps (every 64 objects) and its
lexer (every 64 tokens; `firmware-mk1/lib/lua/lgc.c`, `llex.c`), each looking at the clock and
running the due timers at most every 250 µs (`hostPreemptPointLua`; the display's points every
50 µs: interleaving a script with the timers that often slowed it, under TSan past the
watchdog's 250 ms for Euclidean's `onReady`). A preset's main chunk, a slow callback, a closing
state's sweep and a long script's parse let the MIDI interrupt, the clock and the engine in.
The watchdog is unchanged, but for its clock: what the interrupts take at these preempt points
is not charged to the script's budget (`hostPreemptedUs`).

**Contexts.** A modulation belongs to the preset context whose script made it: its pipes are
that context's (the lane's slot), its MIDI is sent with the context's owner tag (`MidiOwnerScope`:
the library sends it out of that source's JACK client only), its callbacks run in that state. A
suspended context's modulations are kept but not sampled. They end with the context
(`modulation_reset`, beside `pipe_reset`: a reload, a switch, an unload, a state restore, an
eviction). Fixed tables: 64 modulations for all contexts, 16 a context, 4 targets each; a table
shape's or a sequence's points (up to 256) are allocated when Lua sets them.

**Not in the electra-state.** Modulations are made by the preset's script at its load (its main
chunk or `onReady`) from its own values; a restored state reloads the preset, which makes them
again. The state keeps the values they read (rate knobs and so on), not the modulations.

**The transport.** Each context's transport follower (`TransportState.position`,
`src/Lua/luaTransport.cpp`) counts the clock arriving from the context's clock source: Start (0),
Continue, Stop, Song Position (6 pulses a sixteenth), Clock (24 a quarter note while rolling).
The library's JACK transport follower feeds the same messages (its frame-accurate clock, and
its tempo for the pulse length), as does MIDI clock on a port. The position at time `t` is the
pulses counted plus the time since the last at the clock's tempo, at most one pulse on (a clock
that stops holds there). A pulse's time is when it arrived (the MIDI interrupt read it, or the
JACK frame the library delivers it for), not when the main loop took it in; the first Clock after
Start (Continue) is the downbeat (the Song Position) itself, and until it comes the position holds
there (before S1 the downbeat counted as pulse 1: synced modulations ran a pulse early). Every
Start, Continue, Stop and Song Position counts an epoch (the note patterns start over from the new
position: docs/patterns.md). A synced modulation is phase-locked to the counted pulses, so a tempo
change keeps it on the beat (a tempo × time integration would drift). While the transport is
stopped a synced modulation runs on from where it stopped at the last tempo (120 BPM before any
clock), and jumps to the position at the next Start, Continue or Song Position.

**Targets.**

- `{pipe = "name"}`: a pipe of the context (as `pipe.acquire`): every sample (1 kHz) to the
  host's lanes (anton_lanes, anton_read_lanes; `lane_rate` still throttles what the table
  publishes, 1-2000 a second, default 200), the firmware's own subscribers at most 100 a second.
  zynthian's lane bindings see it as any lane, with no change on its side. The modulation
  declares its output's range on the pipe (`pipe_declareRange`, at its making and on each
  `set`): the generator's range (an LFO's or an envelope's by `bipolar`, the steps' 0..1 when
  their values are) through `offset + depth`, as `0..1` or `-1..1` where it stays within them,
  none where it does not. anton_lanes reports it as the lane's `range` (and `declared`) from
  the start, before any sample, and `lanes list` on the control port; without a declaration
  the range is what has been seen.
- `{output = N [, name = "..."]}` (N 1-4): the preset's output N, in anton.lv2 its CV output
  `lane_N` and control output `lane_N_value` (docs/lv2-plugin-plan.md §12). A pipe target on the
  pipe `outN` whose values are in the output's range: outputs 1-2 bipolar, 3-4 unipolar, the
  generator taking the output's polarity (`bipolar` as the output's), then `offset + depth`,
  held to the range (steps' values as they are); the range declared is the output's; `name`
  (default the kind: `LFO`, `Envelope`, `Steps`) is the pipe's label (`pipe_declareLabel`,
  anton_lanes `label`). Only where the slot has a host-I/O port when the modulation is made
  (anton.lv2; `pipe_outputsAvailable`, the library's `hostSlotHasOutputs`); elsewhere inert:
  no `outN` pipe, nothing for any reader; a modulation with no `{pipe = ...}` target of its own
  then gets one ordinary pipe target named after its first output's name (its own values and
  range), so its signal is still a lane.
- `{control = id [, value = "value"]}` or `{device = d, type = PT_*, number = n}`: a preset
  parameter's MIDI out, as `parameterMap.modulate` (the mk2's: "the modulated value is sent, but
  it is not saved in the Parameter Map or processed by Lua callbacks or value formatters"):
  `base + value × (max − min)` with the parameter's stored value as the base (`mode = "set"`:
  `min + value × (max − min)`), rounded and held to the range. CC 7 and 14 bit, NRPN, RPN, pitch
  bend and aftertouch (the rest have no continuous value, SysEx would run Lua template functions
  in the interrupt). Coalesced: sent only when the MIDI value changed and at most `rate` times
  a second (default 200 on the host, where it goes to JACK; 100 on the unit, where the DIN ports
  share 31,250 baud; up to 1000): what changes inside the interval waits for its end and only
  the latest goes. No value events (the base is what the screen and zynthian show).
- `{fn = function(value, time) ... end, rate = 20}`: a Lua function at a low rate (0.1-100 a
  second, default 20), from the main loop, with the latest sample and its time on the
  `schedule.now()` clock; under the watchdog like every call into Lua.

**Lane lookahead** (API 20; `include/anton.h` "Lane lookahead", `docs/lane-lookahead-plan.md`).
While a lane reader of the library asks for a horizon (`anton_options.lane_lookahead_us` for the
default reader, `anton_lane_horizon`, `anton_lane_reader_horizon`), the engine publishes each pipe
target's samples ahead of their time: at each tick the grid times up to the tick plus the largest
open horizon (at most 100 ms) not published yet go to the lanes' ring (`pipe_recordOut` →
`hostPipeRecord`, the library's record tap), each the generator's value at that time (`evaluate`
with the time; a synced one's from the transport's predicted position: the host's anchor, S2, at
most 250 ms past it, or the MIDI clock's lock, at most six pulses past the last). The
latest-value table, the control port's lane tap and the firmware's own subscribers keep the
value at the tick (`pipe_sampleOut`). An event that changes what was published is a
**revision**: `:set{}`, `:trigger()`, `:release()`, a note's trigger or release (the main loop
asks for one from the next grid time, `askRevision`; the interrupt does it at its next tick),
`:stop()` and `stopAll` (a marker, nothing after it), a suspended context (the same at its
tick), for a synced one the transport's start, stop, continue or relocation (from its time) and
a tempo change or drift moving the prediction by more than 0.5 ms at the furthest sample
published (from the tick), the library's request after a jump of its JACK frame mapping (every
lane, from the tick). A revision is a marker (`ANTON_LANE_MARKER`, the lane's revision one
higher, from its time) and the samples again from there, in that order on one ring. A stall
longer than the horizon leaves the times it passed unpublished (as missed ticks always did);
the next tick publishes from itself to its horizon at once. At most one revision a lane a tick
(it republishes the whole window: 100 samples at 100 ms; `revisedRecords`). A synced lane on a
MIDI clock that stops without a Stop (no pulse for two pulses plus 10 ms) gets a marker and no
samples until the pulses come again (`clockLosses`). A pipe with a modulation should not also get
`pipe.send` (the records mix by publication; the library logs it once). Without a horizon the samples go at
their tick (`ANTON_LANE_LIVE`), as before. The firmware's own counts: `modulation.stats()` and
anton_stats "modulation" `ahead` (samples made ahead), `revisions` (markers), `lookaheadUs`.

**Parameter targets in frames** (API 21; docs/native-timing-plan.md T2, `include/anton.h` "MIDI
in frames"). Where the context has a timed output (its source's JACK client or host-I/O port:
`midiAheadHorizonUs`, the MIDI horizon, by default the output's period and 2 ms,
`anton_options.midi_horizon_us`), a parameter target's messages are not sent at the tick any
more: at each tick the grid times up to the tick plus the horizon not made yet are evaluated
(`driveAhead`, the same `evaluate` with the time), coalesced as before (only a changed MIDI
value, at most one group per `rate` interval, on the stamps), and each group goes to the host
stamped with its grid time (`midiAheadSend`; a 14-bit pair, an NRPN or RPN as messages of one
stamp: one frame). The source's audio thread keeps them apart from the patterns' notes (they
need not come in time order), in its own time-ordered staging, and places each at the frame of
its time plus the period (host/linux/midicycle.cpp). Each target has a key (its modulation's
slot and the target's index) with a revision number on the host (`hostMidiAheadRevise`): an
event that changes the curve (the events of the lane lookahead above, and the parameter's stored
value moved, which the lanes do not depend on) revises it from its time, and the audio thread
drops a message of an older revision whose time is at or after that revision's start before it
places it (`aheadDropped`), lock-free; the new messages follow, the coalescing going on from the
last message the revision kept. `:stop`, `stopAll`, a suspended context and the end void what
is still ahead the same way. A stall of the firmware thread shorter than the horizon and a
period moves no message. Without a timed output (ALSA, the unit) the messages go at the tick, as
before. anton_stats "modulation" `aheadSent`, `aheadRevisions`; a source's `aheadPlaced`,
`aheadLate`, `aheadDropped`.

**Envelopes from notes.** `note = true` (or a note number, `channel` 1-16) triggers an envelope
from the context's MIDI in (`modulation_onMidi`, from `schedule_onMidiMessage` for the contexts the
message reaches): a note on starts the attack from where the level is (velocity scaling the peak
as asked), the note off of the note that last triggered it starts the release; a Note On of
velocity 0 is a note off. Each envelope keeps the note numbers held that match its filter (a bit
each: a number held on two channels counts once). With `legato = true` a note on while another is
held does not start a new attack (the envelope goes on in its attack, decay or sustain, at the
first note's velocity) and only the last held note's note off releases it; a note after all were
let go, or after `:release()`, starts it again. `legato` can be changed with `set` while notes are
held (they are kept either way). `:trigger()` and `:release()` ignore the notes. All Notes Off, All Sound
Off and the mode messages (CC 120, 123-127) on the envelope's channel let its held notes go and
release it. With note ids (the host's, API 23, docs/note-ids-plan.md N2) an
envelope keeps the id of the note that triggered it last (`Modulation::heldNoteId`): without
legato only that note's off releases it, not another note of its number (another source's on one
chain, or an overlapping note of the same key, whose off by FIFO is the older note's). Legato's
held numbers stay one bit each.

**Note patterns** (S1, docs/patterns.md): `modulation.pattern` and the generators `euclid`,
`random`, `arp`: step sequences of notes the same interrupt plays, phase-locked to the
transport, with every note's off guaranteed.

**Expression targets** (API 22, docs/mpe-plan.md A6): `{ expression = "pitch" | "pressure" |
"timbre" }` (`TargetKind::expression`): at each tick the modulation's value as that expression
(pitch: `(offset + depth * g) * range` semitones, `g` -1..1; pressure and timbre: `offset +
depth * g`, `g` 0..1, held to 0..1) to every note the context sounds
(`modulationSendExpressionAll`: the host's `hostNoteExpressionAll`, which knows the context's
sounding notes by their ids, its patterns' and its script's alike), when it moved (a step of
1/254, 0.005 semitone) and the target's interval has passed (`rate`, as a parameter's), and at
once when a note came (`modulationNotesOut`). Sent at the tick, not made ahead: a note's
expression is per note, the made-ahead revisions are per target (open: making it ahead with
the notes' own times). Where they arrive depends on the output's encoding: plain MIDI only the
pressure (poly pressure), MPE (API 24) all three as each note's member channel's bend, pressure
and CC 74 (Expressive Steps' timbre LFO: one CC 74 per sounding note's channel, a value its
channel has already not sent again).

**Paint purity.** Every call with a side effect (`modulation.lfo`, `envelope`, `steps`,
`stopAll`, `m:set`, `stop`, `trigger`, `release`) checks `LUA_PAINT_PURITY`; `value`,
`valueAt`, `get`, `isRunning`, `position`, `stats` are pure.

## The Lua API

LUA-API.md "Anton extensions" has the reference. In short:

```lua
if modulation then                     -- an Anton extension: nil on the units
    lfo = modulation.lfo{ shape = "sine", rate = 2, depth = 0.5, bipolar = false,
                          target = { { pipe = "cutoff" }, { control = 3, rate = 100 } } }
    lfo:set{ sync = "1/8" }            -- phase-locked to the transport from now
    env = modulation.envelope{ attack = 0.005, decay = 0.2, sustain = 0.6, release = 0.5,
                               note = true, target = { control = 4 } }
    seq = modulation.steps{ values = { 0, 0.25, 1, 0.5 }, sync = "1/16", glide = 0.2,
                            target = { pipe = "seq" } }
end
```

## Measured

`tests/modulation_bench.py --jack` (x86 desktop, plain build, 5 s windows, `lane_rate` 2000 so
the lane table does not throttle): the lane's timing is the library's tap (anton_lanes
"timing": when each sample arrived, before the throttle), the CC is the 14-bit CC 1 on the
source's `midi_out`, recorded with JACK frame times by `build/jacktest`. "load": another preset
(Euclidean, CARTESIAN, the engine fixture in turn) loaded into a second slot over and over;
"screen": the firmware's screen switched between the LFO's source and Euclidean every 100 ms.

| | lane rate | lane interval sd / max | largest lane step | CC rate | CC interval sd / p99 / max | CC step mean / max (of 16383) |
| --- | --- | --- | --- | --- | --- | --- |
| Send LFO (Lua, 20 ms), idle | 50/s | 0.07 / 20.2 ms | 0.092 | 50/s | 0.40 / 21.0 / 21.1 ms | 475 / 757 |
| Send LFO, load | 50/s | 20.2 / 100.9 ms | 0.367 | 50/s | 17.8 / 86.0 / 98.9 ms | 592 / 3003 |
| Send LFO, screen | 50/s | 0.30 / 22.5 ms | 0.092 | 50/s | 0.46 / 21.0 / 22.0 ms | 489 / 757 |
| Lua LFO (10 ms, phase from the clock), idle | 100/s | 0.02 / 10.2 ms | 0.031 | 100/s | 0.47 / 10.8 / 11.0 ms | 327 / 515 |
| Lua LFO, load | 100/s | 15.3 / 91.7 ms | 0.270 | 78/s | 14.6 / 84.3 / 91.9 ms | 420 / 4422 |
| Lua LFO, screen | 100/s | 0.18 / 12.0 ms | 0.036 | 100/s | 0.53 / 10.9 / 12.6 ms | 328 / 594 |
| engine (1 kHz), idle | 1000/s | 0.02 / 1.6 ms | 0.003 | 200/s | 0.41 / 5.5 / 6.2 ms | 164 / 258 |
| engine, load | 967/s | 0.43 / 8.4 ms | 0.025 | 197/s | 0.98 / 10.3 / 13.7 ms | 166 / 455 |
| engine, screen | 1000/s | 0.05 / 1.5 ms | 0.003 | 200/s | 0.42 / 5.5 / 6.0 ms | 164 / 258 |

The baseline (the commit before the engine, `tests/modulation_bench.py` there) measured the same
for the two Lua LFOs: gaps up to 77-89 ms during loads. The engine's lane samples carry their
exact grid times (stamp sd 0.00 ms idle); during loads the skipped ticks show as longer stamps
(97% of the samples still came). The CC's rate is its output cap (200/s); its step is the sine's
change in 5 ms. During loads the Lua LFO also sent fewer CCs than lane samples (78/s against
100/s). What still holds the firmware thread during a load (up to
8 ms for CARTESIAN on this machine) is C++ (the preset parse and teardown), not Lua.

## Tests

- `tests/modulation.sim` (tests/run.sh): the module, every LFO shape against its formula at given
  times and at the samples' own stamps, the random shapes (seeded, held, smooth meeting the next),
  a table shape, steps with glide, the random shape with glide, an envelope (ADSR, release
  from where it was, AD, velocity, a velocity amount), envelopes from notes legato or not
  (overlapping notes, `set{legato = true}`, a Note On of velocity 0, the channel filter), the
  ranges declared on the pipes, `set` without a jump, the errors and limits; sync to MIDI clock (Start, 48 clocks at two
  tempos: still on the beat, Song Position, Stop running on at the tempo); a parameter's MIDI out
  (50 a second at most, nothing when unchanged, around the base, 14 bit and NRPN whole, by
  message); a callback at its rate; a pipe's samples to the host and to a subscriber; two contexts
  with their own, a reload ending the foreground's only, a suspended context not sampled.
- `tests/modulation_test.py` (the library; `--jack`; ASan, TSan): two sources' lanes at 1 kHz
  with their slots and published at a higher `lane_rate`; teardown by state restore, unload and
  reload; paint purity warned and refused; the watchdog cutting a callback that never returns
  while the engine samples on; with JACK, the MIDI out on its source's client only and at most at
  its rate, a synced square on the master's beats across a tempo change (within 1.5 ms), an
  envelope from notes.
- `tests/modulation_bench.py`: the numbers above; `--lookahead US` adds the delivery latency
  (a sample's availability to a reader of that horizon against its stamp; the margin of those made
  ahead).
- `tests/timing_rt_test.c` (ctest; a host-I/O port, no JACK) and `tests/timing_test.py --jack`
  (the test VM): a square's CC edges on their 50 ms grid within 0.1 ms idle, during other presets'
  loads and across revisions, the 14-bit pairs at one frame; docs/native-timing-plan.md "As
  built".
- `tests/lane_lookahead_test.py` (ctest; no JACK: the transport and the notes through a host-I/O
  port) and `tests/lane_tryread_test.c` (ctest): the lane lookahead, see `docs/lane-lookahead-plan.md`
  "As built".

## Next steps

1. **Timestamped lanes**: the library's lanes carry each sample's time (the engine's stamps)
   and every sample, not the latest, so zynthian can place them in its own time base.
2. **Sample-accurate 14-bit MIDI out from the JACK callback**: a parameter target rendered into
   the source's JACK MIDI port at the frame of each sample's time, 14 bit where the parameter has
   it. Done differently (API 21, "Parameter targets in frames" above): made ahead on the firmware
   thread to the MIDI horizon, stamped, placed at the frames by the audio thread (which computes
   nothing of the curve).
3. **zynthian applying with ramps**: its modulation manager interpolating between timestamped
   samples per target (LV2 control ports per block) instead of stepping at its 100 Hz tick.
