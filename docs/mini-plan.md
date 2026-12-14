# The Electra One Mini's presets

Status: steps 1-3 built (2026-12-14, branch `mini`); what is left is zynthian's (below).

The Electra One **Mini** is 800 x 480 with a 4 x 2 control grid per page, 8 push encoders,
four context buttons under the grid, MENU and CONTEXT, and no touch. Its presets come from
the editor as projects (`.eproj`) with a `mini-4x2` layout: 24 slot ids a page in 6 bands
of 4 (a label band, control row 0, a label band, control row 1, a label band over the
buttons, the four context buttons). Many community presets are Mini-only (Send LFO, Chord
Arp, Key Zones, Mixed Controls); Euclidean, HARP and CARTESIAN carry both an mk2 and a Mini
layout.

Anton runs the mk2's firmware. It now keeps a Mini preset a Mini preset: the firmware knows
the device, the page view reports the Mini's grid, and a host (zynthian's Grid) can lay a
Mini source out natively, 4 x 2 a page.

## 1. The converters

`tools/eproj_convert.py` (`mini_bounds`, `mini_place`, `mini_pot`, `project_is_mini`) and
its C++ port `host/linux/eproj.cpp` (statement by statement; `tests/presetfiles_test.py`
compares their files byte for byte):

- **The layout chosen**: `--layout auto|mk2|mini` (`auto`, the default: the mk2 layout when
  it has controls, else the mini one, as before). `tools/load_preset.py --layout`,
  `build/presetfiles load --layout`, `build/anton --load FILE --layout L`, the control port's
  `load FILE [SLOT [LAYOUT]]` and the library's `anton_source_layout` (below) pass it on.
- **A Mini preset**: the mini layout's preset says `"targetDevice":"mini"` (an mk2 layout's
  `"mk2"`, as the editor's download). The firmware reads it (`Preset::isMini`).
- **Placement on this screen**: as before, the Mini's pixels scaled by 1024/800 x 565/440
  (controls 175 x 122 at x 20 + 196 c, y 36 + 162 r; labels at y 14 + 162 r; the buttons
  117 x 51 at x 277 + 130 c, y 363). Anton's own screen shows the Mini's page stretched;
  zynthian draws its own Grid from the page view, so the scaled bounds only have to be
  readable back (they are: `MiniLayout::cellOf`).
- **vspan**: a control is taller by 162 a vspan (Chord Arp's Overview covers both rows); a
  label 16 high, or 162 vspan - 9 when it frames rows (Mixed Controls' "Faders"). A control
  in a label band is skipped, as in the mk2 layout (it used to crash both converters).
- **Pots: the Mini's own numbers**, kept in the preset: 1-4 the upper row, 5-8 the lower
  row, 9-12 the context buttons. A tile's own `inputs` are kept as written (Euclidean's,
  CARTESIAN's, HARP's are Mini numbers already); a tile without gets knob 4 r + c + 1, or
  9 + c on a context button. One control set (`controlSetId` 1).
- **The older format** (schemaVersion 2): a Mini project (its `layout`'s `targetDevice`,
  or `tagetDevice` as the editor once spelled it - Mixed Controls -, else its own
  `targetDevice`) is placed on the Mini grid (24 slots a page) by the rules above, its stale
  bounds compared in the Mini's pixels, and says `"targetDevice":"mini"`. `--layout` does
  not change an older project (it has one placement).

### Why the preset keeps the Mini's pot numbers

A Mini preset's script was written for the Mini: its knob callbacks read `event.id` (HARP
tells knobs 2-4 apart by it), its switch callbacks are on the context buttons' pots 9-12
(Euclidean's PAGE, CARTESIAN's TRANSPORT), `control:setPot` names Mini pots. Renumbering the
pots in the file would break each of these; a preset the editor downloads for the Mini has
these numbers too. So the numbers stay, and the firmware maps its own hardware instead.

### The knobs on Anton's screen (`Model/MiniLayout.h`)

The scaled layout puts the Mini's upper row where the mk2's first knob row is and the lower
row where its second is; the hardware knobs follow (counted from 1):

| hardware knob | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Mini pot | 1 | 2 | 3 | 4 | 9 | 10 | 5 | 6 | 7 | 8 | 11 | 12 |

That is the Mini's 8 knobs as the mk2's set-1 knobs (upper row 1-4, lower row 7-10); the
knobs the Mini has no knob for (5, 6, 11, 12) are its context buttons. The context buttons'
pots are **switches only**: a turn or a touch reaches nothing (hardware knob, `14 53`,
`14 54`, `anton_turn_pot`, `anton_touch_pot`: acknowledged, nothing done), a push reaches
the control's `setSwitchCallback`. The firmware does this in `PotBroadcaster`'s layout
(`knobChange`/`knobTouch*` for the hardware tasks, `isTurnable` for every turn and touch),
set for the preset on screen (`MiniLayout::installKnobLayout`). Everything that counts pots
in the preset's own numbers - the page view, `14 53`/`14 54`, the library's pot calls, Lua -
uses the Mini's numbers for a Mini preset unchanged.

## 2. The page view (`02 52`, `anton_page_view`)

Every page view ends with `"grid"` and `"buttons"`; an mk2 preset's are
`{"columns":6,"rows":6,"device":"mk2"}` and `[]`. A Mini preset's (the fixture,
`tests/fixtures/mini/mini-test.eproj`, abridged):

```json
{"version":1,"projectId":"mini-test","page":{"id":1,"name":"MAIN"},"controlSetId":1,
 "row":1,"selectedControlId":0,"pages":[{"id":1,"name":"MAIN","hidden":false},
  {"id":2,"name":"SECOND","hidden":false}],
 "controls":[
  {"id":1,"type":"fader","name":"LEVEL",…,"bounds":[26,46,224,157],
   "cell":{"row":1,"column":1},"span":{"columns":1,"rows":1},
   "inputs":[{"potId":1,"valueId":"value"}],…,"hasSwitchCallback":false,"button":0},
  {"id":3,"type":"custom","name":"SCOPE",…,"bounds":[527,46,475,365],
   "cell":{"row":1,"column":3},"span":{"columns":2,"rows":2},
   "inputs":[{"potId":3,"valueId":"a"},{"potId":8,"valueId":"b"}],…,
   "hasPotCallback":true,"hasTouchCallback":false,"hasSwitchCallback":true,"button":0},
  {"id":5,"type":"list","name":"WAVE",…,"cell":{"row":2,"column":1},…,
   "inputs":[{"potId":5,"valueId":"value"}],…},
  {"id":9,"type":"pad","name":"RUN",…,"bounds":[355,466,150,65],
   "cell":{"row":3,"column":1},"span":{"columns":1,"rows":1},
   "inputs":[{"potId":9,"valueId":"value"}],…,"button":1}, …],
 "groups":[{"id":100,"name":"OSC",…,"cell":{"row":1,"column":1},"span":{"columns":2,"rows":1}},
  {"id":102,"name":"TRANSPORT",…,"cell":{"row":3,"column":1},"span":{"columns":4,"rows":1}}, …],
 "knobs":[{"potId":1,"controlId":1,"valueId":"value"},{"potId":2,"controlId":2,"valueId":"value"},
  {"potId":3,"controlId":3,"valueId":"a"},{"potId":4,"controlId":null,"valueId":null},
  {"potId":5,"controlId":5,"valueId":"value"},{"potId":6,"controlId":6,"valueId":"value"},
  {"potId":7,"controlId":null,"valueId":null},{"potId":8,"controlId":3,"valueId":"b"},
  {"potId":9,"controlId":9,"valueId":"value"}, …,{"potId":12,"controlId":12,"valueId":"value"}],
 "grid":{"columns":4,"rows":2,"device":"mini"},
 "buttons":[{"slot":1,"controlId":9,"potId":9},{"slot":2,"controlId":10,"potId":10},
  {"slot":3,"controlId":11,"potId":11},{"slot":4,"controlId":12,"potId":12}]}
```

- **Cells** count in the Mini's grid, 1-based as the mk2's: read back from the live bounds
  (`MiniLayout::cellOf`: the bounds in the Mini's pixels, the cell the top left corner is
  nearest, the span the size covers), so a script's `setBounds` shows, as on the mk2. No
  extra field in the preset: the scaling is exactly invertible for the editor's places and
  close enough for hand-placed ones.
- **Context buttons**: row 3, below the 2 rows of the grid (a host that ignores them gets
  a row of buttons under the grid); a control there has `"button"` 1-4 (every other
  control 0); `"buttons"` lists the four slots with the control in each (a shown one before
  a hidden one; `null` for none) and its pot (9-12). A label over the buttons (the label
  band at y 338) is a group in row 3.
- **Pots** in `inputs` and `knobs`: the Mini's (above). Twelve `knobs` entries, as for
  the mk2; 9-12 are the buttons.
- **`hasSwitchCallback`** (every preset): the script set `setSwitchCallback`.
- `anton_pages` gains `"device":"mk2"|"mini"`, so a host knows a source's grid before it
  asks for a page.
- The structure hash and `ANTON_VIEW_CONTROLS_CHANGED` are as before (the device does not
  change while a preset runs).

## 3. Knob pushes

`control:setSwitchCallback(fn)` used to be accepted and never called. A knob push now
reaches it: `fn(control, event)` with the knob events' table (`type` 1 pressed, 3
released; `id` the pot, zero based; `valueId` that input's value; `delta` 0), as the mk2's
firmware hands it over and the scripts read it (Euclidean, HARP: "1 pressed, 3 released").
The control is the one the knob turns now (the page view's `knobs`), on screen or in the
background. Nothing else happens: no value changes (a pad on a context button is pressed as
any pad, `anton_set_value`).

- **Library** (API 11): `anton_switch_pot(rt, slot, pot, down, timeout_ms)`, pot 1-12 in
  the page view's numbering. A separate call rather than a flag on `anton_touch_pot`: a
  touch and a push are different events on the hardware (Euclidean's comments say so) and a
  host has both. ANTON_OK also when no control with a switch callback is on the knob.
  Python: `anton.switch_pot(slot, pot, down)`.
- **Control port**: `potSwitch N 0|1`, N the hardware knob as `pot N` counts it (a Mini
  preset's context buttons are knobs 5, 6, 11, 12; `rawpotSwitch` past the compact panel's
  encoder map); the sim scripts use it as any command.
- No SysEx for it yet (`14 53`/`14 54` have none; a `14 57` would be the place).

## The layout of a dual project: `anton_source_layout`

`anton_source_layout(rt, slot, "auto"|"mk2"|"mini")` (API 11) sets which layout the next
`anton_source_load` of an `.eproj` into that slot places; it stays with the slot until set
again (NULL is "auto"). A per-slot preference before the load keeps `anton_source_load`'s
signature (zynthian's engine calls it from several places) and needs no source; a state
restore needs nothing, since a state carries the converted preset. A project without the
layout asked for fails to load (ANTON_EIO, "the project has no mini layout with controls").

## Tests

- `tests/presetfiles_test.py`: both converters byte for byte over data/ (Send LFO, Chord
  Arp, Key Zones, Mixed Controls and the rest), the fixtures (the Mini fixture), each
  dual project (Euclidean, HARP, CARTESIAN) also as `--layout mk2` and `mini`, synthetic
  Mini projects (explicit pots of both rows and the buttons, vspan controls and labels, a
  control in a label band, buttons with and without inputs, a second page; the older
  format's Mini projects with `tagetDevice`, with their own `targetDevice`, with an mk2
  layout), each synthetic project with every `--layout`.
- `tests/fixtures/mini/mini-test.eproj`: our own Mini project (schemaVersion 3, mini-4x2,
  explicit pots, a control over two columns and both rows, labels, the four context
  buttons, a second page, `setSwitchCallback` on two Custom controls that log their events).
- `tests/mini.sim`: its page view over `02 52` (cells, spans, pots, buttons, grid), the
  hardware knobs (7 turns the lower row's first, 5 and 6 turn nothing), `14 53` in the
  Mini's pots (9 a switch only), `potSwitch` to the callbacks (event type, id, valueId), a
  screenshot of the scaled rendering.
- `tests/anton_test.py` (`test_mini`): the same through the library, in the background and
  on screen, `anton_pages`' device, page 2's cells, `anton_source_layout`'s refusals; with
  data/, HARP's two layouts chosen and a push on its keyboard's knob 3 (its switch callback
  takes it to the Mini's first Config page).
- The staging fuzz seeds (`tests/fuzz/seeds.sh`) take the fixtures' projects, with each
  layout (`fuzz_staging`'s kind picks auto, mk2 or mini).

## What zynthian needs

- **A grid per source device**: read `anton_pages(...)["device"]` (or the page view's
  `"grid"`) and lay a Mini source out natively, 4 x 2 a page, an mk2 source 6 x 6. The
  Grid's default mode stays the owner's choice; each source is shown in its own layout.
- **Knobs per grid**: a Mini page has 8 knobs (pots 1-8, `knobs[0..7]`), one control set;
  map zynthian's encoders to them (V5: 4 encoders, two banks, or the 8 of a controller).
  Turns with `anton_turn_pot(..., ANTON_POT_KNOB_STEPS)` as for the mk2; pushes with
  `anton_switch_pot` (zynthian's encoder switches are the Mini's push encoders).
- **Context buttons**: `"buttons"` (pots 9-12) on the V5's buttons or as a pad row under
  the grid; a push is `anton_switch_pot(slot, 9..12, down)` for a control with
  `hasSwitchCallback`, and a pad there is pressed as any pad (`anton_set_value`).
- **Choosing the layout** of a dual project (Euclidean, HARP, CARTESIAN): a preset option
  that calls `anton_source_layout(slot, "mini")` before `anton_source_load` (and keep it with
  the snapshot's source).
- **Tiling Mini pages on 8 x 8 grid controllers**: every Mini page reports the same 4 x 2
  grid, so a host can tile pages side by side - e.g. 8 pages of a Mini step sequencer on an
  8 x 8 pad grid (4 x 2 each, 2 columns x 4 rows of pages), or two Mini sources on one
  controller. `anton_page_view(slot, page)` answers for any page (the knobs only for the
  current one).
- MENU and CONTEXT (the Mini's fixed system buttons) have no counterpart yet: zynthian's own
  menu and back buttons are the natural ones.

## Left open

- MENU and CONTEXT as inputs (a page menu, the context button's long press).
- A SysEx for the push (`14 57`) for hosts over the surface link.
- A Mini `.epr` downloaded from the editor (Mini pixels, not scaled): the firmware would
  have to scale it at load; the converters only make scaled ones.
- `control:setSlot` in a Mini preset counts the mk2's slots (a Mini script's slot numbers
  land elsewhere).
- Anton's own window draws a Mini preset stretched over the mk2 screen (a letterboxed
  800 x 480 rendering would look like the Mini).
