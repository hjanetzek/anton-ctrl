# The presets shipped with Anton

Presets for Anton's modulation engine (Automation: modulation sources; Sequencer: note
patterns) and its note ids (MPE: per-note expression), installed with the library to
`/usr/share/anton/presets` (`${CMAKE_INSTALL_DATADIR}/anton/presets`, a bank folder each),
where zynthian's preset browser lists them for the Anton engine (shown with `_` as a space).
Each is one editor project (`.eproj`) with its Lua inside, with an mk2 layout (6 x 6 a page)
and, but for the MPE bank's first four, an Electra One Mini layout (4 x 2 a page and four context
buttons, "The Mini layouts" below; `anton_source_layout(slot, "mini")` before the load picks
it, the mk2's is the default).

They are made by `tools/make_presets.py` from `tools/presets/*.lua` (the scripts) and the
layouts in the tool: edit those and run the tool; `tests/presets_test.py` fails when a file
here is not what they make. The tests: `tests/presets_test.py [--jack]` (through the library,
each layout), `tests/presets.sim` (`tests/run.sh`: the reference screens
`tests/fixtures/screens/presets-*.png`, the Mini's `presets-*-mini*.png`) and
`tests/grid_fixtures_test.py` (each layout's page views as recorded in
`tests/fixtures/presets-pages`); the MPE bank's `tests/mpe.sim` (in the sim, MIDI into Port 1
and out of it) and `build/note_ring_test` (Echo through a host-I/O port into zynthian's note
ring). The bank folders are named after zynthian's MIDI Tool categories (Automation,
Sequencer), and MPE.

Licence: GPL-3.0-only (the GNU General Public License, version 3), as the rest of Anton.

## Automation

Modulation sources for zynthian: each output is a **lane** (a data pipe the modulation engine
drives at 1 kHz with no Lua per sample; docs/modulation.md), which zynthian binds to a
parameter like any lane. The lane's range is declared by the engine and reported by the
library from the start (`anton_lanes` `range` and `declared`). Each preset also has an
optional **MIDI CC output** (Send CC, CC Num, CC Ch) for hardware synths: the lane's range as
0..127 on the preset's port, at most 200 messages a second, only when the value changes.

Every preset is one page of the mk2's 6 x 6 grid (its Mini layout: below): the main controls in the first rows, a group
for each section, and a **scope** (a Lua widget, a Custom control spanning the page's width)
showing the lane live (its last cycles, the envelope over its shape, the step playing). The
control values are the preset's own and are saved with zynthian's state. On a unit (no
`modulation` module) a preset shows "Needs Anton" and does nothing else.

| Preset | Lane (range), anton.lv2's output | Controls |
| --- | --- | --- |
| Basic LFO | `LFO` (-1..1), output 1 | Shape (Sine, Triangle, Saw, Ramp, Square, Random, Smooth), Rate (0.02-20 Hz), Sync and Division (4 bars to 1/16, dotted and triplets), Depth, Offset; Phase, Width (square's pulse, triangle's peak), Retrig (Free, Note); Send CC, CC Num, CC Ch |
| Dual LFO | `LFO 1`, `LFO 2` (-1..1), outputs 1, 2 | the controls of Basic LFO twice (LFO 1 in rows 1-2, LFO 2 in rows 3-4), each with its own CC output; the scope draws both |
| Envelope | `Env` (0..1), output 3 | Attack, Decay, Release (1 ms - 10 s), Sustain, Velocity (how much a note's velocity scales the peak), Channel (Any, 1-16); Trigger (held: attack to sustain, let go: release), Legato (on: no new attack while a note is held); Send CC, CC Num, CC Ch |
| Steps | `Steps` (0..1), output 3 | sixteen step values (rows 1-3), Length (1-16), Division (1/32 to 1 bar, dotted and triplets), Glide; Send CC, CC Num, CC Ch |
| Random | `Random` (-1..1), output 1 | Rate, Sync, Division, Smooth (sample and hold eased into each new value over that part of a step), Depth, Offset; Seed (the same seed, the same sequence), Retrig (Free, Note); Send CC, CC Num, CC Ch |

Each preset also feeds an output of the LV2 plugin (anton.lv2's CV and control outputs, the
modulation target `{output = N}`: lanes 1-2 bipolar, 3-4 unipolar; docs/lv2-plugin-plan.md
§12), named after its lane. Outside the plugin (zynthian's in-process engine, the standalone
host) the output target is inert: the presets list only their own lanes above.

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
| Step Seq | Steps, Notes, Velocity, Chance; the detail page Step | sixteen steps: a pad each (Steps: a tap turns the step on or off, held it opens its details; below), each its note (Notes), velocity and on pad (Velocity), probability and ratchets (1-4, Chance); Length (1-16), Division (1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32; Steps and Notes), Swing, Transpose (±24), Gate, Channel (Notes); Seed for the probabilities (Chance); a step's details (Step, over the page shown: below) |
| Euclid Drums | Rhythm, Setup | four voices (Kick 36, Snare 38, Hat 42, Perc 39 by default), a row each: Hits, Steps (1-32), Rotate, Note, Vel, Prob; Division, Swing, Channel (10), Seed and a mute a voice (Setup) |

Notes:

- **Step Seq**: a step with its pad off, or velocity 0, is a rest; a velocity of 100 and up is
  drawn bright. The bars are the notes' heights, their solid part the probability, ticks above
  them the ratchets, a line on to the next step a tie. A step's change ends only that step's
  sounding note.
- **Step Seq's Steps page** (the first; a hardware step sequencer's pads): a **pad a step**
  (rows 1-3, six a row; Length and Division in the last two cells, the widget in rows 4-6).
  A **tap** on a pad turns its step on or off (the same on as the Velocity page's On pads
  and the widget's taps); **held 500 ms** it opens the step details (below) with that step
  selected; while they show, a press on a pad selects its step (with Multi on: adds or
  removes it). The pads are momentary: their value is 1 while pressed, so the script sees
  the press and the letting go (the hold timed by the script, `schedule.after`), from a
  touch on the screen, a host's `anton_set_value(slot, pad, NULL, 1)` then `0`, or a knob.
  A press and its letting go that reach the value function in one pass (a host sending 1
  and 0 at once) count as a tap. The **pad's colour** is the step's state: `F49500` on,
  `5A5A5A` off, `262626` past the length (it does not play), `03A598` selected while the
  details show. Without the extension a tap (and a hold) only toggles. No light for the
  step playing on the pads: a colour change a step would be a page view change for a host
  at the step rate (the widget shows it).
- **Step Seq's step details** (an Anton extension, `pages.showDetail`; on a unit without it a
  tap only toggles): a **tap** on a step of the widget turns it on or off; a **long press**
  (held 500 ms) on a step of the widget or on a step's pad opens the detail page **Step**
  over the page shown with that step selected. While it shows, a tap on a step (the
  widget's, a pad) selects it instead, and with **Multi** on adds it to the selection or
  removes it (the last one stays); the widget marks the selected steps (the note's name in
  green, a bar under it), the pads show them green. The detail's controls are the selected steps':
  **Note**, **Velocity** (0: a rest), **Gate** (the step's own length, 1-100 %; 0, "Pat",
  the pattern's Gate), **Probability**, **Ratchet** (1-4), **Micro** (timing, -50..50 % of a
  step), **Tie** (the note held into the next step: legato, or one note on through it when
  that plays the same note), and **Step** (the step shown; turned: that step selected, with
  Multi on only shown; pushed: added or removed). With several selected, a control whose
  steps differ shows "mixed"; a change sets the value on every selected step (absolute) and
  the pattern plays it at once. **Close**, a tap outside the panel, the host's back button
  or a page switch closes it and clears the selection; taps toggle again. The mk2's panel
  is rows 4-6: a copy of the widget (row 4, drawn one row high) and the detail's knobs
  (rows 5-6, control set 3: knobs 1-8, Multi and Close on 11 and 12). Over the Steps page
  it leaves the pads (rows 1-3) uncovered, so a host's pads (`anton_set_value`) and their
  lights stay in reach; over the Notes page it covers the page's widget, and its copy takes
  the taps on the steps. On Anton's screen a touch outside the panel closes it (a pad
  touched then closes it, it does not select): on the screen choose the steps on the
  panel's widget. The steps' own gate, tie and micro timing have no other control (hidden,
  kept with the preset's values); the Notes, Velocity and Chance pages edit the rest as
  before.
- **Step Seq's pads for a host** (zynthian's pad controller, an 8 x 8 grid): map pad n to
  the control of step n (the mk2: page 1, controls 171-186; the Mini: pages 1 and 2,
  controls 471-478 and 479-486, a row of eight each) and send `anton_set_value(slot,
  control, NULL, 1)` when the hardware pad goes down and `0` when it comes up (any control
  of any page: the page need not be the one shown); the hold, the toggle and the
  selection are the script's. Light the pad from the control's `"color"` in
  `anton_page_view(slot, page)` (the states above; the page view's `"mode"` is
  `"momentary"`, its value only says whether it is held). Re-read the view on
  `ANTON_VIEW_CHANGED` of its page (a colour change on any page, the current one or not, on
  screen or not; API 16; before it a page not current gave none, and the source's value
  events were the hint). Since the push-based view events (API 17) it comes about 1 ms
  after the `anton_set_value` (the value function at the next pass, the setter's hook
  right after it; at most one a page per 5 ms), so the pad lights from the press with no
  throttle of the host's own (API 16 polled: up to 100 ms); `ANTON_VIEW_OVERLAY`
  tells when the details open and close. After a hold opens the details the script lets
  the pad go itself (its value 0), so the hardware's letting go changes nothing.
- **Euclid Drums**: each voice is a pattern of its own length (polymeters: a voice of 8 steps
  against one of 16), its hits spread evenly over its steps (Bjorklund: 4 of 16 on the beats, 7
  of 16 `x..x.x.x..x.x.x.`) and rotated to the right; probability per voice, drawn by the seed
  (the same seed plays the same at the same place). The rings: a voice each, its steps from the
  top clockwise, the hits in its colour (dark when muted), the step playing white.

## MPE

Presets for note ids and per-note expression (docs/mpe-plan.md A7; LUA-API.md "Note ids and
per-note expression"): every note has an id, its expressions (pitch in semitones, pressure and
timbre 0..1) go with it, and a note made from another names it as its parent. What leaves is the
host's choice per output (the port map's `encoding`, include/anton.h): plain MIDI (a note's
pressure as poly pressure; pitch and timbre dropped), zynthian's note ring (each note's id and
parent; the default where zynthian attaches a ring), MPE (API 24, phase B: each note on a
member channel of a zone, its expressions as the channel's bend, pressure and CC 74; the
port map's `"encoding": "mpe"`, the standalone's `--mpe-out port1`). An MPE device's member
channels come in as each note's expressions (the zones from its MCM). The notes go out on Port 1 (the Notes device); each preset is one mk2 page, a Lua
widget (the notes and their expressions) and its controls. On a unit, or an Anton before API 22,
they say "Needs Anton (note ids)" and do nothing (Per-Note Envelope before API 26: "Needs
Anton (per-note modulation, API 26)").

| Preset | What | Controls |
| --- | --- | --- |
| MPE Monitor | the notes coming in on Port 1, each with its id, and the expressions reaching it (pressure from poly pressure; pitch, pressure and timbre from an MPE device's member channels); Thru plays each on, made from it (its parent), its expressions after it | Thru, Bend range (the widget's pitch scale) |
| Expressive Steps | eight steps played by the engine on the transport (no Lua per step), each note with its own expression: a pressure swell over the note, a pitch glide of every second note, its timbre moved by an LFO (the modulation's `{expression = "timbre"}` target) | Root, Division, Channel; Swell, Glide (semitones), Wobble, Rate |
| MPE Arp | the notes held on Port 1 arpeggiated by the engine (API 27: a free-running pattern of `modulation.arp`'s steps, Rate steps a second from the first note held, no Lua per step); each arp note made from the held note it plays (**during the parent's life**), the held note's pitch, pressure and timbre passed on to it while it sounds by the host's audio thread, at the held note's frames (the arp's `follow`), its values as they are when the arp note starts | Rate (steps a second), Gate, Mode (Up, Down, Order), Octaves, Channel |
| Echo | each note at once and 1-4 echoes, Time ms apart, softer by Feedback; each echo made from the note **from the parent's start** (`replay`: the record flag REPLAY), the note's expressions replayed onto each echo at the same time after its start (`midi.at`: at their frames on a timed output) | Time (50-2000 ms), Repeats, Feedback, Channel |
| Per-Note Envelope | an ADSR envelope of **each note's own** (API 26: `modulation.envelope{ perNote = true }`), sent as that note's expression: its timbre, pressure or pitch (Range semitones at the peak), the note's velocity scaling its peak by Velocity; an optional per-note LFO on another expression, its phase from each note's start. Follow: **Thru** (the default) follows the notes in on Port 1 as the unit's thru plays them on (keyboard -> Anton -> MPE synth: the thru keeps their ids, so each envelope finds its note), **Played** plays each note itself (the thru off, each made from the note it plays) and follows the notes it sends. The widget: the envelope's shape and a bar for each voice. A Mini layout (Envelope, Target) | Attack, Decay, Sustain, Release, Velocity, Follow; Target (Timbre, Pressure, Pitch), Range (semitones), LFO (Off or its expression), LFO Rate, LFO Depth |

Notes:

- **Parents** are what the host can follow: zynthian's expander gives a derived note its
  parent's lanes and expression (during the parent's life, or replayed from its start). Anton
  follows parents itself too (API 27, docs/modulation.md "Parents followed"): MPE Arp's notes
  take the held note's expressions in the audio thread (on MPE as each arp note's member channel's
  bend, pressure and CC 74; on plain MIDI the pressure as poly pressure); Echo replays the note's
  onto its echoes from Lua (a replay does not follow live). The library's sources only: the
  standalone gives the input's ids at the firmware's delivery, where the audio thread does not
  see them (and the sims have no audio thread).
- **The thru:** MPE Arp and Echo play the input's notes themselves, so they turn the unit's
  router thru off for their notes (`midi.thru(false)`, API 25; the clock still passes): the next
  device or zynthian's chain gets the arp's notes, or Echo's dry note (made from the input) and
  its echoes, not the input's notes besides. Where the thru is on, a forwarded note keeps the
  input's id (no new id, no parent).
- **Ids that come in** are the host's stand-ins (per port and channel, a note off the key's
  oldest), or zynthian's own where Anton reads its router's ring (docs/note-ids-plan.md N2).
- **With MPE** (tests/mpe_test.py, tests/mpe_jack_test.py): Expressive Steps' glides, swells
  and timbre LFO reach an MPE synth per note (each step on its own member channel); Echo's
  echoes each get a voice and the note's replayed pressure on its channel.
- **Per-Note Envelope on an MPE synth** (the port map's `"encoding": "mpe"` on the output the
  notes leave by: the thru's MIDI 1, `{"outputs": {"midi1": {"to": "chain", "encoding":
  "mpe"}}}` in zynthian's chain; the standalone's `--mpe-out din1`): overlapping notes, of one
  key too, each get a member channel and their own curve on it, at their frames
  (tests/mpe_test.py; tests/mpe_jack_test.py with Surge XT: two A4s, each at its own
  envelope's sustain pitch). The encoder keeps a released note's channel for its tail (the
  output's `"mpe": {"release": ms}`, 500 by default): set it at least as long as the envelope's
  Release, or the end of a long release finds no voice (anton_stats `"mpe"` `"unmatched"`).
  On plain MIDI only pressure arrives (poly pressure on the note's key); in zynthian, zynmod
  does per-voice modulation itself (this preset is for the standalone and MPE synths).
- The ids, parents and expressions of what went out: the library's anton_stats `noteIds`; the
  note ring's records (zynthian's, or `build/note_ring_test`'s reader).

## The Mini layouts

The Electra One Mini has a 4 x 2 grid of push encoders a page and four context buttons under
it (docs/mini-plan.md). A preset's Mini layout has the mk2's parameters on pages of eight,
its own control ids (from 200, a copy of an mk2 control its id + 200; the context buttons
from 300, four a page) and the same Lua: the script looks for one of its controls of each
layout (`controls.get` under `pcall`) and takes that layout's table of ids; everything else
(the patterns, the parameters it reads, the lanes) is the same in both. A knob **push** (the
Mini's encoders; `anton_switch_pot`, or `anton_switch_control` for a control on any page)
reaches the controls' switch callbacks; the context buttons are pads with a switch callback,
so a host can push them or press them as pads (`anton_set_value`), the same either way.
**Prev** and **Next** (buttons 3 and 4 of every page) turn the pages, round.
The context buttons are coloured by role, the same in every preset, so they tell apart when a
host maps them onto a pad grid (zynthian on a pad controller, lit from the page view's `"color"`):
Prev and Next blue (529DEC), Multi green (03A598, the colour of a selected step), Clear red
(F45C51), Close white; Trigger green and Euclid Drums' Mutes the colour of their voice.

| Preset | Mini pages | Context buttons | A push on a knob |
| --- | --- | --- | --- |
| Step Seq | Steps 1-8, Steps 9-16 (a pad each step, two rows of four: as the mk2's Steps page), Notes 1-8, Notes 9-16 (each step's note), Vel 1-8, Vel 9-16, Chance (the widget across the row; Step, Prob, Ratch: the step selected and its probability and ratchets; Seed), Setup (Length, Division, Swing, Transpose, Gate, Channel; Random: a pad, new notes, a minor pentatonic over two octaves from the lowest note's C); the detail page Step (Note, Vel, Gate, Prob; Ratch, Micro, Tie, Step) | Multi (on: taps pick steps, below), Clear (the picked steps off; none picked: every step off, again: every step on), Prev, Next; on the detail page Multi (the same), Close | a step's pad, note or velocity, or Step: that step on or off when let go (its knobs grey while off; Multi on: picked or dropped); held 500 ms: the step's details (the detail page, that step selected); while they show: that step selected (Multi on: added or removed). On the detail page: Step (Multi on: that step added or removed), Tie (on or off) |
| Basic LFO | LFO (Shape, Rate, Sync, Division; Depth, Offset and the scope over two cells), More (Phase, Width, Retrig; Send CC, CC Num, CC Ch) | Prev, Next | Sync, Send CC: on or off |
| Dual LFO | LFO 1, LFO 1 More, LFO 2, LFO 2 More (each LFO as Basic LFO's two pages; a scope on each LFO's first, both drawn) | Prev, Next | Sync, Send CC: on or off |
| Envelope | Envelope (Attack, Decay, Sustain, Release; the scope across the row), Notes (Velocity, Channel, Legato; Send CC, CC Num, CC Ch) | Trigger (held: the attack to the sustain, let go: the release), Prev, Next | Legato, Send CC: on or off |
| Steps | Steps 1-8, Steps 9-16, Pattern (Length, Division, Glide; the scope across the row), MIDI CC (Send CC, CC Num, CC Ch) | Prev, Next | Send CC: on or off |
| Random | Random (Rate, Sync, Division, Smooth; Depth, Offset and the scope over two cells), More (Seed, Retrig; Send CC, CC Num, CC Ch) | Prev, Next | Sync, Send CC: on or off |
| Euclid Drums | Kick, Snare, Hat, Perc (Hits, Steps, Rotate, Note; Vel, Prob and the rings, that voice's lit), Setup (Division, Swing, Channel, Seed; the four rings across the row) | Mute (a voice's page), Prev, Next | any of a voice's knobs: that voice muted or playing again (its Mute button shows it) |

Notes:

- **Step Seq's Multi on the Mini** (context button 1 of every page, lit while on; the detail
  page's Multi is the same parameter): while it is on, a tap on a step's pad (or a short
  push on a step's knob) **picks** the step instead of toggling it, again drops it; the
  picked steps show `03A598` on their pads and are marked in the widget. A hold (500 ms)
  opens the detail with the picked steps and the held one, edits go to all of them.
  **Clear** turns off only the picked steps (none picked: as before) and keeps them picked,
  so they can be edited or turned on again; closing the detail keeps them too. **Multi
  off** drops the selection; taps toggle again. Random moved from button 1 to a pad on
  Setup (row 2, cell 3; its knob's push or a press). The mk2 is unchanged: its Multi acts
  in the detail only, and closing the detail clears the selection.
- **Step Seq's step details on the Mini** (no touch): a push held 500 ms on a step's knob
  (Steps, Notes, Vel, or Chance's Step for the step it shows) opens the detail page with
  that step selected; a shorter push toggles the step when let go, as before. The detail
  page covers the whole grid (the Steps pages' pads too): a host's pads still reach them
  (`anton_set_value`), the Mini's own knobs are the detail's. The detail's
  knobs are the steps' details as on the mk2 (above); its Step knob chooses the step
  (Multi off: selects it; Multi on: a push adds or removes it), the buttons Multi and Close
  (pushed or pressed). Chosen over an "Edit" context button: the buttons are taken (Random,
  Clear, Prev, Next), and the held push names the step itself.
- **The steps' on, probabilities and ratchets** (Step Seq) have no knob of their own on the
  Mini: they are the values of three hidden controls (Probability, Ratchets under the widget
  on Chance, On on Setup), kept with the preset's values as the mk2's pads and faders are.
  Chance's Prob and Ratch are the selected step's (turning Step shows its values, turning
  them sets its).
- **The lanes** are the mk2's, by the same names (zynthian's bindings work with either
  layout); the hidden CC Out controls are the Mini layout's own (beside the controls of the
  page, or under a scope).
- **The widgets** are drawn for the Mini's cells (the scopes' drawing fits two cells or a
  row as it fits the mk2's row): Step Seq's sixteen steps across a row (the
  selected step's note in green, underlined; while the detail shows, the detail's selection), Euclid Drums' rings across two cells (a
  voice's page: its own ring lit with its name and count, the others dark) or a row (Setup).
  Paints are pure (no impure call), as the mk2's.
- **Values and states are per layout.** A state carries the converted preset: one saved
  under the Mini layout restores the Mini's, one saved under the mk2's the mk2's; the values
  of one do not carry into the other (load the other layout and set them again).
- On Anton's own window a Mini preset is drawn stretched onto the mk2's screen (expected;
  docs/mini-plan.md); zynthian draws the Mini's 4 x 2 grid from the page view.
