# Plan: native sequencing (patterns in the engine, sample-accurate output, clips for zynseq)

Status: S1 built (2026-12-14: docs/patterns.md, presets/Sequencer); S2's core built for the JACK
transport (2026-12-16, branch `wip/s2-timing`: §3 "Status"); the rest of S2 and S3 planned. Asked by the owner after the question "do sequencers
have to go through Lua?" Three parts: patterns played by the native engine (S1), MIDI out with
frame offsets from the JACK callback (S2), and a pattern dumped into a zynthian sequencer clip
(S3, as a first step towards zynseq playing Anton's patterns).

## 1. Today

- **Sequencer presets are Lua.** The firmware hands the transport's clock to the script
  (`transport.onClock`, timers); the script decides each step and sends its notes.
  - *Direct:* Acid Machine sends in its clock callback (`midi.sendNoteOn`), so every note waits
    for Lua: the main loop's jitter (0.2-0.6 ms measured) and stalls during other presets'
    loads (up to about 8 ms, `docs/modulation.md`).
  - *Scheduled:* Euclidean (`midi.at` 8 times, `schedule.*` 41) and Cartesian schedule
    messages ahead with `midi.at`; the output timer sends them at their time. Lua is off the
    timing path, still in the deciding path.
- **The native modulation engine** (API 9, `docs/modulation.md`) already plays step sequences
  synced to the transport at 1 kHz, but as control values (lanes, CC), not notes.
- **Output timing:** messages leave through the firmware's output queue and the JACK client's
  process callback without frame offsets, so a message lands at the start of the next period.
- **zynseq** (zynthian's sequencer) plays patterns from its own JACK callback with frame
  offsets (1920 ticks per beat; `docs/port-map-plan.md`'s sources and the zynseq analysis of
  2026-12-07). The owner's eka "roll" MIDI tool (zynthian-widgets-eka `plugins/roll`) already
  exports a captured loop into a zynseq pattern through `libseq` (`selectPattern`,
  `clearPattern`, `setStepsPerBeat`, `setBeatsInPattern`, `addNote(step, note, velocity,
  duration, offset)`, `addControl`, `addPattern(scene, phrase, channel, …)`): the reference for
  S3's zynthian side.

## 2. S1: patterns in the engine (notes without Lua per step)

A pattern object in the `modulation` module (an Anton extension), played by the engine from the
same 1 kHz path as the LFOs, phase-locked to the transport (the join and stalled-tick handling
come with it).

```lua
local p = modulation.pattern{
    steps = 16, division = "1/16", swing = 0.0,       -- length, step, swing
    channel = 1, device = 1,                          -- or target = { device=, port= }
    notes = { {step=1, note=36, vel=110, gate=0.5}, … }, -- or per-step tables below
    -- per step: note, velocity, gate (fraction of a step), probability (0..1), ratchet (1-4),
    -- offset (micro timing, -0.5..0.5 step), tie
    transpose = 0, octave = 0, mute = false,
}
p:set{ step = 5, note = 43, probability = 0.6 }      -- edit one step
p:fill(modulation.euclid{ hits = 5, steps = 16, rotate = 2 }) -- generators
p:stop(); p:start(); p:position()                    -- position for the scope
```
- **Generators:** `modulation.euclid{hits, steps, rotate}`, `random{density, seed}`,
  `arp{notes, mode, octaves}` (held notes from the source's input), all returning step data, so
  a preset's Lua only (re)fills patterns when a control changes.
- **Probability, ratchets, micro timing** are drawn per step in the engine (seeded, so a
  pattern is reproducible), the "probabilities are a big thing" direction.
- **Notes off:** gates end in the engine; a stop, an unload or a transport stop sends the
  pattern's note-offs (no hanging notes); `midi.at`'s held messages are reused where they fit.
- **Per context:** patterns belong to their source, are torn down with it, and send through its
  owner tag (its JACK client, the port map).
- **State:** patterns are built by the preset's script at load from its control values, like
  modulations: not in the electra-state.
- **Lua callbacks at a low rate** for the UI (the playing step) and an `onStep` hook at most per
  step for presets that want to react (still off the timing path).
- **Presets:** an Anton version of a step sequencer and a Euclidean drummer in
  `presets/Sequencer/` (zynthian's MIDI Tool → Sequencer category), using S1; they replace
  nothing third-party.

## 3. S2: sample-accurate MIDI out from the JACK callback

- Every outgoing message gets a **time**: the engine's patterns and modulations stamp the exact
  time of their event, `midi.at` its scheduled time, and anything sent "now" the current time.
- The library's JACK process callback renders the queue for the period: each message at its
  frame (`jack_midi_event_reserve(buffer, frame, …)`), as zynseq does; late ones at frame 0.
  The firmware's own output timer stays for the unit's ports (DIN, USB) and the standalone.
- **Lookahead:** the engine computes events a little ahead (e.g. 2 periods or 10 ms) into a
  lock-free ring the JACK thread reads, so the firmware thread's load stalls don't reach the
  output.
- **Resolution:** 14-bit CC pairs and NRPN for modulations whose target takes them (the engine's
  parameter targets already know their message type), coalesced per parameter per period.
- **Routing caution** (the zynseq analysis): a zynthian MIDI-learn binding on the same CC diverts
  it to Python, and zynseq's router input copies everything into Python's UI ring; Anton's
  outputs go to the chain through its own ports (the port map), which avoids both.
- **Measure:** `tests/modulation_bench.py` and a note-timing variant: onsets against the frame
  grid (target: within the period's frame, ≤ 1 sample of the scheduled time), idle and during
  another preset's load.

**Status (2026-12-16, the core: steps timed in transport frames).** The lag the owner measured
(the notes a constant two JACK periods behind the transport on jackd2, three on pipewire: 64 ms
at 1024 frames) was not how notes left (the timed output already wrote them at frame offsets)
but when they were made: the follower turned the transport into MIDI clock pulses, the pulses
reached the engine through the firmware's input and main loop, and a step was made from its
pulse's arrival. Built (docs/patterns.md "Timing"):
- one abstract transport input, a position at a frame (`host/bsp/hosttransport.h`), fed by the
  JACK clients each cycle (the first in a cycle computes it, every client takes the same one;
  the follower makes its MIDI clock from it) and by a simulated backend for the tests; the LV2
  backend (docs/lv2-plugin-plan.md P1) feeds `time:Position` into the same input;
- the engine's patterns make their steps ahead from it (the anchor: the position at a time, the
  tempo, a generation renewed by every start, stop and relocation), each note stamped with its
  beat and generation;
- the JACK callback places a note where its own cycle's transport reaches the beat (a tempo
  change reschedules it), drops a note on made for a position left (a stop, a relocation),
  plays what was due before the change; jackd2's starting cycle makes even a roll's first
  steps land on the grid.

Measured (the Arch VM, jackd2, `pattern_test.py --jack`): the latency 0.000-0.005 ms (was 42.77,
10.78, 5.44 ms at 1024, 256, 128 frames), every note within 0.013 ms (a frame is 0.021 ms) of the
grid, also after a tempo change, a relocation and a continue, and during loads. On MIDI clock
(an external master, `ANTON_TRANSPORT_MIDI`) the transport locks onto the pulses' arrivals (their
JACK frames) and the steps are made ahead from the predicted pulses, two periods earlier than they
arrive: 43.02 ms behind the clock at 1024 frames to 0.00 ms, the downbeat after a Start still two
periods late. Open: the modulation engine's lanes and `midi.at` on the transport frames,
14-bit/NRPN, pipewire's figures.

**Status (2026-12-23, API 21: docs/native-timing-plan.md T1, T2).** The modulation engine's
parameter targets (CC 7/14 bit, NRPN, RPN, pitch bend, aftertouch) and `midi.at`'s held messages
are made ahead to the MIDI horizon (the period and 2 ms), stamped and placed at their frames by
the source's audio thread, revised by the events that change them; 14-bit pairs and NRPN groups
at one frame; coalesced per target by its output rate (on the stamps). The lanes' own lookahead
was API 20. Still open: pipewire's figures.

## 4. S3: a pattern dumped into a zynseq clip

A first step towards zynseq playing Anton's patterns: one action exports what a source plays
into a zynseq pattern (a "clip" in the chain's sequencer cell), as the eka roll does.

- **Anton side, two sources of events:**
  - *S1 patterns* export exactly: `anton_pattern_export(rt, slot, pattern, char **json)` →
    `{"stepsPerBeat", "beats", "notes": [{"step", "note", "velocity", "duration", "offset"}],
    "controls": [{"step", "cc", "from", "to"}]}` in zynseq's own terms (steps, fractional
    offset, duration in steps).
  - *Any preset* (Lua sequencers too: Euclidean, Cartesian, Acid Machine) by **capture**:
    `anton_capture(rt, slot, bars, timeout_ms)` records the source's MIDI out (the port map's
    chain outputs) for N bars from the next bar line, with the transport rolling, and returns
    the events as ticks relative to the bar (the same JSON). Probability and random presets
    give one realisation, which is what a clip is.
- **zynthian side (electra-engine):** an "Export to sequencer" action on an AT processor: pick
  the bars, run the capture (or the pattern export), write the pattern with `libseq` like eka
  roll's `_write_pattern` (the chain's cell, a free pattern number, `setStepsPerBeat` from the
  pattern, notes with their offsets, CCs as `addControl` segments), assign it to the cell if
  free. Optionally mute the source afterwards, so zynseq plays it instead.
- **Later (S4, not planned yet):** a live link where edits in the preset rewrite the zynseq
  pattern, so zynseq is the player and the preset its UI; decided after S3 is used.

## 5. Steps

| Step | What | Where | Done when |
| --- | --- | --- | --- |
| S1 | `modulation.pattern`, generators (euclid, random, arp), probability/ratchet/micro timing, note-offs, teardown; two Sequencer presets | here (firmware, presets) | a 16-step pattern plays in time without Lua per step (onsets on the transport grid within 1 ms on the firmware's output timer, also during a load); tests and screenshots |
| S2 | timestamped output, the JACK callback rendering with frame offsets, lookahead ring, 14-bit/NRPN for modulations | here (library) | note onsets within one sample of their scheduled frame on JACK; bench before/after (the patterns on the JACK transport: done, §3 "Status") |
| S3a | `anton_pattern_export`, `anton_capture` (API +1) | here (library) | Euclidean captured for 2 bars gives its pattern; an S1 pattern exports exactly |
| S3b | "Export to sequencer" in zynthian, writing a zynseq pattern | zynthian-ui (electra-engine) | the exported pattern plays from zynseq in time with the transport |

S1 and S3a's capture are independent; S2 improves S1 and everything else; S3b needs S3a.

## 6. Open points

1. Pattern length and resolution limits (steps, divisions, swing) for S1, and whether
   per-step CCs ("parameter locks") belong in S1 or later.
2. The export's resolution: zynseq's steps per beat (1-24) against a pattern's division and
   micro timing (fractional offsets carry it; the roll snaps offsets < 0.03 step).
3. Capture's handling of notes crossing the loop end and of sustained notes at the start.
4. Whether S4 (zynseq as the player) replaces S1 in zynthian or both stay (Anton everywhere,
   zynseq inside zynthian).

## 7. Decisions (the owner, 2026-12-14)

- **The engine's patterns are the sequencer, everywhere:** the same presets must work in
  Anton standalone and in zynthian, so the native pattern engine gets all the features over
  time (parameter locks, more generators, …). zynseq export (S3) stays a convenience; a zynseq
  live link (S4) is not the main path.
- **S1 starts with notes:** per step note, velocity, gate, probability, ratchet (1-4), micro
  timing, tie; up to 64 steps; divisions 1/1 … 1/32 including triplets and dotted; swing.
  Parameter locks (per-step CCs) come after S1.
- **First presets:** a step sequencer and a Euclidean drummer in `presets/Sequencer/`.
- **Before S1:** look into the TSan join check (a source joining a rolling transport whose
  master's tick stalls fails one check under TSan, also before recent changes): a test timing
  issue or a real race in the transport follower S1 depends on.
- **Folded into S1:** All Notes Off / All Sound Off (CC 120, 123-127) clear the engine's held
  notes (legato envelopes, arpeggiators); background sources get their `pages.onChange` /
  `events.onPageChange` callbacks (sequencer presets repaint on page changes).

## 8. S1b: step details (touch on the step widget, a detail overlay)

Asked by the owner (2026-12-14): quick access to a step's note parameters from the step widget,
rendered on top of the page like the unit's own detail views (the envelope's section picker on
a long press is the model).

**Today (S1 as merged):** Step Seq's widget only draws (a column per step, the playing step lit);
steps are edited on the Notes, Velocity and Chance pages, a control per step. The Lua API has no
way to open an overlay: the firmware's detail windows (envelope, fader, list) belong to the
built-in controls only.

**Interaction (the widget):**
- **Default, no detail showing:** a **short press** on a step toggles it on/off.
- **A long press** on a step opens **detail mode** with that step selected: the detail overlay
  shows its parameters.
- **While the detail shows:** a short press on a step selects it instead (the selection
  replaced); with the overlay's **Multi** toggle on, a short press adds or removes the step, so
  several steps are edited at once. The widget marks the selected steps.
- **Closing** the detail (its Close button, a tap outside it, the host's back button) returns to
  the default: short presses toggle again.

**The detail overlay:**
- Controls: Note, Velocity, Gate, Probability, Ratchet (1-4), Micro timing, Tie, plus Multi and
  Close. Ordinary controls with value functions, so formatters, knobs and zynthian's native
  cells all apply.
- Several steps selected: a control shows their shared value or "mixed"; a change sets the value
  on every selected step (absolute). Relative edits (each step moved by the same amount, for
  velocity and micro timing) may come later.
- Edits go into the pattern at once (`p:set{step=…}`); a sounding note that an edit removes gets
  its note-off (S1's guarantee).

**What the firmware and library need (an Anton extension):**
- **A detail page:** a page a preset marks as a detail page (hidden from page navigation), and
  `pages.showDetail(pageId)` / `pages.closeDetail()` to show it on top of the current page, as a
  framed panel over the dimmed page like the unit's detail windows. One at a time per source;
  a page switch, an unload or a restore closes it.
- **A long press as an event:** a touch event `LONG` for Custom controls (a new
  `ANTON_TOUCH_LONG` for `anton_touch_control`), so every host decides the hold time itself and
  scripts get one event instead of timing DOWN/UP; Anton's own window sends it after a hold
  (e.g. 500 ms). A Mini push held on a control could map to the same event later.
- **The page view and events:** the page view reports `"overlay": {"page": id, "bounds": …}`
  while a detail shows; a view event when it opens or closes; `anton_page_view(slot, detailPage)`
  gives the overlay's controls. Knobs and the host's encoders go to the overlay's controls while
  it is open.

**zynthian (electra-engine):** draws the overlay on top of the Grid page (its controls as native
cells in a panel), moves the encoders to it while open, sends `ANTON_TOUCH_LONG` for its own long
press on a widget cell, and closes it with the back button (`pages.closeDetail` through a call or
the overlay's Close).

**Steps:**

| Step | What | Where |
| --- | --- | --- |
| S1b-1 | detail pages, `pages.showDetail`/`closeDetail`, `ANTON_TOUCH_LONG`, page view `overlay` and events, the overlay drawn in Anton's window | here (firmware, library) |
| S1b-2 | Step Seq reworked: short press on/off, long press into detail mode, selection and Multi, the detail page | here (presets) |
| S1b-3 | the overlay in zynthian's Grid, encoders, long press, back | zynthian-ui |

**Status (S1b-1 done, 2026-12-14, branch `s1b`; the API number is given at the merge, "API
next (S1b-1)" in `include/anton.h`):**
- **Detail pages:** a page's `"detail": true` in the preset (both converters pass an editor
  project's page field through); left out of the page selection, next and previous;
  `anton_pages` and the page view's `pages` list it with `"detail":true`; Lua
  `pages.showDetail(pageId)` (`true`/`false`: no detail page, or the current page),
  `pages.closeDetail()` (`true` when one was shown), `pages.getDetail()` (a `Page` or nil),
  `page:isDetail()`, the callback `pages.onDetailChange(new, old)` (0 none: shown, replaced,
  closed, whoever did it). The state is the preset's (`Preset::getDetailPageId`), so it works on
  screen and in the background alike; one per source; closed by a page switch, a load, a
  reload, a state restore, an unload, `anton_detail_close`, a touch outside the panel, the
  page selection's button; kept when a pinned source moves off the screen and back.
- **Drawn in Anton's window** (`Windows/DetailPageWindow.h`): a window of its own, as the
  unit's detail windows: the detail page's controls and groups at their bounds in a black
  panel with a dark grey frame (their bounds together, a 10 pixel margin), the rest of the
  screen dimmed. Touches on the panel are its controls', one outside closes it; the
  knobs turn its controls of its control set (the lowest one its shown controls with an
  input are in) and return to the page when it closes. `tests/detail-page.sim`
  (`tests/fixtures/screens/detail-page.png`, `detail-page-closed.png`).
- **The long press:** the firmware's touch layer already made `LongHold` after 500 ms
  without moving (Anton's window feeds it the panel's touches), and `CustomControl` hands
  it to the touch callback: Lua's `LONG` (4) is new, `ANTON_TOUCH_LONG` (4, the name of
  `ANTON_TOUCH_LONG_HOLD`) for `anton_touch_control`. The sequence: `DOWN`, `MOVE`...,
  `LONG`, `MOVE`..., `UP`, no `CLICK` after a `LONG`. The AntonWidget item sends `Long`
  after a 500 ms hold (widget_test).
- **Page view and events:** `"overlay"`: `null` or `{"page","name","bounds","cell","span",
  "controlSetId"}` in every page view (the cells on the page's own grid: the detail page's
  view has its controls with their cells, the panel covering them); the knobs: the current
  page's view names none while a detail shows, the detail page's view names its controls;
  `anton_turn_pot`, `anton_touch_pot`, `anton_switch_pot` and the hardware knobs turn them,
  `anton_set_active_value`/`step_active_value` take them. `ANTON_VIEW_OVERLAY` (7): arg 1
  open, 0 closed, page the detail page; one per change, a close before the `PAGE_SWITCHED`
  of the switch that closed it. `anton_detail_close(rt, slot, timeout_ms)` (a back button;
  `ANTON_EREFUSED` when none shows). zynlibs/anton/anton.py: the constants, `detail_close`.
- **Tests:** `tests/fixtures/detail` (STEPS: CLICK toggles, LONG opens the detail page
  STEP: NOTE with a value function and a formatter, VELO, GATE, a CLOSE pad;
  `anton_test.py` `test_detail_pages`: background and on screen, the events, the overlay's
  views, the knobs there and back, the closes); the sim; widget_test's held press; the
  fuzz api target loads the fixture into slot 9 and closes its detail after each input.

**What S1b-2 (Step Seq, presets) needs:** a detail page in `tools/presets/` (marked
`"detail": true` in the generated project's pages) with Note, Velocity, Gate, Probability,
Ratchet, Micro timing, Tie, Multi and Close as ordinary controls laid out in one control set
(two rows: twelve knobs) where the panel should be; the widget's touch callback: `CLICK`
toggles a step while `pages.getDetail()` is nil, selects (or with Multi adds/removes) while
it is not; `LONG` selects the step and calls `pages.showDetail`; the detail controls' value
functions write `p:set{step=…}` for every selected step, and the step's values are put into
the detail controls (`setValue` without feedback loops, "mixed" via a formatter) when the
selection changes; Close calls `pages.closeDetail()`; the widget marks the selection and
clears it when `pages.onDetailChange(0, page)` says the detail closed (a tap outside, the
host's back button, a page switch). Guard with `if pages.showDetail then` for the unit.

**Status (S1b-2 done, 2026-12-15, branch `s1b2`; presets only, no firmware or library
change):** Step Seq (`tools/presets/step_seq.lua`, `tools/make_presets.py`; presets/README.md
"Step details"):
- **The detail page "Step"** (`"detail": true`; the mk2's page 4, the Mini's page 7): Note,
  Velocity (0: a rest), Gate (0: the pattern's Gate, "Pat 50%"; 1-100 %), Probability,
  Ratchet (1-4), Micro (-50..50 % of a step), Tie (Off/On), Step (the step shown: the
  selection's cursor, "7 (2 sel)"), Multi, Close. The mk2: rows 3-4 (control set 2: knobs
  1-8 and 11-12) and a copy of the widget (control 99) in rows 5-6 under them, so the
  panel holds the widget and a tap on a step is the panel's (Anton's window closes the
  detail on a touch outside the panel, which the page's own widget would be); the Mini:
  the eight knobs, Multi and Close on context buttons 1-2. New per-step values behind them:
  a step's own gate and its tie (`130 + i`: gate + 128 when tied) and micro timing
  (`150 + i`), hidden stores on Chance (mk2) / Chance and Setup (Mini); the pattern's
  steps get `gate`, `offset` and `tie` from them.
- **The widget's touches** (both layouts' widgets, the copy too): `CLICK` toggles a step
  while no detail shows, selects it while one does (Multi on: adds it, or removes it while
  another stays); `LONG` selects the step alone and `pages.showDetail`s the page (while
  one shows: as `CLICK` without Multi); a detail shown by someone else (a script, a host)
  with nothing selected selects the Step knob's step. The widget marks the selection (the note's name in
  green, a bar under it; the cursor a second bar), and on the Mini with no detail
  Chance's step as before.
- **The Mini's long press:** a push held 500 ms on a step's knob (Notes, Vel, Chance's
  Step) opens the detail with that step (`schedule.after`, cancelled by the letting go); a
  short push toggles the step when let go (it did at the push). In the detail the Step knob
  turned selects that step (Multi on: moves only the cursor) and pushed adds or removes
  it; a push on Tie toggles it. Chosen over a context button "Edit" because the buttons
  are full (Random, Clear, Prev, Next) and a held push names the step itself; a firmware
  `LONG` for held pushes would replace the script's timing (TODO "Later").
- **Values:** the selection's values are put into the detail's controls (`parameterMap.set`)
  when it changes; a value function ignores the value the script put there (`shown`), so
  nothing is written back; a control whose steps differ shows "mixed" (its formatter; the
  value set to another and back so the label is formatted again). A change: the value on
  every selected step (absolute: the step pages' controls, the stores) and `p:set{step=i}`
  at once for each; the next `onParam` sets the whole pattern as before.
- **Closing:** Close (pressed or pushed), a tap outside, `anton_detail_close`, a page switch:
  `pages.onDetailChange(0, page)` clears the selection; a tap toggles again. Multi stays as
  set.
- **Without the extension** (`pages.showDetail` nil): a tap toggles, `LONG` is ignored, a
  Mini push toggles at once. Paints stay pure (they read Lua tables and parameters only).
- **Tests:** `presets_test.py` `test_step_details` (a probe appended to a copy logs the
  pattern's `p:get` steps and `p:render`'s notes; with `--jack` the notes played),
  `tests/presets.sim` (`presets-step-seq-detail`: the detail with two steps, "mixed";
  `presets-step-seq-mini-detail`; the page as before after a tap outside), the page views
  re-recorded (only Step Seq's changed: the new page, the stores, `hasTouchCallback`).

**Status (Steps pages, 2026-12-15, branch `steppads`; presets only, no firmware or library
change):** asked by the owner: "toggle a single note slot, with long press opening the menu,
so that it could be mapped by an 8x8 pad controller to make a hw step sequencer mode". Step
Seq (presets/README.md "Step Seq's Steps page", "Step Seq's pads for a host"):
- **New first pages:** the mk2's **Steps** (page 1: sixteen pads in rows 1-3, six a row,
  controls 171-186; Length and Division in the two cells after them; a second widget, 91,
  in rows 4-6); the Mini's **Steps 1-8** and **Steps 9-16** (pages 1-2, two rows of four,
  controls 471-486: a row of eight on an 8 x 8 grid each). The other pages moved on: the
  mk2's Notes 2, Velocity 3, Chance 4, the detail page Step 5; the Mini's Notes 3-4, Vel
  5-6, Chance 7, Setup 8, Step 9 (its Multi and Close buttons 332, 333, as the context
  buttons of eight pages take 300-331).
- **The pads:** momentary pads (`onStepPad`, a parameter each, 171-186), so the value
  function sees the press (1) and the letting go (0) from every input: a touch in Anton's
  window (`PadControl`: on at the touch, off at its end), a host's `anton_set_value` 1 then
  0, a knob. A tap toggles the step (`ON + i`, the On pads' and the widget's); held 500 ms
  (`schedule.after`, the Mini's `HOLD_MS`) it opens the detail with that step; while the
  detail shows a press selects (Multi: adds, removes). Each pad and each knob holds its
  own press (several down at once). Two findings: value functions run in the parameter
  map's repaint pass with the last value only, so a press and its letting go within one
  pass arrive as a lone 0: taken as a tap; and a touch held until the detail opens ends on
  the panel, not on the pad (its value stayed 1, the next press no change): the script lets
  the pad go (`setParam` 0) when the hold opens the detail. The Mini's pushes on the pads
  (switch callbacks) and on the step knobs share the same press logic; while the detail
  shows, a push on a step's knob (`anton_switch_control`) selects too.
- **The state:** the pad's colour (`control:setColor`, set only when it changes):
  `F49500` on, `5A5A5A` off, `262626` past the length, `03A598` selected while the detail
  shows; the page view's `"color"`. A colour change of the current page gives
  `ANTON_VIEW_CHANGED` (the ten-a-second poll for a source off the screen); one on another
  page gives none, but every state change comes with a value event (the step's On: the mk2's
  control 33 + i - 1, the Mini's store 294 `on<i>`; Length; the detail's controls). No
  playhead on the pads: it would be two colour changes a step, a page view re-read by every
  host at the step rate (up to 16 a second at 1/32, 120 BPM); the widget shows it.
- **The panel** (mk2): rows 4-6, the widget's copy in row 4 (one row high: drawn compact,
  no title), the controls in rows 5-6 (control set 3: knobs 1-8, 11, 12 as before). Over
  Steps the pads stay uncovered (a host's pad presses select while it shows, the panel
  stays: `test_step_pads`); over Notes it covers the page's widget, the copy takes the taps.
  In Anton's window a touch outside the panel closes it (`DetailPagePanel::onTouchDown`)
  and does not reach the pad below, so on the screen the steps are chosen on the panel's
  widget. The Mini's detail page covers its whole grid, as before (no touch on a Mini).
- **Tests:** `presets_test.py` `test_step_pads` (both layouts: tap, a press let go at once,
  the colours in the page view and `ANTON_VIEW_CHANGED`, Length, hold with the detail
  opened and the pad let go, the panel's rows, presses selecting with the detail open,
  Multi adding and removing, the close, the Mini's push on a pad, without the extension;
  with `--jack` a step turned off by its pad silent, one turned on playing); the existing
  tests moved to the new page numbers; `presets.sim` (`presets-step-seq`: the Steps page,
  `presets-step-seq-detail`: the detail over it, held on pad 3; `presets-step-seq-notes`;
  `presets-step-seq-mini`: Steps 1-8, `presets-step-seq-mini-detail`: a held push on pad
  1); `tests/fixtures/presets-pages` re-recorded (only Step Seq's changed).

**The Mini's Multi (2026-12-15, branch `steppads`, the owner: "instead of the 'Random'
button it should be used for Multi: then tap a few items, then long press to open the
menu, or Clear to clear the selected ones at once"):** the Mini's context button 1 is Multi
on every page (a toggle of parameter 197, the detail page's Multi too). With it on and no
detail showing, taps on the steps (pads, knob pushes, the widget) pick them (`pickStep`,
the pads `03A598`, the widget's marks); a hold opens the detail with the picked steps and
the held one; Clear turns off only the picked ones and keeps them picked; closing the
detail keeps the selection while Multi is on; Multi off drops it. Random moved to a pad on
Setup (control 297, row 2 cell 3, over the hidden On store). The mk2 keeps its behaviour
(`picking()` is the Mini's only). `test_mini_multi` in `presets_test.py`.

**What S1b-3 (zynthian, electra-engine) needs:** read `"overlay"` of the current page view
(and react to `ANTON_VIEW_OVERLAY`): draw the detail page's controls (`anton_page_view(slot,
overlay.page)`) as native cells in a panel over the Grid page at `overlay.cell`/`span`
(dimming the rest), move the encoders to the panel (its view's `knobs`; `anton_turn_pot`
already goes there), send `ANTON_TOUCH_LONG` after its own long press on a widget cell (no
`CLICK` after it), and close it with the back button through `anton_detail_close`; on the
close event put the page's cells back. The panel's touches: a cell's own (native cells
set values, widget cells forward `anton_touch_control` as on the page); a touch outside
calls `anton_detail_close`. Step Seq (S1b-2) adds nothing new to this: its detail page's
view has a widget cell (the steps, row 4 above the controls: its taps forwarded as the
page's widget's select steps), Multi and Close are pads, the rest knobs; on the Mini layout
the held push is the host's switch down, a hold, and up (`anton_switch_pot`), as any push.

**Separate, for built-in envelopes:** zynthian draws a single-cell envelope (WAVE's `adsr`/`ar`)
as an envelope with its active section lit; the encoder turns the active section, a push or long
press opens a section picker that calls `anton_set_active_value` (or steps with
`anton_step_active_value`). Today such a cell shows only the active value, the other sections
are unreachable from zynthian.
