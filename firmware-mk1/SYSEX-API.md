# The SysEx control API

Every Electra SysEx message this firmware answers, and every documented one it
does not. Written against the published implementation and checked against the
`electraone` command-line client, which is a complete host of the protocol -
where the documentation and a working client disagree, the client wins.

All messages are `F0 00 21 45 <command> <object> [ … ] F7`. A host may put a
transaction id in front of the command - `00 <lsb> <msb>` straight after the
manufacturer id - and it is echoed on the ACK or NACK.

Every request is answered. A request this firmware does not implement is
refused with a NACK rather than ignored: a host cannot tell a message still in
flight from one that will never be answered, so silence stops its queue.

---

## Answered

### Information

| Message | What it does |
| --- | --- |
| `02 7F` | Electra info: firmware version, serial, hardware revision; `"surface":{"rows":true,"selection":true,"view":true,"input":true}` (rows and selection, the page view and the input, below) |
| `02 7C` | App info: the running application and the loaded preset |
| `02 7E` | Runtime info: free memory |
| `14 7E` | Reset the memory markers the free-memory figure is measured from |
| `02 10` | The devices plugged into the USB host sockets |
| `02 41` | The parameter map: every parameter and its current value (below) |

#### The parameter map — `02 41`

`F0 00 21 45 02 41 F7` is answered with one message, `F0 00 21 45 01 41` and a
JSON document, `F7`. It is written a piece at a time, so a large preset's map
(tens of kilobytes) needs no buffer of its size; a host reads it as one SysEx,
as it reads a preset. The shape is the map's own state file's (what
`keepPresetState` saves), with more in each entry:

```json
{"version":1,"projectId":"compat-harness","parameters":[
  {"deviceId":1,"messageType":1,"type":"cc7","parameterNumber":7,"midiValue":23,
   "controls":[{"controlId":1,"valueId":"value","value":23}]},
  {"deviceId":1,"messageType":2,"type":"cc14","parameterNumber":10,"midiValue":null,
   "controls":[{"controlId":2,"valueId":"value","value":0}]}
]}
```

- One entry per parameter in the map, in the map's order: `deviceId`,
  `messageType` (the firmware's number) and `type` (its name, as a preset
  writes it), `parameterNumber`, and `midiValue`, `null` while nothing has set
  it.
- `controls`: the control values bound to the parameter, with `value` as the
  control shows it (its default while `midiValue` is null).
- The mk2 answers this message too; its format is not documented, and this one
  follows the mk1's own state file. electraone-cli's `parameter-map list`
  prints it.

### Presets

| Message | What it does |
| --- | --- |
| `01 01`, `01 00` | Upload a preset into the selected slot |
| `02 01 [bank] [slot]` | Fetch a preset. Without the two bytes, the loaded one |
| `05 01 [bank] [slot]` | Remove a preset and its script |
| `05 08 [bank] [slot]` | Clear a slot, which is the same thing here |
| `02 04` | The preset list: `current` (bank and slot), each preset's slot, bank, name, project id, `hasLua`, `isPinned` |
| `02 08 [bank] [slot]` | One slot: name, project id, `hasLua`, `isPinned` (no `files` list) |
| `09 08 [bank] [slot]` | Switch to a slot |
| `14 08 [bank] [slot]` | Select a slot without loading it |
| `08 08 [[bank] [slot]]` | Load a slot again. Without the bytes, the current one |
| `04 08` | Load a preloaded preset |

### Lua

| Message | What it does |
| --- | --- |
| `01 0C` | Upload a script into the selected slot |
| `02 0C [bank] [slot]` | Fetch a script. Without the two bytes, the loaded one |
| `05 0C [bank] [slot]` | Remove a script |
| `08 0D` | Run a line of Lua. `08 0C` is accepted too |

### Performance

The slot's performance (the mk2's `performance.json`, JSON-PerformanceFormat
v1), kept beside the preset as `ctrlv2/pNNN.prf`.

| Message | What it does |
| --- | --- |
| `01 11 {json}` | Upload a performance into the selected slot. Checked first: malformed JSON or a document that is not a performance (version 1, references with `controlSetId` 1-3, `potId` 1-12, either `controlId` or 1-16 `valueRefs` with a `name`, modes `setValue`/`modulate` (with `depth`)/`dataPipe` (with `pipe`), groups with `name` and `bounds`) is refused with a NACK, and what the slot had stays. Read again at once by the preset in memory from that slot |
| `02 11 [bank] [slot]` | Fetch a performance (`01 11 {json}`). Without the two bytes, the loaded slot's; a NACK when there is none |
| `05 11 bank slot` | Remove a slot's performance (this firmware's; v4.0 names no message for it); a NACK when there is none |

Removing a preset (`05 01`, `05 08`) removes its performance too. Reloading a
slot (`08 08`) reads it again. The Transfer API takes `slots` + `performance`.

Uploading a preset deletes the slot's script, so a host writing both has to
send the preset first.

### Configuration

| Message | What it does |
| --- | --- |
| `01 02` | Upload the configuration |
| `02 02` | Fetch the configuration |
| `05 02` | Remove it, leaving the firmware on its defaults |

### Snapshots

| Message | What it does |
| --- | --- |
| `02 05` | The snapshot list of a project |
| `02 03` | One snapshot |
| `01 03` | Upload a snapshot |
| `04 06` | Update a snapshot's name and colour |
| `05 06` | Remove a snapshot |
| `06 06` | Swap two snapshots |
| `14 09` | Select the snapshot slot to save into |
| `7E 04` | Switch the snapshot bank |

### Live control

| Message | What it does |
| --- | --- |
| `14 07 [id lsb] [id msb]` | Update a control: name, colour, visibility, value |
| `14 0E [id lsb] [id msb] [value]` | Override a value's text |
| `09 0A [page]` | Switch page |
| `09 0B [set]` | Switch control set |
| `14 77` | The text in the bottom bar, up to forty characters |
| `03 01`, `03 00` | MIDI learn on and off |
| `08 13` | Run one of the instrument's commands |

The payload of `08 13` is either the command's name on its own, or a JSON
object when the command takes a number:

```json
{"command":"switchPage","parameter":3}
```

It is refused when the name is not one the instrument has, or the number is
outside what the command takes. Every name, and the three other ways of asking
for one, are in COMMANDS.md.

### The surface: rows and a selection

The host's `docs/surface-link.md` §6b, agreed with the DrivenByMoss side: the
active row and a selected control, which a surface driving this controller's
pages follows. This firmware's messages; a host checks the info reply's
`"surface":{"rows":true,"selection":true}` before using them.

| Message | What it does |
| --- | --- |
| `09 50 [r]` | Set the active row, r 1-6 → ACK; out of range (or a page that holds another control set) → NACK |
| `02 50` | → `01 50 [r]`, the active row |
| `14 51 [id lsb] [id msb]` | Select a control of the current page, 0 for none → ACK, and the control is framed; not a control of the current page → NACK, the selection unchanged. A hidden control is selected without a frame |
| `02 51` | → `01 51 [id lsb] [id msb]`, the selection (0 0: none) |

Row r is control set (r - 1) / 2 (as `09 0B` counts), its upper half (pots
1-6) for odd r and its lower half (pots 7-12) for even r. `09 0B [set]`
selects the set's upper row. A page switch resets the row to the upper row of
the set the page opens on, and the selection to none.

Events, on the event port while the control-set events are subscribed
(`14 79` bit 1), after the `7E 07` of a set change that went with them:

| Event | |
| --- | --- |
| `7E 60 [r] [origin]` | the active row changed |
| `7E 61 [id lsb] [id msb] [origin]` | the selection changed |

`origin`: `00` the device itself (a button, a key, a touch, the host's
compact-panel row buttons), `01` SysEx, `02` Lua. A side effect carries its
cause's: the row reset of a `09 0A` page switch or the upper row of a `09 0B`
is `01`, those of `pages.display` and `pages.setActiveControlSet` are `02`.
A page switch always reports both (the row even when it stays the same).

### The generic provider: the page view and the input

The host's `docs/surface-link.md` §6c, for a surface that drives any preset
without knowing it: it reads what the current page holds, as the firmware has
it after the preset's Lua changed it, and turns knobs and sets values through
the firmware's own path, so the controls' ranges, steps, overlays, relative
messages, functions and formatters all apply. This firmware's messages; a host
checks the info reply's `"view":true,"input":true` in `"surface"`.

| Message | What it does |
| --- | --- |
| `02 52` | → `01 52 <JSON>`, the page view (below) |
| `14 53 [pot] [lsb] [msb] [flags]` | Turn knob `pot` (1-12, of the current control set) by a signed number of steps: 14 bits, two's complement (`7F 7F` is -1, `78 7F` -8, `08 00` +8). `flags` bit 0: fine steps; bit 1: a touch begin before the turn and a touch end after it. → ACK; `pot` out of range or the message short → NACK |
| `14 54 [pot] [0\|1]` | Knob `pot` touched (1) or let go (0): what a finger on the knob does (an envelope's handle shown, `7E 0A`, the Lua callbacks). → ACK; out of range → NACK |
| `14 55 <JSON>` | Set a value (below). → ACK; no such control or value, a change it cannot take, not JSON → NACK |
| `14 56 <JSON>` | Make a value the one the control's knob turns, its handle (below). → ACK or NACK |

A **step** of `14 53` is the panel's knob step, 1/64 of a turn (128 of the
8192 counts a turn of the decoder reports; what the emulator window's mouse
wheel and its control port's `pot N 1` turn a knob by), a fine step an eighth
of it. The turn goes to the knobs' broadcaster exactly as a reading of the knob
does; what a step is worth is the control's business, as for a hand on the
knob: a proportional value crosses its whole range in 300 degrees (about 53
steps), a stepping one (a list, a pad, a short range) moves one entry per 45
degrees (8 steps), a fraction is carried to the next turn (a touch end clears
it, as on the knob). A Custom control's Lua pot callback gets the turn as from
the knob.

#### The page view — `01 52`

One message, written a piece at a time as `01 41`; keys in this order:

```json
{"version":1,"projectId":"surface-view","page":{"id":1,"name":"VIEW"},
 "controlSetId":1,"row":1,"selectedControlId":0,
 "pages":[{"id":1,"name":"VIEW","hidden":false},{"id":2,"name":"OTHER","hidden":false}],
 "controls":[
  {"id":1,"type":"adsr","variant":"default","mode":"default","name":"ENV",
   "color":"03A598","visible":true,"controlSetId":1,"bounds":[20,28,313,146],
   "cell":{"row":1,"column":1},"span":{"columns":2,"rows":2},
   "inputs":[{"potId":1,"valueId":"attack"}],"activeValueId":"attack",
   "values":[{"id":"attack","min":0,"max":127,"default":10,"value":10,
     "midiValue":10,"text":"10",
     "message":{"deviceId":1,"type":"cc7","parameterNumber":1}}, …]},
  {"id":2,"type":"list", …,"values":[{"id":"value","min":0,"max":4,"default":0,
     "value":1,"midiValue":32,"text":"Square","message":{…},
     "items":[{"value":0,"label":"Saw"},{"value":32,"label":"Square"}, …]}]},
  …],
 "groups":[
  {"id":1,"name":"ENVELOPE","color":"FFFFFF","variant":"default","visible":true,
   "bounds":[14,6,325,16],"cell":{"row":1,"column":1},"span":{"columns":2,"rows":1}},
  {"id":2,"name":"FILTER","color":"529DEC","variant":"highlighted","visible":true,
   "bounds":[348,96,158,81],"cell":{"row":2,"column":3},"span":{"columns":1,"rows":1}}],
 "knobs":[{"potId":1,"controlId":1,"valueId":"attack"},
          {"potId":2,"controlId":null,"valueId":null}, …],
 "grid":{"columns":6,"rows":6,"device":"mk2"},"buttons":[],"overlay":null}
```

A preset of the Electra One Mini (`"targetDevice":"mini"` in the file, as
`tools/eproj_convert.py` writes one from a project's mini layout;
`docs/mini-plan.md`) is drawn on this screen scaled from the Mini's 800 x 480
and reported in the Mini's own 4 x 2 grid:

```json
{"version":1,"projectId":"mini-test","page":{"id":1,"name":"MAIN"}, …,
 "controls":[
  {"id":3,"type":"custom", …,"name":"SCOPE","bounds":[527,46,475,365],
   "cell":{"row":1,"column":3},"span":{"columns":2,"rows":2},
   "inputs":[{"potId":3,"valueId":"a"},{"potId":8,"valueId":"b"}], …,
   "hasPotCallback":true,"hasTouchCallback":false,"hasSwitchCallback":true,
   "button":0},
  {"id":10,"type":"pad", …,"name":"STOP","bounds":[521,466,150,65],
   "cell":{"row":3,"column":2},"span":{"columns":1,"rows":1},
   "inputs":[{"potId":10,"valueId":"value"}], …,"button":2}, …],
 "groups":[{"id":102,"name":"TRANSPORT", …,"cell":{"row":3,"column":1},
   "span":{"columns":4,"rows":1}}, …],
 "knobs":[{"potId":1,"controlId":1,"valueId":"value"}, …,
          {"potId":9,"controlId":9,"valueId":"value"}, …],
 "grid":{"columns":4,"rows":2,"device":"mini"},
 "buttons":[{"slot":1,"controlId":9,"potId":9},{"slot":2,"controlId":10,"potId":10},
            {"slot":3,"controlId":11,"potId":11},{"slot":4,"controlId":12,"potId":12}],
 "overlay":null}
```

- `page` the current page; `controlSetId` (1-3) and `row` (1-6, as `02 50`)
  the active ones; `selectedControlId` as `02 51`.
- `pages`: every page of the preset in id order (1-based), its name and hidden
  flag as they are now (Lua's `setName`, `setHidden` included).
- `controls`: every control of the page, hidden ones (`"visible":false`) and
  those of the other control sets included, in id order. `type`, `variant` and
  `mode` are the names a preset writes; `color` RGB in hex; `controlSetId` and
  `potId` count from 1, as in a preset. `cell` is the cell of the 6×6 grid
  (columns 167 pixels apart from x 20, rows 90 apart from y 28) the control's
  top left corner is in, `span` how many cells its size covers (at least 1).
  A Mini preset's cells are the Mini's 4 x 2 (its columns 196 and rows 162
  of its pixels apart, read back from the scaled bounds, so a script's
  `setBounds` shows); its four context buttons are row 3, below the grid.
- `activeValueId`: the value the control's knob turns now - an envelope's or
  XY pad's handle, otherwise its first input's value.
- `values`: each value's display range, `default`, `value` as shown (its
  default while `midiValue` is `null`), the `text` the panel shows (the
  formatter's output, the override, the overlay item's label, or the number),
  its message, and for a value with an overlay its `items`. A list's display
  value is the index of an item, its `midiValue` the item's value. Values have
  no names of their own on this model: the id is the name.
- `custom`, `hasPaint`, `hasPotCallback`, `hasTouchCallback` and
  `hasSwitchCallback`, near the end of each control: a Custom control; one
  with a Lua paint callback (a widget the libanton's users draw themselves;
  `bounds` is its place on the 1024 x 600 screen); one whose script set a
  knob callback (`setPotCallback` or `setPotTouchCallback`); one with a
  touch callback (`setTouchCallback`); one with a knob switch callback
  (`setSwitchCallback`: the library's `anton_switch_pot`, the control
  port's `potSwitch`).
- `button`, last in each control: a Mini preset's context button the
  control is in, 1-4 (row 3), else 0 (every mk2 control).
- `groups`: every group of the page (the labelled frames and label bars
  drawn around controls), hidden ones included, in id order, as the firmware
  has them now: Lua's `group:setLabel`, `setColor`, `setVisible`,
  `setBounds`, `setSlot`, `setHorizontalSpan`, `setVerticalSpan` and
  `setVariant` included (`02 01`, the file, does not have them). `name` is
  the label (a group whose label Lua sets empty is hidden, as on the
  screen); `color` RGB in hex; `variant` the name a preset writes
  (`default`, `highlighted`, `buttonlike`); `bounds` its place on the
  1024 x 600 screen; `cell` and `span` as a control's: a frame is in the row
  of the controls it holds, a label bar (16 pixels high) in the row of the
  controls under it.
- `knobs`: the twelve knobs of the active control set, each with the control
  and value it turns (`null`: none). A Custom control listens to all its
  inputs' knobs, each turning its own value; every other control to its first
  input's. A Mini preset's pots are the Mini's, in `inputs` too: 1-4 the
  upper row of knobs, 5-8 the lower, 9-12 the context buttons, which are
  switches only (`14 53` and `14 54` on them are acknowledged and do
  nothing; the hardware knobs: 1-4 the upper row, 7-10 the lower, 5, 6, 11
  and 12 the context buttons, which do not turn).
- `grid`: the grid `cell` and `span` count in, the preset's device's: the
  mk2's `{"columns":6,"rows":6,"device":"mk2"}` or the Mini's
  `{"columns":4,"rows":2,"device":"mini"}`.
- `buttons`: a Mini preset's four context buttons, `slot` 1-4 left to right,
  the control in it (a shown one before a hidden one, else the first in id
  order; `null` for none) and the switch-only pot that presses it (9-12);
  `[]` for an mk2 preset.
- `overlay`, last (an Anton extension, LUA-API.md "Detail pages"): the detail
  page a script shows over the current page (`pages.showDetail`), or `null`:
  `{"page":2,"name":"STEP","bounds":[177,176,500,188],"cell":{"row":3,"column":2},
  "span":{"columns":3,"rows":2},"controlSetId":2}` - its page, the panel's
  bounds (its shown controls and groups with a 10 pixel margin), the cells of
  the page's grid its shown controls cover, and the control set whose knobs its
  controls take. While it shows, `knobs` of the current page are all `null` and
  those of the detail page's view (the library's `anton_page_view` of that
  page) name its controls; `7E 62` follows its opening and closing; a
  detail page is listed in `pages` with `"detail":true` and left out of the
  page navigation.
- Changed - a control moved, hidden, shown, renamed, recoloured, given another
  shape, knob, overlay, range or text by Lua or SysEx, a group relabelled,
  recoloured, hidden, shown, moved or given another variant, any page renamed or
  hidden or shown (not only the current one), a handle switched, the
  control set, the page or the preset switched - it is announced with
  `7E 62 [page id]` on the event port while the control-set events are
  subscribed (`14 79` bit 1), at most one every 50 ms and the last of a burst
  always, for a control or group of the current page only (a page's name or
  flag: any page). The host fetches `02 52`
  again; `02 01` (the preset file) does not have Lua's changes.

#### Setting a value — `14 55`

```
{"controlId":3,"valueId":"value","value":100}
{"controlId":3,"valueId":"value","step":-7}
{"controlId":3,"valueId":"value","default":true}
```

`ControlValue:setValue` as Lua has it, for any control of the preset (not only
the current page's): a display value, clamped to the range and sent as its MIDI
value; `step` moves it by that many of its positions (a list by items);
`default` its default. The parameter map takes it as a knob turn on the panel
would (`7E 63` says `"origin":"internal"`): the MIDI goes out, the value's
function and formatter and the Lua callbacks run, a `virtual` value goes no
further than the map. A list's `value` is an overlay item's value (an item's
`value` in `items`), not its index; a value no item has is refused. Without
`valueId` the control's active value. A relative control or value takes `step`
only (as many relative steps as its knob would send), `value` and `default` are
refused.

#### The active value — `14 56`

```
{"controlId":1,"valueId":"sustain"}
{"controlId":1,"next":true}
{"controlId":1,"prev":true}
```

What the knob touch and the next and previous buttons choose on the panel, for
a control of the current page: an envelope's or XY pad's handle, which its knob
then turns (`02 52` shows it as `activeValueId` and in `knobs`, and `7E 62`
follows). A control with one knob value has only that one: naming it is
ACKed, another value or `next`/`prev` NACKed. Lua has the same as
`control:getActiveValueId()` and `control:setActiveValueId(valueId)`.

### Events and logging

| Message | What it does |
| --- | --- |
| `14 79 [flags] [flags2]` | Which events to report. `flags` as the mk2: bit 0 page switched, 1 control set switched, 2 USB host changed, 3 pots, 4 touch, 5 buttons, 6 windows. `flags2`, optional and this firmware's: bit 0 value changes (`7E 63`). A message without `flags2` leaves it as it was |
| `14 7B [port]` | Which port to report them on |
| `7F 7D [on] [level]` | The logger, and its level |
| `14 7D [port]` | Which port the logger writes to |

### System

| Message | What it does |
| --- | --- |
| `7F 7A [0\|1]` | Stop and resume display repaints |
| `7F 76` | Take a screenshot |
| `7F 75` | Save the application state. Already saved here, and said so |
| `7F 78` | Reboot |
| `7F 7F` | Reboot into update mode |

### Files

The file transfer API's reading and managing half. A file is named by a
descriptor rather than by a path, and only the `tmp` location and the
`screenshot` type are served: a descriptor naming anything else is refused
rather than guessed at, because a guess here is a path.

| Message | What it does |
| --- | --- |
| `02 34` | List a location |
| `05 34` | Remove every file in a location |
| `02 35` | Fetch a file, base64 encoded |
| `05 35` | Remove one file |
| `07 36` | Make a location's directory. Already there is success |
| `05 36` | Remove it. Refused unless it is empty |

### Staged upload

The cache transaction, which is how a host writes a slot it is not sitting on,
and the only way to write a preset and its script as one thing.

| Message | What it does |
| --- | --- |
| `01 2D` | Open a transaction, discarding anything a previous one left |
| `01 2E [id] [size × 4]` | Announce a file: its id, and its size in 28 bits, seven to a byte, low first |
| `01 2F [id] [bytes …]` | One chunk of that file |
| `04 2D [commit json]` | Verify every file and move them all into place |
| `7E 2D [size × 4]` | Sent back as each chunk lands: bytes received so far |

The commit names where each file goes and what it should hash to:

```json
{"files":[
  {"id":1,"location":"slots","type":"preset","bankNumber":1,"slot":0,"md5":"…"},
  {"id":2,"location":"slots","type":"lua","bankNumber":1,"slot":0,"md5":"…"}
]}
```

Four destinations, which is what this model keeps: `slots` + `preset`,
`slots` + `lua`, `slots` + `performance`, and `root` + `config`. The locations the newer firmware also
serves - preloaded modules, asset packs, firmware images - have nowhere to go
here and are refused rather than guessed at.

Nothing is applied until every file in the commit is complete and matches its
digest, and then they are all applied. A commit that fails leaves the slot
exactly as it was and the staged files where they are, so a host can send the
commit again without sending the files again.

A chunk's payload is the file's own bytes, unpacked, so every byte has to be
under `0x80`. That covers what this model stores - presets, scripts and
configuration are all text. There is no verified packing for binary content and
none is invented here: an eight bit byte would be refused by the MIDI layer
long before the digest could catch it.

Unlike the preset upload message, a commit does **not** delete the slot's
script. That is the point of it: a preset and the script that belongs with it
go into the slot together, and the slot is never left holding one of them.

### Events the controller sends

`7E 01` ACK · `7E 00` NACK · `7E 02` preset switched · `7E 03` snapshot changed
· `7E 04` snapshot bank switched · `7E 05` preset list changed · `7E 06` page
switched · `7E 07` control set switched · `7E 08` preset bank switched · `7E 09`
USB host changed · `7E 0A` pot touched · `7E 60` row changed · `7E 61`
selection changed · `7E 62` page view changed · `7E 63` value changed · `03`
MIDI learn report · `7F 00` log line. `7E 60`-`7E 63` are this firmware's, one
block away from the mk2's events, which grow from `7E 00` (the value change
was `7E 0D` until 2026-11-23).

#### Value changed — `7E 63`

Sent on the event port while `14 79`'s `flags2` bit 0 is set, for every
control value whose parameter changed, whatever changed it:

```
F0 00 21 45 7E 63 {"controlId":1,"valueId":"value","value":23,"midiValue":23,"origin":"internal","text":"23"} F7
```

- `value` as the control shows it, `midiValue` the parameter's MIDI value
  (`null` while not set).
- `text`: what the panel shows for it - the formatter's output (run for this
  value), the override text, the overlay item's label, or the number - so a
  host needs no formatter of its own (§6c). Last in the document, added after
  the rest.
- `origin`: `internal` (a knob, a touch, the controller itself, `14 53` and
  `14 55`), `midi`
  (incoming MIDI), `lua`, `modulation`, `file` (a recalled state).
- Rate-limited per value: at most one event every 20 ms; a change inside the
  interval goes out when it ends, with the value as it is then, so the last
  change of a sweep always arrives.
- `14 07`'s `value` sets a value's text, not the value: it sends no event.
- electraone-cli's `events listen` does not know the event and prints it as
  `0x7e/0xd payload=…` (the JSON as hex); its `--all` subscribes with `flags`
  only, which leaves the value changes as they were.

---

## Not answered

Each of these is refused with a NACK. They are listed with what implementing
them would actually take, which in every case is more than a binding.

### Captures — `02 30`, `02 31`, `04 32`, `05 32`, `06 32`, `14 33`, `01 30`

Recorded MIDI, with its own bank and slot storage. Out of scope.

### The Lua debugger — `14 40`, `02 40`

Attach, breakpoints, stepping, stack and variable inspection, all as
sub-commands of one object. A debugger, not a message.

### Device overrides and persisted data — `0F`, `12`

Two files a newer preset slot carries and this one does not: per-preset device
overrides and a Lua data file. Each needs the model to gain a file, not the API
to gain a call. (The performance, `11`, is answered: "Performance" above.)

### Snapshot banks — `02 38`, `04 37`, `05 37`, `05 38`

Naming and clearing whole snapshot banks. The snapshot database here records no
bank name, so this needs a field in it and a migration for the databases already
on cards.

### Other locations for the file API

`slots`, `modules`, `presets`, `updates` and `assets` are refused. The
directories behind them either do not exist on this model or are not something
to expose to a path built from a wire message.
