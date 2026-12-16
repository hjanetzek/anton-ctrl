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
- `modulation.arp{mode, octaves (1-4), gate (0.5), velocity, seed, channel, notes}`: over the notes
  held on the preset's input (each number once; `notes = {...}` instead), `mode` `"up"`, `"down"`,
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
step before or the roll's start; mapped to a time through the last clock pulse the follower took
in and its length (`TransportPosition`). A note made more than half a step after its time is not
played (counted, `skipped`). The events due are sent in time order (offs before ons at the same
time, a tie's legato off after the next note's on).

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

`tests/pattern_test.py --jack` (x86 desktop, pipewire's JACK at 48 kHz, 1024 frames; the master
build/jacktest, BBT exact): note ons against the transport's grid, the latency (a constant 64 ms
here, three periods) taken out.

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
start of a roll repeats a cycle for the library's client), so the measure leaves the first beat
out: a follower matter, for S2. One desktop run had a 1/16 note 56 ms off its step while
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
  several tempi and divisions, probability against `render`, the grid during loads, the note
  offs each way counted on midi_out, two sources on their own clients.

## Later (not S1)

- **S2**: every outgoing message timestamped (CCs, `midi.at`), the follower's roll start (its
  first pulses a period early under pipewire), 14-bit/NRPN modulation output.
- **S3**: `anton_pattern_export` (a pattern in zynseq's terms) and capture.
- Parameter locks (per-step CCs, the owner's next), a pattern driving a lane (velocity or
  gate), per-step probability of ratchets, live arpeggiator (the held notes followed in the
  engine instead of a fill per change), free-running patterns without a transport, accents and
  slides, pattern chaining.
