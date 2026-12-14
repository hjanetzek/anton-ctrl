# The presets shipped with Anton

Presets for Anton's modulation engine (Automation: modulation sources; Sequencer: note
patterns), installed with the library to
`/usr/share/anton/presets` (`${CMAKE_INSTALL_DATADIR}/anton/presets`, a bank folder each),
where zynthian's preset browser lists them for the Anton engine (shown with `_` as a space).
Each is one editor project (`.eproj`, an mk2 layout) with its Lua inside.

They are made by `tools/make_presets.py` from `tools/presets/*.lua` (the scripts) and the
layouts in the tool: edit those and run the tool; `tests/presets_test.py` fails when a file
here is not what they make. The tests: `tests/presets_test.py [--jack]` (through the library)
and `tests/presets.sim` (`tests/run.sh`: the reference screens
`tests/fixtures/screens/presets-*.png`). The bank folders are named after zynthian's MIDI Tool
categories (Automation, Sequencer).

Licence: GPL-3.0-only (the GNU General Public License, version 3), as the rest of Anton.

## Automation

Modulation sources for zynthian: each output is a **lane** (a data pipe the modulation engine
drives at 1 kHz with no Lua per sample; docs/modulation.md), which zynthian binds to a
parameter like any lane. The lane's range is declared by the engine and reported by the
library from the start (`anton_lanes` `range` and `declared`). Each preset also has an
optional **MIDI CC output** (Send CC, CC Num, CC Ch) for hardware synths: the lane's range as
0..127 on the preset's port, at most 200 messages a second, only when the value changes.

Every preset is one page of the mk2's 6 x 6 grid: the main controls in the first rows, a group
for each section, and a **scope** (a Lua widget, a Custom control spanning the page's width)
showing the lane live (its last cycles, the envelope over its shape, the step playing). The
control values are the preset's own and are saved with zynthian's state. On a unit (no
`modulation` module) a preset shows "Needs Anton" and does nothing else.

| Preset | Lane (range) | Controls |
| --- | --- | --- |
| Basic LFO | `LFO` (-1..1) | Shape (Sine, Triangle, Saw, Ramp, Square, Random, Smooth), Rate (0.02-20 Hz), Sync and Division (4 bars to 1/16, dotted and triplets), Depth, Offset; Phase, Width (square's pulse, triangle's peak), Retrig (Free, Note); Send CC, CC Num, CC Ch |
| Dual LFO | `LFO 1`, `LFO 2` (-1..1) | the controls of Basic LFO twice (LFO 1 in rows 1-2, LFO 2 in rows 3-4), each with its own CC output; the scope draws both |
| Envelope | `Env` (0..1) | Attack, Decay, Release (1 ms - 10 s), Sustain, Velocity (how much a note's velocity scales the peak), Channel (Any, 1-16); Trigger (held: attack to sustain, let go: release), Legato (on: no new attack while a note is held); Send CC, CC Num, CC Ch |
| Steps | `Steps` (0..1) | sixteen step values (rows 1-3), Length (1-16), Division (1/32 to 1 bar, dotted and triplets), Glide; Send CC, CC Num, CC Ch |
| Random | `Random` (-1..1) | Rate, Sync, Division, Smooth (sample and hold eased into each new value over that part of a step), Depth, Offset; Seed (the same seed, the same sequence), Retrig (Free, Note); Send CC, CC Num, CC Ch |

Notes:

- **Depth and Offset** keep a bipolar lane within -1..1: Offset moves the centre, Depth is the
  share of the room that leaves.
- **Sync** follows the transport the preset gets (zynthian's JACK transport, MIDI clock):
  phase-locked to its beats; without a transport rolling it runs on at the last tempo (120 BPM
  before any). Steps is always synced.
- **Retrig Note** starts a free-running cycle again at each note on (a synced one stays on the
  beat). Random's sequence starts again from its seed.
- **Envelope** is triggered by the notes into the preset (the engine's note trigger: each note
  on starts the attack from where the level is, the note off of the last note started
  releases it). With **Legato** on, a note played while another is held does not start a new
  attack (the envelope goes on through its attack, decay or sustain) and only the note off of
  the last note held releases it; a note after all were let go starts it again. A change of Channel or of the CC output makes the envelope
  again (a held note is released).
- **The CC output** is a hidden control (`CC Out`, CC 7 bit on a device of its own, port 1)
  the modulation drives; for the LFOs a twin modulation sends the lane's -1..1 as 0..1 of the
  controller. Turning Send CC on or changing CC Num or CC Ch makes the modulation again, from
  the start of its cycle (a free-running LFO's phase jumps once).

## Sequencer

Note sequencers: the notes come from the modulation engine's **patterns** (docs/patterns.md:
played from its interrupt on the transport's steps, no Lua per step, every note's off
guaranteed); the script only changes a pattern when a control changes, and draws its widget.
They play while the transport the preset follows rolls (zynthian's JACK transport, MIDI clock
into the preset), phase-locked to it: step 1 on the bar. The notes go out on the device
`Notes` (port 1) on the Channel set. A **widget** (a Lua widget, a Custom control across the
page) shows the steps and, while the transport rolls, the one playing (repainted by the
pattern's `onStep`, and when the transport starts or stops or the page is shown again). On a
unit (no `modulation.pattern`) a preset shows "Needs Anton" and does nothing else.

| Preset | Pages | Controls |
| --- | --- | --- |
| Step Seq | Notes, Velocity, Chance | sixteen steps: each its note (Notes), velocity and on pad (Velocity), probability and ratchets (1-4, Chance); Length (1-16), Division (1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32), Swing, Transpose (±24), Gate, Channel (Notes); Seed for the probabilities (Chance) |
| Euclid Drums | Rhythm, Setup | four voices (Kick 36, Snare 38, Hat 42, Perc 39 by default), a row each: Hits, Steps (1-32), Rotate, Note, Vel, Prob; Division, Swing, Channel (10), Seed and a mute a voice (Setup) |

Notes:

- **Step Seq**: a step with its pad off, or velocity 0, is a rest; a velocity of 100 and up is
  drawn bright. The bars are the notes' heights, their solid part the probability, ticks above
  them the ratchets. A step's change ends only that step's sounding note.
- **Euclid Drums**: each voice is a pattern of its own length (polymeters: a voice of 8 steps
  against one of 16), its hits spread evenly over its steps (Bjorklund: 4 of 16 on the beats, 7
  of 16 `x..x.x.x..x.x.x.`) and rotated to the right; probability per voice, drawn by the seed
  (the same seed plays the same at the same place). The rings: a voice each, its steps from the
  top clockwise, the hits in its colour (dark when muted), the step playing white.
