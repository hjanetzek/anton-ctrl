# Surface link: a generic 6×6 page surface between controllers

Status: built on both sides and tested end to end (2026-11-22, §6b). Context: a Maschine JAM (or any controller with a
grid and encoders) running DrivenByMoss should be able to switch from its own DAW modes to
being the control surface for the Electra One pages. An Electra One (Anton here, or a real
unit) can be connected to the same DAW through the DrivenByMoss Electra controller at the
same time. Of the options discussed (A: a link between two controller instances, B: the
surface drives the emulator directly, C: shared page definitions without a link), the owner
chose **A**, made **generic**: nothing in the link knows "Electra One" or "JAM".

## 1. Roles

- **Provider:** owns a page model and executes input. First instance: DrivenByMoss's Electra controller
  (its mixer, sends, devices, EQ, transport and session pages). Later
  any controller with pages, and possibly the emulator itself (§7).
- **Surface:** renders the model and sends input back. First instance: a JAM mode; then
  any controller with at least a 6×6 grid and some encoders (Launchpad plus encoders,
  Push, APC, …).
- One provider, any number of surfaces. A provider without surfaces works as today. A
  surface without a provider shows "no provider" and keeps its own DAW modes.

## 2. Model (provider → surfaces)

Sent as a snapshot when a surface attaches and on page switches, then as changes.

| Field | Meaning |
| --- | --- |
| `page` | index, name |
| `pages` | count and names (for a page selector) |
| `slots[36]` | the 6×6 grid, row-major, stable ids within a page |
| `slot.type` | `fader`, `list`, `pad`, `relative`, `empty` |
| `slot.name`, `slot.color` | label; RGB (the surface maps it to its palette) |
| `slot.value`, `slot.valueText` | normalised 0..1; the text as the provider formats it |
| `slot.steps`, `slot.on` | discrete types: number of steps; pad state |
| `slot.enabled` | greyed out or not |
| `rows` | 6 rows, grouped as 3 control sets (rows 1/2, 3/4, 5/6) |
| `activeRow`, `selectedSlot` | which row the encoders drive; which slot the main encoder fine-tunes |
| `extras` (optional) | provider-defined values for encoders beyond 6 (e.g. selected track volume, master) |

## 3. Input (surface → provider)

| Message | Meaning |
| --- | --- |
| `slot.turn(id, delta, fine)` | turn a slot's value; delta in provider steps (the provider applies range and acceleration, so every surface behaves the same) |
| `slot.press(id)`, `slot.release(id)` | pads, list cycling, "select this slot" |
| `slot.touch(id, on)` | encoder touch (for touch-sensitive encoders) |
| `row.select(r)` | make row r (1–6) the active row |
| `page.select(n)`, `page.next()`, `page.prev()` | page navigation |
| `selected.turn(delta, fine)`, `selected.reset()` | the main/fine encoder on the selected slot |
| `extra.turn(i, delta, fine)` | encoders 7, 8, … if the provider offers extras |

The surface decides the gesture mapping. A suggestion for a JAM:
- grid centre 6×6 = the slots (press selects, shows the colour and value);
- the outer columns = row selectors and page switching;
- strips 1–6 = the encoders of the active row, strips 7–8 = extras or a value meter;
- the main encoder = `selected.turn`.

## 4. Capabilities (surface → provider, on attach)

- grid size (at least 6×6);
- number of encoders, and whether they're touch-sensitive;
- whether there's a main/fine encoder;
- colour depth (RGB, a fixed palette, mono).

The provider may adapt: no row selection needed with 36 encoders, extras only if
encoders > 6.

## 5. Mechanics (in the DrivenByMoss core)

- **A process-wide registry:** `surface_link.provide(name, provider)` and
  `surface_link.attach(name, surface)`. Bitwig loads the controllers into one JVM, with the
  same native library; the Python hosts and Zynthian run several controllers in one
  process anyway, so the instances can find each other.
- **Two queues, one per direction.** Each side drains its queue on its own tick, under its
  own lock. Neither side ever calls into the other instance directly, which avoids
  deadlocks between the two hosts' threads.
- **Explicit states:** provider missing, attached, detached (provider or surface unloaded,
  or a restart). Either side may start first. A detach makes the surface fall back to its
  own modes.
- **Versioning:** a protocol version in the attach handshake. Unknown fields are ignored.

## 6. What the Electra One side needs

Values, names and colours already reach the Electra One through the DrivenByMoss preset and its
SysEx/Lua path. New are the row and the selection:

1. **The active row, settable from outside.** In the emulator's compact panel
   (`--panel compact`, `host/linux/panelmux.cpp`) the odd/even half within a control set is
   host-only state today. When a surface sends `row.select(r)`, the provider has to tell
   the Electra One. Proposal: a small Lua/SysEx extension, e.g. `rows.setActive(r)` / a SysEx
   command, that the provider sends (or the DrivenByMoss preset's Lua calls). The emulator
   applies it to the firmware (the control set) and to the host's half (the encoder mux,
   the row marker and the lit row button). A real Electra One applies the control set and
   ignores the half. Alternative: make "active row" a firmware concept (control set plus
   half).
2. **The selected slot shown.** A per-slot highlight for the slot the main encoder
   fine-tunes, set the same way (Lua/SysEx). Drawn by the front end, like the row marker
   (`--rows marker`), or as a firmware highlight.
3. **Reporting back** (optional): when the user changes the row or page on the emulator
   itself, the provider should learn about it, so the surfaces follow. The firmware
   already sends page and control-set events (`events subscribe`). The half would need a
   new event or a Lua callback.

## 6a. Variant: a provider over the Electra One's standard SysEx API

Besides the link between two DrivenByMoss instances, a provider (in the DrivenByMoss core,
or a surface on its own) can talk to the Electra One's CTRL port directly with the firmware's
existing SysEx API (`firmware-mk1/SYSEX-API.md`). That works with a real Electra One as well as
with the emulator, and with any preset, not only DrivenByMoss's.

| Need | Message (exists today) |
| --- | --- |
| Page layout: controls, positions, names, colours, overlays, pages | `02 01`: fetch the loaded preset (JSON) |
| Page and control-set changes | events `7E 06` page switched, `7E 07` control set switched (subscribe with `14 79`) |
| Knob touch, buttons, screen touch, windows | `14 79` flags: e.g. `7E 0A` pot touched |
| Switch page / control set | `09 0A [page]`, `09 0B [set]` |
| Set a control's value, name, colour, visibility | `14 07 [id lsb] [id msb]` (live) |
| Override a value's text | `14 0E [id lsb] [id msb]` |
| Hardware-button functions | `08 13` instrument commands (`switchPage`, …) |
| Anything else | `08 0D`: a line of Lua, e.g. `controls.get(id):getValue():setValue(v)` |
| Values the user changes on the device | they go out as the controls' own MIDI (CC/NRPN) on the device ports |
| Current values of all parameters (emulator) | `02 41` → `01 41 {"version":1,"projectId":…,"parameters":[{"deviceId","messageType","type","parameterNumber","midiValue" (or null),"controls":[{"controlId","valueId","value"}]}]}` |
| Value changes from any origin (emulator) | event `7E 63` (was `7E 0D` until 2026-11-23) `{"controlId","valueId","value","midiValue","origin"}`, subscribed with `14 79 [flags] 01` (second flags byte, bit 0); at most one per value every 20 ms, the last change always sent |

Gaps (the emulator's firmware can close them; the mk2 firmware has some):
- ~~**Current values:**~~ closed in the emulator (2026-11-22): `02 41` answers with every
  parameter, its MIDI value and the control values bound to it (format in
  `firmware-mk1/SYSEX-API.md`). The mk2 answers `02 41` too, in a format not documented;
  a provider talking to a real mk2 must check what it gets.
- **Live UI state:** `02 01` returns the preset file, not what Lua changed since (names,
  colours, visibility, overrides).
- ~~**Value changes as events:**~~ closed in the emulator: `7E 63` for every changed
  control value, virtual and Lua-driven ones included, with its origin (`internal`, `midi`,
  `lua`, `modulation`, `file`). This firmware's own event: a real Electra One does not send it.
- **Input as if from the hardware:** no "turn knob N" or "touch x,y" over SysEx, only
  value setting. Buttons only as far as the instrument commands go.
- **Rows and selection:** no row half, no selected slot (§6).

With `02 41`, a value-change event and the row/selection extension, this variant needs
nothing beyond the standard API. It could also be the provider side of the generic link
(§5), fed from the Electra One instead of from DrivenByMoss's own pages.

## 6b. The contract for rows and selection (agreed with the DrivenByMoss side)

Status: agreed 2026-11-22 with the DrivenByMoss session ("dbm-surface-link"); implemented
in the emulator on 2026-11-22 (firmware `8d29d7f` on `electra-host`; the host's compact
panel follows the firmware's row). Implementation notes:
- The selection's highlight is a frame the firmware draws around the control (two pixels,
  `#30A0FF`), so headless screenshots, the SDL and the Qt window and `--hires` all show it.
- "The page's default control set" is read as the set the page opens on, which is what the
  firmware's control-set mode says (global: the current set; local: the page's last one;
  custom: the page's default).
- A page switch reports both events, the row even when it stays the same.
- `09 50` to a row of another set on a page that holds its control set: NACK.
- A row change that changes the set sends `7E 07` first, also when it comes from Lua or the
  device (the existing `pages.setActiveControlSet` still sends no `7E 07`, as before).
The emulator implements it in the firmware (`anton-host`), so the host's compact panel,
the row marker and the lit row button follow the firmware's state instead of host-only
state.

**End-to-end test passed (2026-11-22, reported by the DrivenByMoss side):** the JAM simulator
→ `dbm_host_alsa.py` (the JAM controller and DrivenByMoss's Electra controller in one process, drivenbymoss-rust main)
→ this emulator (84826e5 / firmware 8d29d7f, `--headless --panel compact --model mk2`).
- The `"surface"` key in the info reply is detected.
- JAM row selectors → `09 50`: the emulator's row follows (3, then 2).
- JAM slot selection → `14 51`: the 2 px frame appears around the control and stays after
  a row change.
- A row button on the emulator → `7E 60` origin 0 → the JAM's row selector lights up.
- No deviations; the interpretations in the status note caused no problems.

**Rows:** row r = 1..6; control set = ceil(r/2); half = upper for odd r, lower for even r.
The firmware keeps the active row; the control set stays what it is today, and the half is
new. `09 0B [set]` (switch control set) still works and selects the upper row of that set.

| | SysEx (CTRL) | Lua |
| --- | --- | --- |
| Set the active row | `F0 00 21 45 09 50 [r] F7`, r = 1..6 → ACK; out of range → NACK | `surface.setRow(r)` |
| Read the active row | `F0 00 21 45 02 50 F7` → `F0 00 21 45 01 50 [r] F7` | `surface.getRow()` |
| Select a slot (highlight) | `F0 00 21 45 14 51 [id lsb] [id msb] F7`, control id, 0 = none → ACK | `surface.select(id)` |
| Read the selection | `F0 00 21 45 02 51 F7` → `F0 00 21 45 01 51 [id lsb] [id msb] F7` | `surface.getSelected()` |
| Row changed (event) | `F0 00 21 45 7E 60 [r] [origin] F7` | callback `surface.onRowChange(r, origin)` |
| Selection changed (event) | `F0 00 21 45 7E 61 [id lsb] [id msb] [origin] F7` | callback `surface.onSelect(id, origin)` |

- Ids are 14-bit, 7 bits per byte, low first, as in `14 07`.
- `origin`: 0 = the device itself (panel, keys, touch), 1 = SysEx, 2 = Lua.
- The two events go out on the event port when control-set events are subscribed (the
  existing `14 79` control-set flag), right after a `7E 07` if the set changed too. A
  provider that already subscribes to `7E 06`/`7E 07` gets them without a new flag.
- A page switch resets the row to the upper row of the page's default control set, and the
  selection to none; both are reported.
- `14 51` with an id that is not a control on the current page (or not a control at all):
  NACK, the selection unchanged. A hidden control of the current page: ACK, selected, but
  no highlight is drawn while it is hidden.
- A row or selection change caused as a side effect (`09 0B`, a page switch, the reset)
  carries the origin of what caused it: `09 0B`/`09 0A` over SysEx → 1, `pages.display`
  or `pages.setActiveControlSet` from Lua → 2, a button, key or touch on the device → 0.
- Confirmed by the DrivenByMoss side (2026-11-22): 1-based rows, the reset on page switch,
  the SysEx form gated by `"surface"` in the info reply; they ignore origin-1 events to
  avoid echo loops.
- **Capability:** the info reply (`02 7F` → `01 7F`) gains
  `"surface": {"rows": true, "selection": true}` on the emulator. A real Electra One
  doesn't have the key; it NACKs `09 50`/`14 51`/`02 50`/`02 51` (unknown object), and its
  Lua has no `surface` module. Providers fall back to `09 0B` and no highlight.
- The `02 41` parameter map dump and the value-change event (§6a, being implemented) will
  use the formats electraone-cli expects (mk2), documented in
  `firmware-mk1/SYSEX-API.md` when done.

## 6c. Proposal: a generic provider for any preset (emulator extensions)

Status: proposed 2026-11-22 to the DrivenByMoss side; implemented in the emulator on
2026-11-22 (firmware `cc83c56` on `electra-host`, with B19 `3c7bb09`, the reference: `firmware-mk1/SYSEX-API.md`
"The generic provider"). Target: the mk2 emulator (`--model mk2`); these are emulator
extensions, possible upstream proposals later.

**As implemented** (the exact bytes and shapes are in SYSEX-API.md):
- `02 52` → `01 52 {"version":1,"projectId","page":{"id","name"},"controlSetId","row",
  "selectedControlId","pages":[{"id","name","hidden"}],"controls":[…],"groups":[…],
  "knobs":[…],"grid":{"columns","rows","device"},"buttons":[…],"overlay":null|{…}}`.
  `pages`: every page of the preset, live (Lua `setName`/`setHidden`), 1-based, in id order
  (added on request, firmware `5f425dc`). Per control: `id`, `type`, `variant`,
  `mode`, `name`, `color` (hex), `visible`, `controlSetId` (1-3), `bounds`, `cell`
  `{row,column}` and `span` `{columns,rows}` on the mk2 grid, `inputs` `[{potId,valueId}]`,
  `activeValueId`, `values`. Per value: `id`, `min`, `max`, `default`, `value`, `midiValue`
  (null if unset), `text`, `message` `{deviceId,type,parameterNumber}`, and `items`
  `[{value,label}]` for a value with an overlay. `knobs`: the 12 knobs of the active set,
  `{potId,controlId,valueId}` (nulls for none). Every control of the page, hidden ones and
  other sets' included. `groups` (2026-12-03): the page's groups (labelled frames and label
  bars), live (Lua's `setLabel`, `setColor`, `setVisible`, `setBounds`, `setSlot`, the spans,
  `setVariant`), in id order, hidden ones included: `id`, `name` (the label), `color`,
  `variant` (`default`, `highlighted`, `buttonlike`), `visible`, `bounds`, and `cell`/`span`
  as a control's. `grid` (2026-12-14, `docs/mini-plan.md`): the grid the cells count in,
  `{"columns":6,"rows":6,"device":"mk2"}`, or for an Electra One Mini preset
  (`"targetDevice":"mini"`, a project's mini layout) `{"columns":4,"rows":2,"device":"mini"}`:
  its cells the Mini's 4 x 2 (read back from the bounds, scaled from the Mini's 800 x 480 on
  this screen), its pots the Mini's (`inputs`, `knobs`: 1-4 the upper row, 5-8 the lower,
  9-12 the context buttons, switches only), its four context buttons row 3 below the grid,
  a control's `button` 1-4 (0 elsewhere, and in every mk2 preset) and `buttons`
  `[{slot,controlId,potId}]` x 4 (`[]` for the mk2). Per control also `hasSwitchCallback`
  (a script's `setSwitchCallback`, reached by a knob push: the library's
  `anton_switch_pot`, the control port's `potSwitch`). A host can tile a Mini source's
  pages: each reports the same 4 x 2 grid.
- `overlay` (2026-12-14, an Anton extension, `docs/native-sequencer-plan.md` §8 S1b-1): the
  detail page a script shows over the current page (`pages.showDetail(pageId)`; a page
  marked `"detail": true` in the preset, listed in `pages` with `"detail":true` and left out
  of the page navigation), or `null`. `{"page","name","bounds":[x,y,w,h],"cell":{"row",
  "column"},"span":{"columns","rows"},"controlSetId"}`: `bounds` the panel (the detail
  page's shown controls and groups together, with a 10 pixel margin, in this screen's
  pixels), `cell`/`span` the cells of the page's grid its shown controls cover (the panel's
  grid is the page's: `02 52` of the detail page gives its controls with their cells on the
  same grid), `controlSetId` the set whose knobs its controls take (the lowest any of its
  shown controls with an input is in). In every page view of the source: the current
  page's (`knobs` all null while the detail shows) and the detail page's (`knobs` its
  controls'). While it shows, `14 53`/`14 54` and the hardware knobs turn its controls, and
  `14 56` takes its controls as well as the page's; touches on the panel go to its controls,
  one outside closes it. `7E 62` follows an open and a close; the library's view events
  have `ANTON_VIEW_OVERLAY` (page, arg 1 open / 0 closed), and `anton_detail_close` closes
  it (a host's back button). A host draws the overlay on top of its page (zynthian: the
  detail page's controls as native cells in a panel over the Grid).
- `7E 62 [page id]` (1-based, as `02 52`'s `page.id`) on the event port with the
  control-set events (`14 79` bit 1), at most one per 50 ms, the last always sent; for a
  change to a control of the current page (Lua or SysEx: setVisible, setName, setColor,
  setVariant, setPot, setBounds, setSlot, value labels, overlays, ranges), or to a group
  of the current page (its label, colour, visibility, bounds, variant), a handle switch
  (`14 56`, `setActiveValueId`, the next/previous buttons), any page renamed or hidden or
  shown (`7E 62` still carries the current page's id), a control set switch, a page
  switch, a preset switch, and a detail page shown or closed over the page (`overlay`).
- `14 53 [pot] [lsb] [msb] [flags]`: one step is the panel's knob step, 1/64 of a turn (128
  of 8192 decoder counts; the window's wheel notch, the control port's `pot N 1`), a fine
  step 1/8 of that; the counts go to the PotBroadcaster as a knob reading does. What a step
  is worth is the control's: a proportional value crosses its range in 300° (~53 steps), a
  stepping one (list, pad, short range) moves one entry per 45° (8 steps).
- `14 54 [pot] [0|1]`, `14 55 {"controlId","valueId","value"|"step"|"default"}`,
  `14 56 {"controlId","valueId"|"next"|"prev"}`: as proposed; ACK/NACK.
- `7E 63` gains `"text"`, after `"origin"` (the last key).
- Lua `control:getActiveValueId()` / `control:setActiveValueId(valueId)` (returns whether it
  is active now), on the same code as `14 56`.
- `"surface":{…,"view":true,"input":true}` in the info reply.

**Deviations and readings:**
- Values have no label or name on this model (a preset's value has only its `id`): the
  `id` is the name ("attack"); `text` is what is shown.
- A list's `value` in `14 55` is an overlay item's value (as `items` and `midiValue` carry
  it), not its index; `02 52`'s and `7E 63`'s `value` stays the display value, which for a
  list is the index. A value no item has is NACKed.
- `14 55` without `valueId` sets the active value. It works for a control of any page;
  `14 56` only for one of the current page (the handle belongs to the component on screen).
  A control with one knob value: naming that value is ACKed, any other or `next`/`prev`
  NACKed.
- A relative value or control takes `step` only (`value`/`default` NACKed); a relative
  control with an absolute message sends what its knob sends (±1, or the steps when
  accelerated).
- `7E 63`'s origin for `14 53`/`14 55` is `internal`, as for a knob on the panel; a Custom
  control's own Lua `setValue` reports `lua`.
- Touch-wrapped turns (`flags` bit 1): the touch end clears the fraction carried between
  turns, as lifting a finger does; to step a list a detent at a time with wrapped turns,
  send 8 steps, or hold the touch with `14 54` around a gesture.
- `cell`/`span` come from the bounds on the mk2 grid (top-left corner, size rounded to
  cells); a control's knob is its first input's, as the firmware assigns it (an envelope
  spanning two cells still has one knob).

**How the firmware maps knobs (verified in the code).**
- A control's component is assigned exactly one knob: the first entry of its `inputs`
  (`PageView::assignPots`; `potId` 1–12 within its control set).
- Multi-value standard controls (ADSR and the other envelopes, XY pads) have one knob. It
  turns the active value ("handle"), which the knob touch plus next/previous handle
  selects (mk2: `Control:getActiveValueId`/`setActiveValueId`).
- Only Custom controls listen to several knobs (`listensToPot`): e.g. Euclidean's grid
  control declares 8 inputs, knobs 1–8.
- So the unit of input is the **knob** (cell), not the control. Cell (row r, column c) ↔
  control set ceil(r/2), knob c (odd r) or 6 + c (even r).

**Proposed SysEx (objects 0x52–0x55, free in the firmware and in electraone-cli).**
- `02 52` → `01 52 <JSON>`: **the page as the firmware sees it now** (after Lua changes):
  - page id and name, the active control set and row;
  - per control: id, type, variant, name, colour, visible, `controlSetId`, grid cell and
    span (from bounds), `inputs` (`potId`, `valueId`), the active value;
  - per value: id, label, min/max, display and MIDI value, formatted text, overlay items
    for lists;
  - per knob 1–12 of the active set: the control and value it drives (the encoder map).
  - `7E 62` "page view changed" when Lua moves, hides or renames controls, so a provider
    can re-fetch instead of reading `02 01` (the file, stale after Lua changes).
- `14 53 [pot] [delta lsb] [delta msb] [flags]`: **turn knob N by a signed delta**, exactly
  as the hardware does it (the same path as a real turn). flags: fine; with touch (a touch
  begin and end around the turn, for handle focus). The firmware does all the value math:
  ranges, steps, acceleration, overlays, relative messages, NRPN, SysEx templates, Lua
  functions and formatters. Answers ACK; the change comes back as `7E 63`.
- `14 54 [pot] [0|1]`: knob touch on or off (handle focus, knob-touch events).
- `14 55 <JSON>` `{"controlId":…,"valueId":"attack","value":…}`: **set a value to a display
  value** (`ControlValue:setValue` semantics: clamped, display → MIDI, overlays by item
  value, the control's function and callbacks run, the MIDI goes out). For absolute
  values from the surface (e.g. a fader). Or `{"controlId":…,"valueId":…,"step":±n}`.
- `14 56 <JSON>` `{"controlId":…,"valueId":…}`: **make a value the active one** (the handle).
  Plus `"next": true`/`"prev": true`.
- `7E 63` gains `"text"`: the formatted text of the value (formatter output or overlay
  label), so no provider reimplements formatters.
- Virtual and Lua-only controls: covered by all of these, since they go through the
  firmware's own control and parameter-map path.

**Mapping to the 6×6 slot model:** one slot per cell. A slot that is a knob's cell carries
the control and value that knob drives (for an envelope: the control, with its active value
named, e.g. "ENV · Attack"). A control spanning several cells occupies them; for a Custom
control with several inputs, each input's cell is a slot of its own value. The main encoder
and the selection act on the selected slot's active value; next/previous value via
`14 56`.

**Compared with `08 0D` + `parameterMap.set`:** that works for parameter-mapped values,
but the provider has to replicate the display ↔ MIDI math, overlays, steps and formatters,
and knob turns don't behave like the hardware. The pot-turn path gives the hardware's
behaviour for free.

## 7. Later: the emulator as a provider (goal 2)

The same model could be exported by the emulator itself: the loaded preset's current page
as 36 slots, from the firmware's own objects. That would go through the control port or the
planned frame/event socket (`TODO.md`, "Later"), with the input messages mapped to `pot`,
`potTouch`, `touch` and row selection. Then any preset, not only DrivenByMoss's, would be
playable from a JAM, through the same interface with a different provider. It works only
with the emulator: a real Electra One has no API for "turn knob 3" from outside.

## 8. Open questions

- Transport of the link outside one process (e.g. the emulator as a provider, or a JAM on
  another host): OSC or a small UDP protocol with the same messages?
- Who owns acceleration and fine mode: the provider (proposed, so that surfaces behave the
  same) or the surface (it knows its encoders best)?
- Whether the provider also publishes the 12-encoder layout (two rows per control set) for
  surfaces with 12+ encoders.
- Mini presets (4×2 per page and their own row model).
