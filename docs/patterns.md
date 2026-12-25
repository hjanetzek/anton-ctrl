# Note patterns in the engine (S1)

An Anton extension of the firmware's `modulation` module
(`firmware-mk1/apps/controller/src/Lua/luaPattern.cpp`): step sequences of notes played by the
modulation engine from its interrupt, phase-locked to the transport the preset follows, with no
Lua per step. A preset's script makes its patterns and changes them when a control changes; the
engine decides every step (probability, ratchets, micro timing, swing, ties) and sends the notes
at their times. Plan: `docs/native-sequencer-plan.md` §2 and §7 (S1); the engine itself:
`docs/modulation.md`; the reference: LUA-API.md "Anton extensions".

```lua
if modulation and modulation.pattern then       -- an Anton extension: nil on the units
    local p = modulation.pattern{
        steps = { 36, false, { note = 38, velocity = 90, probability = 0.5 }, 42 },
        division = "1/16", swing = 0.2, device = 1,
        onStep = function(step, bar) ... end,   -- the main loop, at most once a step
    }
    p:set{ step = 2, note = 40, ratchet = 3 }   -- one step
    p:set{ transpose = 12, division = "1/8T" }  -- the pattern
    p:fill(modulation.euclid{ hits = 5, steps = 16, rotate = 2 })
    p:stop()  p:start()  p:position()  p:remove()
end
```

## The pattern

`modulation.pattern{...}` makes one (16 a preset, 64 for every preset together). Options, each
also for `p:set{...}`:

| Option | | Default |
| --- | --- | --- |
| `steps` | a count (1-64: the pattern's length), or the steps themselves (a list, its length the pattern's) | 16, rests |
| `notes` | sparse: `{ {step = 1, note = 36, ...}, ... }` | |
| `division` | a step's length: `"1/1"` .. `"1/64"`, `"1/8T"` (triplet), `"1/4."` (dotted), or beats | `"1/16"` |
| `swing` | every second step later by this part of a step, 0-0.75; or `"50%"` (straight) .. `"87.5%"`, as drum machines give it (`"75%"` is 0.5) | 0 |
| `channel` | 1-16 | the device's, else 1 |
| `device` | the preset's device: its port and interfaces (and its channel unless `channel`) | all interfaces, port 1 |
| `target` | `{device = id}` or `{port = PORT_1 \| PORT_2 [, interface = MIDI_IO \| USB_DEV \| USB_HOST]}` | |
| `transpose`, `octave` | added to every step's note (notes past 0-127 are not played) | 0 |
| `mute` | the steps go on, no notes | `false` |
| `playing` | `false`: made stopped (`p:start()`) | `true` |
| `seed` | probability's draws (the same seed plays the same at the same place) | 1 |
| `note`, `velocity`, `gate` | the steps' defaults (a step table without them) | 60, 100, 0.5 |
| `onStep` | `function(step, bar)` from the main loop, at most once a step while it plays and the transport rolls (`false`: none) | |
| `follow`, `amount` | (API 27) the host's: its notes take their parent's expressions live (`true`, `false` or a list of `"pitch"`, `"pressure"`, `"timbre"`), `amount` (0-1) of them ("Parents" below) | `false`, 1 |
| `rate` | (API 27) free running: steps a second (0.1-100) from its start, not the transport ("Free running" below); `false` the transport | `false` |

A step is a table, a note number (played, the defaults for the rest) or `false` (a rest):

| Field | |  Default |
| --- | --- | --- |
| `note` | 0-127 (giving it makes the step play) | the pattern's `note` |
| `velocity` (`vel`) | 1-127 (0: a rest) | the pattern's |
| `gate` | its note's length, a part of the step (0-1); its ratchets each a part of theirs | the pattern's |
| `probability` (`prob`) | 0-1: whether it plays, drawn for each time it comes round | 1 |
| `ratchet` | 1-4 notes in the step, evenly | 1 |
| `offset` | micro timing: -0.5 .. 0.5 of a step | 0 |
| `tie` | its note holds to the next step's onset; when that step plays the same note (once) it goes on through it with no new note on, else it ends just after that step's note on (legato) | `false` |
| `active` | `false`: a rest that keeps its data | `true` (in a table) |
| `parent`, `follow`, `amount` | the host's: the note its notes are made from, and (API 27) whether and how much they follow it ("Parents" below) | the pattern's |

Methods: `set{step = i, ...}` (one step: the fields given change, the rest stay; `note` makes it
play) or `set{...}` (the pattern's options); `fill(list)` (the steps from a list, the length its
length; an empty list makes every step a rest); `clear()`; `start()`; `stop()`; `remove()` (ends
it; `modulation.stopAll()` removes the preset's patterns with its modulations); `isPlaying()`;
`position()` (the step the transport is at, 1-based, the bar, the beats); `get()` (the options,
`sounding`, `data` = the steps) or `get(i)` (step i); `render(from, count [, bpm])` (the events
steps `from` .. `from + count - 1` would make, steps counted from the transport's beat 0, on a
transport from beat 0 at `bpm`: `{beat, note, velocity (0: off), step}` in time order: the tests'
window on the step logic). Bad options raise ("failed: ..."); a removed pattern answers `false`
or `nil`.

## The generators

They return a list of steps for `fill` (or `steps =`); a preset fills again when a control
changes.

- `modulation.euclid{hits, steps (16), rotate (0), note, velocity, gate}`: Bjorklund's even
  spread (Toussaint's patterns: E(3, 8) is `x..x..x.`, E(5, 8) `x.xx.xx.`), rotated right by
  `rotate` steps; rests are `false`, hits tables (with the fields given).
- `modulation.random{steps (16), density (0.5), seed (1), notes | note, velocity (n or {lo, hi}),
  gate}`: each step a hit with probability `density`, its note one of `notes`, all from the seed.
- `modulation.arp{mode, octaves (1-4), gate (0.5), velocity, seed, channel, notes, follow
  (true), amount (1)}`: over the notes held on the preset's input (each number once; `notes =
  {...}` instead; on the host each step's `parent` the held note's id and, API 27, its `follow`
  and `amount`: by default its note takes the held note's pitch, pressure and timbre live,
  "Parents" below), `mode` `"up"`, `"down"`,
  `"updown"` (1 2 3 2), `"downup"`, `"order"` (as pressed), `"random"` (shuffled by the seed); a
  step each, at the velocity they were pressed with. Empty when nothing is held.

`modulation.noteLog()`: the notes the preset's patterns sent since the last call (`t` when each
went, `at` its time, ms on the `schedule.now()` clock; `note`, `velocity` (0: an off), `channel`,
`step`, `timed`), the newest 512 of everyone's; the tests'.

## Playback

**From the interrupt.** `pattern_tick` runs from `modulation_tick` at every call of the MIDI
clock's timer interrupt (every 250 µs). For each pattern of a running context while its
transport rolls: the steps whose onset comes within the horizon are made into events, in step
order: the step's beat (`k × division`, `k` the steps since the transport's beat 0, so step 1 is
on the bar for patterns of whole bars), swing (odd `k`), micro timing, clamped not to precede the
step before or the roll's start; mapped to a time on the transport: the host's transport
position when the preset follows it (below, "Timing"), else the last clock pulse the follower
took in and its length (`TransportPosition`). A note made more than half a step after its time
is not played (counted, `skipped`). The events due are sent in time order (offs before ons at
the same time, a tie's legato off after the next note's on).

**Timing (S2): steps in transport frames.** With the host's transport (the library's
`ANTON_TRANSPORT_JACK`, the standalone's `--transport jack`) the engine does not wait for the
clock pulses: those reach it through the follower, the firmware's input and its main loop, two
JACK periods after the transport passed them (three under pipewire), and every note came that
much behind the transport. Instead:

- **One transport input, a position at a frame** (`host/bsp/hosttransport.h`): a backend gives,
  once a cycle of its audio thread, where the transport is at the cycle's frame 0 (rolling or
  starting, the frame, BBT and tempo, the BBT's frame offset). The JACK clients feed it from
  `jack_transport_query` (the first client in a cycle that follows the transport computes it,
  the others take the same one); libanton's host-I/O ports (anton.lv2's `run()`,
  `include/anton_hostio.h`) feed it from `time:Position` (docs/lv2-plugin-plan.md §9). Out of it come the cycle's position in quarter notes (the BBT,
  dejittered: JACK's tick is a whole number, so the position is the last one continued at the
  tempo where that falls inside the tick the BBT names, which narrows it to a few frames; with
  a frame offset it is exact), what changed (a start from the top, a start elsewhere, a stop, a
  relocation: the follower makes its MIDI clock from these, as before), and a **generation**
  that every start, stop and relocation renews.
- **The engine's anchor** (`luaTransport.h transport_hostAnchor`, for a preset whose clock
  source takes the input the transport's clock arrives on): the latest position at a time, the
  tempo, the generation, where its change put the transport. A pattern's steps are made from it
  up to the lookahead ahead of now (at most 250 ms past the latest position), each at the time
  the transport reaches its beat: exact for a steady tempo. Its beats count from the bar the
  last Start came at, as the MIDI clock's do (`p:position()`, `onStep` take the same).
- **Placed by the beat.** Each note goes to the timed output with its beat and generation; the
  JACK callback of the cycle that renders it puts it where *that cycle's* transport reaches the
  beat (`hostTransportPlace`): on the transport's grid, in the same cycle and at the same
  offset as the transport passes it (as zynseq does), whatever the tempo did since it was made
  (a tempo change mid-roll moves the notes made ahead to the new tempo's places). One that
  comes after its cycle goes at frame 0 (counted, anton_stats `jack.placedLate`).
- **Start, stop, relocation.** A change renews the generation. In the callback a note made in
  an older one plays at frame 0 if its beat was due before the change (its "pulse" came first:
  the stop-ordering rule below), a note on for after it is dropped (`placeDropped`), any other
  message (a note off) goes at frame 0. The engine, seeing the new generation, drops the note
  ons it had made and not sent, ends a tied note, and starts over from where the change put
  the transport (the step there plays; after a stop, the notes off). jackd2 passes through a
  *starting* cycle at the new place before it rolls (at a start and at a relocation): the
  position is known a cycle ahead then, so even the first steps are made ahead and land on
  the grid. A server without that cycle (or a start the engine sees late) gets the first steps
  as soon as it can: at frame 0 of the next cycle, at most a period or two late.
- **Edits** (`p:set`, `mute`, a Step Seq edit) act on the steps not made yet: a note already
  made ahead (up to the lookahead, 30 ms) still plays; a note off for it (mute, stop, a step
  edited away) follows it at once.
- **MIDI clock** (an external master: the library's `ANTON_TRANSPORT_MIDI`, or a preset's clock
  source other than the host transport's input). The pulses carry their arrival (through a
  source's JACK input: the frame they came at, `hostMidiInTaggedAt`), and the transport locks
  onto them (`TransportPosition::lockedUs`: the tempo from the last 25 pulses' spacing, the
  next pulse expected a pulse's length after the last and moved a quarter of the way to where
  it comes; a jump of more than half a pulse, a Start, Continue or Song Position starts it
  again). The steps are made ahead from the predicted pulses (up to the lookahead, at most six
  pulses or the lead and 20 ms past the last one) and stamped two periods of the source's JACK
  client earlier than the pulse would arrive: the input reaches the firmware a period after its
  frame, and the timed output puts a stamp a period later, so a note lands at its pulse's frame
  (`patternOutputPeriodUs`). What remains: the step on the downbeat is made when the Start
  arrives, a period after its frame, and goes out at the next cycle, two periods late (at 1024
  frames 42.7 ms); a stop or a jump cannot be predicted, so the notes made ahead before it (up to
  the lookahead and two periods past it) still play, their offs as soon as it arrives. Without
  the timed output (ALSA) nothing of this applies: the notes go when due, from the interrupt.

**On time.** With the host's timed output (`patternTimedOutput`: the library's JACK client of
that source, or the standalone's `--midi jack`; not ALSA), a note goes out up to `LOOKAHEAD`
(30 ms) early, stamped with its time, straight to the host's MIDI sink (`patternSendAt`, host/bsp/hostmidi.cpp:
not through the firmware's USB and UART buffers, which would lose the time); the client keeps such
messages in rings of their own and places each at its frame, merged in time order with the rest
(`JackMidiClient::sendRouted` with a time, host/linux/jackmidi.cpp). Stamps
never go back (a ring is in time order). So a stall of the firmware thread shorter than the
lookahead (plus the JACK period's own slack) moves no note: another preset's load holds the
interrupt for 12-30 ms here, and the main loop (which takes the clock in) longer, so the steps are
made from the last pulse taken in up to 6 pulses on (`HoldPulses`). Without the timed output a
note goes when due, from the interrupt (within its 250 µs).

**The transport** (fixed with S1, `luaTransport.cpp`): a pulse is stamped with when it arrived
(the MIDI interrupt's reading, or the JACK frame the library delivers it for:
`hostMidiInTaggedAt`), not when the main loop got to it; the first Clock after Start (Continue)
is the downbeat (the Song Position) itself, not a pulse on from it (the position held one pulse
early before: synced LFOs too), and until it comes the position holds; every Start, Continue,
Stop and Song Position counts an epoch: a pattern starts over from that position (the step there
plays, late if the message was handled late), drops the note ons it had made for after the
message and not sent, ends a tied note. A pattern made or started while rolling starts at the next
step. While stopped nothing plays.

**A step before a Stop** (decided 2026-12-14): a step whose clock pulse (or JACK transport
position) arrived before the Stop still plays: its note on goes out at its onset (late, when the
Stop was taken in late), and the note offs at the Stop end it, a short note ending with the stop.
Only the steps whose onset comes after the Stop's arrival are dropped. The same before a Start,
Continue or Song Position (a relocation while rolling): the steps due before it play, then the
pattern starts over from the new position. This does not depend on when the main loop or the
interrupt get to the messages: after a stall the last Clock and the Stop are often taken in
together, with no interrupt between them, so the follower (`followPosition`, luaTransport.cpp)
calls the engine before it moves the position (`transportBeforeEpoch` → `pattern_beforeEpoch`):
the steps on the last pulse, and those whose onset comes before the message (at most a pulse on,
as the Stop's own position), are made then, their lateness measured against the last pulse's
arrival; a step made ahead from the pulse before (reckoned a pulse's length after it) whose own
pulse came earlier than that has its note on moved to that pulse's time; the interrupt sends what
was due before the message (`TransportPosition::epochUs`, `epochPulseUs`) before the offs. With
the timed output a step made ahead within the lookahead may already have gone out before a Stop
arrives; its off then follows at once (tests/patterns.sim: `stoppass`, `spppass`, `contpass`).

**Note offs, guaranteed.** Every note on sent is remembered (a bit a note) until its off is sent:
at its gate's end; at once (after whatever went ahead) on `p:stop()`, `mute`, `remove()`,
`stopAll()`, a change of its channel or output, the step that played it edited away (`set{step}`,
`fill`, `clear`, a shorter length), the transport stopping, the context suspended or ended (a
reload, a switch, an unload, a state restore), All Notes Off / All Sound Off / the mode messages
(CC 120, 123-127) on its channel. A note on of a note the context's patterns sound on that channel
sends its off first (no double note ons).

**All Notes Off** (CC 120, 123-127) arriving at a preset (`modulation_onMidi`): its patterns'
notes on that channel off (they play on from their next step), the note-triggered envelopes on
that channel let their held notes go (released); the held notes the arpeggiator reads (the
context's `HeldNotes`) are released by the same messages.

**Note ids and expression** (API 22, docs/mpe-plan.md A2, A6). Each note on gets a new id
(`patternNewNoteId`: the host's `hostNoteIdOut`; each ratchet's, each pass's; a tie keeps the
note and its id), kept in the pattern's `soundingId[note]`; its note on and its off carry it to
the sink (`MidiSendNoteScope`: stamped, read at once by the timed output; through the port
buffers, met again there, host/bsp/hostmidi.cpp). A step's expression (`pitch`/`bend`,
`pressure`, `timbre`: a value, or a curve of 2-4 points) is kept per step as 1/100 semitone or
1/10000 (`Step::expr`, 24 bytes a step) and made into events of their own (`KindExpr`, after
the note's on at one time, before its off) when the step is: a value at the note's start; a
curve sampled every 10 ms over the note (2-16 samples, linear between the points; the note's
own length: each ratchet's, a tie's step). At its time an expression event goes to the note it
belongs to while that sounds (`patternSendExpression`: the host's `hostNoteExpression`),
stamped on the timed output (the host keeps it apart from the patterns' time-ordered ring: the
made-ahead staging, key 0, never revised), at once otherwise. `p:render` lists them;
`modulation.stats()` `expressions` counts them. On an output encoded MPE (API 24,
docs/mpe-plan.md "As built (phase B)") the audio thread encodes them at their frames: each note on
takes a voice (a member channel of the output's zone), its expressions become that channel's pitch
bend (semitones over the members' bend range, 48 by default), channel pressure and CC 74, so a
step's glide and swell reach an MPE synth per note, frame-accurate on the transport as the notes
(`tests/mpe_test.py`, `tests/mpe_jack_test.py`: Expressive Steps).

**Parents** (API 23, docs/note-ids-plan.md N2). A step's `parent` (`Step::parent`) and the
pattern's (`Pattern::parent`): a note's id, set by a script (`parent = id`) or by
`modulation.arp`, whose steps from the held notes get each held note's id (`HeldNotes::Note::id`:
the context's held notes keep the id each note came with; a number held twice is one step, its
first press's id and velocity, as the arp took its velocity before). A note on event takes the
step's, else the pattern's (`Event::parent`, fixed when the step is made), and its send carries it
(`MidiSendNoteScope(id, parent, 0)`: "during the parent's life", no REPLAY flag), so the timed
output's record has it and the note ring gets it (N1). A parent ends with its note on the
context's input (`pattern_parentEnded`, from `schedule_onMidiMessage` before the held notes take
the message: a note off's id; All Sound Off, All Notes Off and the mode messages: the ids held on
that channel of the input; a System Reset: the input's): the pattern's and the steps' parents of
that id go to 0, and so do the events made from it and not sent; counted (`parentsEnded`;
`parents` counts the note ons sent with one). API 28: a step whose **own** parent ended (the
arp's steps) is a rest from then on (`Step::parentGone`) until it is set again (`fill`, `step`),
and the note ons made from it and not sent yet are dropped (`afterParent`, both): an arpeggiator
makes no steps of a note let go; a pattern's own `parent` (a transposed pattern) plays on without
one. Ambiguity: a step made from a number held by two
notes (two sources, overlapping notes) is made from the first press; a pattern triggered by a
chord gets the parent its script gives (`whenNotes`' held notes carry `id`: of a number held
twice, the newest press's).

**Parents followed** (API 27, docs/modulation.md "Parents followed"). A note on with a parent
and `follow` (its step's `follow`, else the pattern's; `amount` the same; the arp's steps: all
three, 1) carries both with its id (`MidiSendNoteScope(id, parent, 0, follow, amount)`), and the
host's audio thread passes the parent's expressions as they come in (an MPE member channel's
bend, pressure, CC 74, poly pressure) on to the note while both sound, at the parent's frames;
the parent's values as they are at the note's start right after its note on. A note made after
its parent ended (`parentsEnded`) carries no parent and follows nothing; one handed to the host
ahead before the firmware took the parent's note off, whose note on comes at or after the
parent's end, is not placed by the host, nor its note off (API 28, docs/modulation.md "Parents
followed"). `p:get()`'s `follow`
(a list of kinds, or `false`) and `amount`, `p:get(i)`'s when the step has them; `modulation.arp`'s
steps have them.

**Free running** (API 27). `rate = r` (0.1-100 steps a second) runs a pattern on its own clock
instead of the transport: its line starts when it starts (made playing, `p:start()`, or `rate`
set on a pattern that ran on the transport), step 1 at once, a step every 1 / `r` seconds
(`division` and swing as they are: a step's length is 1 / `r` s, swing shifts every second step
within it); the transport's start, stop and relocation do not touch it (it plays while stopped);
the steps are made ahead on the timed output as on the transport (stamped, placed at their
frames by time, gen 0). `set{rate = r2}` (or a new `division`) while it plays goes on from the
next step at the time it was due (the steps made before stay); `p:stop()` ends its notes, a
suspension stops it and it starts again at step 1 when resumed. `position()` and `onStep` follow its own
steps. A step made within the lookahead (30 ms on a timed output) before a `stop()` has gone out
already: its note off follows at once (a note on and its off at one frame), unless it was made
from a parent that ended before it (an arp's held note: API 28, not placed with its note off,
docs/note-ids-plan.md "As built: children after their parent's end"). MPE Arp (presets/MPE)
is a free-running pattern over `modulation.arp`'s steps: the script fills them again when the held
notes change, starts the pattern at the first note held and stops it at the last off; the engine
plays every step.

**The main loop** (`pattern_run`, from `modulation_run`): the `onStep` callbacks, from the
transport's position (at most one a step; a late main loop skips steps rather than calling twice).

**Paint purity.** `modulation.pattern`, `p:set`, `fill`, `clear`, `start`, `stop`, `remove`
check `LUA_PAINT_PURITY`; the generators, `get`, `position`, `render`, `isPlaying`, `noteLog` are
pure.

**Figures:** `modulation.stats()` adds `patterns` (the preset's), `allPatterns`, `sounding` (the
preset's notes on), `notes`, `noteOffs`, `timedNotes`, `lateUs` (the most a note went after its
time; `stats(true)` starts it again), `gapUs` (the longest the interrupt did not run),
`lateNotes` (over 1 ms), `skipped`, `droppedEvents`, `stepErrors`; anton_stats "modulation" the
same.

## Measured

**With S2** (steps in transport frames): `tests/pattern_test.py --jack` in the Arch test VM
(`anton-dev`, jackd2's dummy driver at 48 kHz, 4 vCPUs; the master build/jacktest, BBT in whole
ticks, no frame offset; three to five runs a period, every one passed): the note ons against the transport's grid where
the master reads them, nothing taken out.

| period | latency (median offset) | the largest offset from the grid | the roll's first beat, after a tempo change, a relocation, a continue |
| --- | --- | --- | --- |
| 1024 frames (21.3 ms) | 0.000-0.005 ms | 0.000-0.013 ms | on the grid (0.00 ms) |
| 256 frames (5.3 ms) | 0.000-0.005 ms | 0.000-0.010 ms | on the grid |
| 128 frames (2.7 ms) | 0.000-0.005 ms | 0.000-0.010 ms | on the grid |

On MIDI clock (a child runtime with `ANTON_TRANSPORT_MIDI`, build/jacktest `--clock 120` into
the source's Port 1 in, its Clock at the nearest frame to each 1/24 beat): every note on against
its pulse's frame.

| period | before (S1) | latency | the largest offset | the downbeat after Start |
| --- | --- | --- | --- | --- |
| 1024 frames | 43.02 ms (two periods) | 0.000 ms | 0.000-0.021 ms (a frame) | 42.67 ms (two periods) |
| 256 frames | (two periods: 10.7 ms) | 0.000 ms | 0.000-0.021 ms (a frame) | 10.67 ms (two periods) |
| 128 frames | (two periods: 5.3 ms) | 0.000 ms | 0.000-0.021 ms (a frame) | 5.33 ms (two periods) |

Before it (S1, the steps made from the clock pulses), the latency was two periods on jackd2
(42.77, 10.78, 5.44 ms) and three on pipewire (64 ms at 1024 frames), the largest offset once
that was taken out 0.08-0.20 ms (whole ticks: the follower took the BBT's tick for the
position). The same during the loads into another slot (60-105 loads in 6 s): 0.000 ms. The
desktop's pipewire is not measured with S2 yet (README: no JACK runs on the development
machine); its repeated first cycle of a roll is not a relocation, the notes in it go out
once.

S1's figures, for the record: `tests/pattern_test.py --jack` (x86 desktop, pipewire's JACK at
48 kHz, 1024 frames; the master build/jacktest): note ons against the transport's grid, the
latency (a constant 64 ms here, three periods) taken out.

| | the largest offset from the grid |
| --- | --- |
| 1/16 at 120 BPM, idle | 0.25-0.29 ms |
| 1/8T at 93 BPM | 0.31-0.33 ms |
| 1/16 swing 0.5 at 93 BPM | 0.33 ms |
| 1/4. at 174 BPM | 0.20 ms |
| 1/8 with ratchets and ±1/4 step micro timing at 174 BPM | 0.22 ms |
| 1/16 at 120 BPM while other presets load into another slot (Euclidean, CARTESIAN, two fixtures; 60-70 loads in 6 s) | 0.25-0.29 ms |

In the Arch test VM (README "Testing in a VM", `anton-dev`: jackd2's dummy driver at 48 kHz, 4
vCPUs; 20 runs each at 1024 and 256 frames, 5 at 128, every one passed with the window below), the largest offsets are
0.08-0.20 ms at every period, and the latency, the transport's position to the note on at the
master, is two periods (pipewire on the desktop: three):

| period | clock-to-note latency |
| --- | --- |
| 1024 frames (21.3 ms) | 42.77 ms |
| 256 frames (5.3 ms) | 10.77-10.79 ms |
| 128 frames (2.7 ms) | 5.44 ms |

An All Notes Off from the master reaches it back as the note off 4.3-5.0 periods after the
master's act (103-106 ms at 1024 frames, 23-26 ms at 256); the test allows six periods and 50 ms.

Before the lookahead was 30 ms and the steps were made past the last pulse taken in, the same
loads moved notes by up to 14 ms (the interrupt stalled up to 30 ms, the main loop longer). The
first pulses of a roll come a JACK period early under pipewire (the server's position at the
start of a roll repeats a cycle for the library's client), so the measure left the first beat
out (S2's test checks it on its own: at most two periods late, on jackd2 on the grid). One desktop run had a 1/16 note 56 ms off its step while
zynthian ran on the same JACK server (zynseq as another transport client: it may be the timebase
master, start, stop and relocate); in the VM, without it, none in 55 runs at three periods. The
same kind of outlier comes when the server misses cycles: in the VM with four busy loops on its
four vCPUs (jackd without realtime) one run in five had jackd miss five 1024-frame periods
mid-roll, and the two notes due in the gap came at the start of the next cycle, 20 and 41 ms off
their steps (every other note within 0.13 ms). The engine played them as soon as the server ran
again; the test now says when the master missed cycles, with their frames.

## Tests

- `tests/patterns.sim` (tests/run.sh): the API and its errors and limits; euclid against known
  patterns, random by its seed, arp over the notes held on Port 1 (and All Notes Off); the step
  logic through `render`: divisions (triplets, dotted, whole, 1/32), swing (and `"75%"`), ratchets,
  micro timing, ties, transpose and octave, probability (a seed the same, another seed
  otherwise, about half of 1000 at 0.5); playback from MIDI clock into Port 1 (the notes in
  order on their steps, each with its off); every way a note is ended; retriggers without a
  double note on; two contexts; a reload and a suspension; pages.onChange in the background.
- `tests/pattern_test.py` (the library; `--jack`): teardown by state restore, unload and reload;
  paint purity warned and refused; the background's page callbacks; with JACK the grid at
  several tempi and divisions (the latency, the notes' median offset from the transport's
  grid, at most 0.1 ms; every note within 1 ms), the roll's first beat, probability against
  `render`, a tempo change, a relocation, a stop and a continue, the grid during loads, the
  note offs each way counted on midi_out, two sources on their own clients.
- `tests/hosttransport.sim` (tests/run.sh): the transport input without a server (the control
  port's simulated backend, host/linux/simtransport.h): the position a cycle (start, starting,
  relocation, stop, continue, a start at a bar), where a note goes by its beat and generation
  (its frame, later, late, dropped, the offs), and the engine's steps on it at real time (each
  with its beat and the tempo's step apart, a tempo change, a relocation, no note while
  stopped, a continue).

## Later (not S1)

- **S2** (the rest): every outgoing message timestamped (CCs, `midi.at`), the modulation
  engine's timed lanes on the transport, 14-bit/NRPN modulation output; pipewire measured; on
  MIDI clock, the input's frames handed over at once (the downbeat after a Start a period
  sooner) and a stop's note ons dropped in the callback as on the JACK transport.
- **S3**: `anton_pattern_export` (a pattern in zynseq's terms) and capture.
- Parameter locks (per-step CCs, the owner's next), a pattern driving a lane (velocity or
  gate), per-step probability of ratchets, live arpeggiator (the held notes followed in the
  engine instead of a fill per change), free-running patterns without a transport, accents and
  slides, pattern chaining.
