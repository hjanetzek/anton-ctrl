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
| `02 7F` | Electra info: firmware version, serial, hardware revision; `"surface":{"rows":true,"selection":true}` (rows and selection below) |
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
| `02 04` | The preset list |
| `02 08 [bank] [slot]` | One slot: name, project id, whether it has a script |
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

### Events and logging

| Message | What it does |
| --- | --- |
| `14 79 [flags] [flags2]` | Which events to report. `flags` as the mk2: bit 0 page switched, 1 control set switched, 2 USB host changed, 3 pots, 4 touch, 5 buttons, 6 windows. `flags2`, optional and this firmware's: bit 0 value changes (`7E 0D`). A message without `flags2` leaves it as it was |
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

Three destinations, which is what this model keeps: `slots` + `preset`,
`slots` + `lua`, and `root` + `config`. The locations the newer firmware also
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
USB host changed · `7E 0A` pot touched · `7E 0D` value changed · `7E 60` row
changed · `7E 61` selection changed · `03` MIDI learn report · `7F 00` log
line.

#### Value changed — `7E 0D`

Sent on the event port while `14 79`'s `flags2` bit 0 is set, for every
control value whose parameter changed, whatever changed it:

```
F0 00 21 45 7E 0D {"controlId":1,"valueId":"value","value":23,"midiValue":23,"origin":"internal"} F7
```

- `value` as the control shows it, `midiValue` the parameter's MIDI value
  (`null` while not set).
- `origin`: `internal` (a knob, a touch, the controller itself), `midi`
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

### Captures — `02 30`, `02 31`, `04 06`, `05 06`, `06 06`, `14 33`, `01 30`

Recorded MIDI, with its own bank and slot storage. Out of scope.

### The Lua debugger — `14 40`, `02 40`

Attach, breakpoints, stepping, stack and variable inspection, all as
sub-commands of one object. A debugger, not a message.

### Device overrides, performance and persisted data — `0F`, `11`, `12`

Three files a newer preset slot carries and this one does not: per-preset device
overrides, a performance layout, and a Lua data file. Each needs the model to
gain a file, not the API to gain a call.

### Snapshot banks — `02 38`, `04 37`, `05 37`, `05 38`

Naming and clearing whole snapshot banks. The snapshot database here records no
bank name, so this needs a field in it and a migration for the databases already
on cards.

### Pinning a slot — `04 08` with a `pinned` document

A pinned preset keeps running after the controller switches away from it. There
is one preset in memory on this model.

### Other locations for the file API

`slots`, `modules`, `presets`, `updates` and `assets` are refused. The
directories behind them either do not exist on this model or are not something
to expose to a path built from a wire message.
