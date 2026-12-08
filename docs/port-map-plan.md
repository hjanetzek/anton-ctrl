# Plan: MIDI ports that mean something in zynthian (port map, labels, a master instance)

Status: P1 and P2 built (2026-12-08, branch `portmap`, API 10; §8 below records what was
built where it differs from §2-§3); P3-P4 on zynthian's side (electra-engine), whose answers
are §7. Asked by the owner: presets' MIDI selectors still show the unit's ports
(Key Zones: "USB DEV 1" … "MIDI IO 2"; Acid Machine: "Port 1"/"Port 2" and a MIDI channel),
which say nothing about where the MIDI goes in zynthian; and a master Anton instance for
presets such as DrivenByMoss's that address all devices, not one chain.

## 1. Today

- **The unit's model.** A preset addresses an *output*: an interface × a port. Interfaces:
  `MIDI_IO` (the DIN jacks), `USB_DEV` (the computer), `USB_HOST` (devices plugged into the
  unit), plus `ALL_INTERFACES`; ports `PORT_1`, `PORT_2` (and `PORT_CTRL`, the editor's).
  A preset *device* is a port and a channel; the unit sends a device's messages on that port of
  **every** interface at once. `midi.send*(interface, port, …)` addresses one.
- **The names are the preset's own text.** Key Zones' destinations are a table in its Lua
  (`{ USB_DEV, PORT_1, "USB DEV 1" }` … `"ALL PORT 1"`, `"OFF"`), drawn by the script; Acid
  Machine's PORT list is an overlay ("Port 1", "Port 2") driving `devices.get(1):setPort()`.
- **Anton in zynthian.** Each source has a JACK client with an output per board port
  (`Port 1`, `Port 2`, `CTRL`, `MIDI 1`, `MIDI 2`: `host/linux/jackmidi.cpp`) and `midi_out`,
  which carries one of them (`jack_out`, the engine's default MIDI IO 1) or a merge. zynthian
  connects `midi_out` to the chain and nothing else; USB HOST has no JACK port at all. So a Key
  Zones zone on "USB DEV 1" plays into a port nobody hears, and no label says so.

## 2. The port map (library, per source)

The host says, per source, what each of the unit's outputs **is**: a destination and a label.

```c
/* include/anton.h (API 10) */
int anton_source_ports(anton_runtime *rt, int slot, const char *json, int timeout_ms);
```
```json
{ "outputs": {
    "midi1":   { "label": "Chain",   "to": "chain" },
    "usbdev1": { "label": "Laptop",  "to": "port:usbdev1" },
    "usbhost1":{ "label": "—",       "to": null },
    …
  },
  "inputs": { "midi1": { "label": "Keys" }, … } }
```
- Outputs: `midi1`, `midi2`, `usbdev1`, `usbdev2`, `usbhost1`, `usbhost2`, `ctrl`. `to`:
  `"chain"` (into `midi_out`), `"port:<name>"` (the output's own JACK port, which the host
  connects where it wants), or `null` (dropped, counted in stats).
- `midi_out` carries the outputs mapped to `"chain"`, merged. **One interface family per port
  only**: since a device sends on all interfaces of its port at once, mapping `midi1` and
  `usbdev1` both to the chain doubles every note; the call refuses that unless `"merge": true`
  is given for presets that address interfaces one by one (Key Zones).
- USB HOST gets JACK ports (`USB Host 1`, `USB Host 2`) so it can be mapped like the others.
- Default (no call): today's behaviour, `midi1` → chain (from `jack_out`), the others to their
  own ports, labels the unit's names. `jack_out` stays as a shorthand.
- Inputs get labels only (the inputs are already per port: each client's inputs feed only its
  context, §11 of `docs/zynthian-inprocess-plan.md`).
- The map is host configuration, not preset state: not in the electra-state; the engine
  stores it with the processor.

## 3. Labels where the firmware knows them

- **Overlays in the unit's vocabulary.** At load (and when the map changes), an overlay whose
  items are exactly a known set of port names — "Port 1"/"Port 2", "USB DEV 1" …, "MIDI IO 1"
  …, "MIDI 1"/"MIDI 2", case-insensitive, with an optional "Off"/"All" — gets its labels from
  the map ("Port 1" → the label of the port-1 output that goes to the chain, or "Port 1 (—)"
  when nothing hears it). Only the shown text changes; values and the preset's file don't.
  Acid Machine's PORT list is covered.
- **The firmware's own windows** that name ports (the USB host ports view, any port names in
  menus) use the labels.
- **A Lua extension** for presets written for Anton: `midi.portName(interface, port)` →
  the label, `midi.portRoute(interface, port)` → `"chain"`, a port name or `nil`; `if
  midi.portName then … end` to stay compatible with the unit.
- **Not fixable from the host:** text inside a third-party script (Key Zones' Lua table)
  keeps the unit's names. Options there: an Anton version of the preset (our own copy, using
  `midi.portName`), or leave it.

## 4. A master Anton instance (zynthian's side mostly)

A source that belongs to no chain, for presets that talk to several devices or to a DAW
(DrivenByMoss's).
- **In the library:** nothing new: one more source in the same runtime, with its JACK client;
  its port map maps outputs to `"port:…"` entries, which zynthian connects.
- **In zynthian (electra-engine):** a processor outside chains (or a special "global" chain),
  shown in its own Grid tab; a routing page to pick, per output, a zynthian MIDI destination
  (hardware MIDI outs, USB MIDI devices, the USB gadget to a computer, chains' inputs) and, per
  input, sources; labels from zynthian's device names, sent with `anton_source_ports`.
  CTRL ↔ the USB gadget is what DrivenByMoss and the web editor talk over.
- **Limits:** the unit's model has six outputs (plus CTRL); a preset can't address more, so
  the map decides what those six are.

## 5. Steps

| Step | What | Where | Done when |
| --- | --- | --- | --- |
| P1 (done, §8) | `anton_source_ports` (API 10): the map, `midi_out` from the "chain" outputs with the doubling check, USB HOST JACK ports, drops counted; default = today | here | Key Zones with a zone on USB DEV 1 mapped to the chain plays into `midi_out`; a doubled map refused; tests |
| P2 (done, §8) | labels: overlay relabelling in the unit's vocabulary, the firmware's windows, `midi.portName`/`midi.portRoute` | here (firmware) | Acid Machine's PORT list shows the map's labels in the page view and the widget; a fixture using `midi.portName`; tests |
| P3 | the engine: a destination picker per source (default: chain only), labels from zynthian names, stored with the processor | zynthian-ui | a Key Zones zone routed to a second chain from the Grid UI |
| P4 | the master instance: a non-chain Anton processor, its routing page, DrivenByMoss over the USB gadget | zynthian-ui (+ here if P1 needs more) | DrivenByMoss's preset talking to Bitwig through zynthian |

P1-P2 here, P3-P4 on zynthian's side; P3 can start on P1's API.

## 6. Open points (for electra-engine)

1. Where zynthian keeps a source's map (the processor's config, the snapshot) and how a user
   edits it (a page in the Grid tab, zynthian's MIDI routing screens?).
2. The master instance: a processor outside chains, or a chain of its own (zynthian's MIDI
   tool chains)?
3. The default map for a chain source: only the preset's device port (from its devices) to
   the chain, or `midi1` as today?
4. Labels: zynthian's device names may be long; the unit's overlays fit about 10 characters
   (truncate, or let the engine send short names).
5. Inputs: should the map also choose sources per input (e.g. a master instance's MIDI 1 in =
   a USB keyboard), or is that zynthian's routing only?

## 7. electra-engine's answers (2026-12-08)

The shape stands: P1-P2 here, P3-P4 on zynthian's side. Settled:
1. **Storage and editing:** the map is per processor in the engine's processor state (saved
   with snapshots, ZS3-independent), passed with `anton_source_ports` after each load or
   restore; not in the electra-state. Edited in the processor's options menu ("Outputs": the
   unit's outputs with their labels, each to "Chain", "Off" or a zynthian MIDI destination).
   zynthian's MIDI routing stays chain-level; "Chain" follows it. A Grid tab page may come
   later.
2. **The master instance is a chain of its own:** a MIDI-only chain with the AT processor
   (like zynthian's MIDI tool chains), not a processor outside chains, so it gets selection,
   a Grid tab, snapshots, ZS3 and routing for free. Its outputs mapped to `port:<id>` become
   extra JACK ports on its client, which zynautoconnect connects. **Port names stable and
   technical: `anton-NN:<output id>`** (e.g. `usbdev1`), never the label. P4 waits for the
   owner's yes to the master-chain idea.
3. **Default map for a chain source:** the preset's device port → chain (with the doubling
   check); if its devices use several ports or none, `midi1` → chain as today. No migration.
4. **Labels:** zynthian sends short names (≤ 10 characters: "Chain", "Off", "HW Out 1",
   "USB Gadget", "Ch 3 In"); the library still truncates hard as a last resort. Labels are per
   source.
5. **Inputs:** routing stays zynthian's; the map carries input labels only ("Chain In",
   "USB Gadget" instead of "Port 1").

Also: `jack_out` stays as a shorthand until the engine switches to the map; a doubled map
without `"merge": true` is refused with a log line and a status in the call's result (the
options page shows why); labels and UI text stay neutral (no product name), ids may be technical.

## 8. As built: P1 and P2 (API 10, 2026-12-08)

The header (`include/anton.h`, "The port map" and `anton_source_ports`) is the reference;
in short:

**The call.** `int anton_source_ports(anton_runtime *rt, int slot, const char *json, int
timeout_ms)`; Python `an.source_ports(slot, map)` (a dict or JSON text, `None` for the default).
```json
{ "outputs": { "midi1":   { "label": "Chain",    "to": "chain" },
               "usbdev1": { "label": "USB Gadget", "to": "port" },
               "usbhost2":{ "to": null } },
  "inputs":  { "midi1": { "label": "Keys" } },
  "merge": false }
```
Ids `midi1`, `midi2`, `usbdev1`, `usbdev2`, `usbhost1`, `usbhost2`, `ctrl` for both. `"to"`:
`"chain"` (midi_out, merged, and the output's own port), `"port"` (its own port only;
`"port:<its id>"` is read the same) or `null` (nowhere; counted). Every key is optional: an output
not named goes to its own port without a label. The call replaces the whole map; `NULL`, `""` or
`"null"` go back to the default. Answers: `ANTON_OK`; `ANTON_EINVAL` (not JSON, an unknown key,
id or `"to"`); `ANTON_EREFUSED` for two interfaces of one port number to the chain without
`"merge": true` (the doubling check: `midi1`/`usbdev1`/`usbhost1`, or the 2s); `ANTON_ENOSOURCE`.
The reason is in `anton_last_error` and a log line ("host: slot N: the port map is refused:
...", an error); an accepted map logs "port map set: midi1 -> chain, usbdev2 -> null" (debug).
`anton_stats` `sources[].ports`: `given`, `merge`, `dropped` (what a `null` route dropped),
`outputs[id]` {`to`, `label`, `jackPort`} and `inputs[id]` {`label`}.

**Port naming.** M3's names stay: zynthian's autoconnect takes `midi_out` (the first output)
and `Port 1 in` (the first input), and the standalone and the tests use the rest. So an output's
own port is:

| id | JACK port | | id | JACK port |
| --- | --- | --- | --- | --- |
| `usbdev1` | `CLIENT:Port 1 out` | | `midi1` | `CLIENT:MIDI 1 out` |
| `usbdev2` | `CLIENT:Port 2 out` | | `midi2` | `CLIENT:MIDI 2 out` |
| `ctrl` | `CLIENT:CTRL out` | | `usbhost1` | `CLIENT:usbhost1` (new) |
| | | | `usbhost2` | `CLIENT:usbhost2` (new) |

The new ports have the technical names electra-engine asked for and come after M3's ports (the
order of the old ones is unchanged: `midi_out`, `Port 1 out`, ..., `MIDI 2 out`, `usbhost1`,
`usbhost2`; inputs `Port 1 in` ... `MIDI 2 in`, no USB HOST inputs). M3's five outputs also get
the alias `CLIENT:<id>` (`jack_port_set_alias`), which jackd2 resolves in `jack_connect`;
pipewire-jack 1.6 (the development machine) keeps no aliases, so the engine should connect by
the names in the table, which `stats` hands out as `jackPort`. The USB HOST ports carry what
the firmware sends to USB_HOST port N whether a device is plugged in or not (on the unit
nothing goes out without one): a device of its own per port in `MidiUsbHost::forEachDeviceOn`
(host build only), drained as the sink's ports 7 and 8 with their owner tags.

**The default** (no call, after a load, after `NULL`): `jack_out`'s interface family -
MIDI_IO for `ANTON_PORT_DIN1`/`DIN2` (zynthian's), USB_DEV for `ANTON_PORT_PORT1`/`PORT2` -
on the port the preset's devices use when they all use one goes to the chain; devices on both
ports or none: `jack_out`'s own port (today's behaviour); `ANTON_PORT_CTRL`: `ctrl`;
`ANTON_JACK_OUT_MERGE`: `usbdev1`, `usbdev2`, `midi1`, `midi2` (M3's merge, no doubling
check). Everything else to its own port. A default follows the devices within 100 ms (a
script's `device:setPort`: Acid Machine's PORT list). Acid Machine (device on port 2) with
`ANTON_PORT_DIN1`: `midi2` to the chain. A map given wins over `jack_out` until replaced.

**Kept, dropped.** The map is per source on the firmware thread (`SlotState`), not in the
electra-state: kept across `anton_state_set` and `anton_source_load` into the same slot, gone
with `anton_source_unload`. Labels: per source, cut to 10 characters (code points; never inside a
UTF-8 sequence; at most 39 bytes, an overlay item's room; control characters as spaces).

**Labels in the firmware (P2).** `host/bsp/hostports.cpp` keeps each context's routes and
labels for the firmware's side:
- *Overlays.* At each load, map change and change of a preset's overlays (the structure hash
  the view poll already computes), every overlay of the context whose items are all port names
  of the unit - "Port 1"/"Port 2", "USB DEV 1"/2 (and "USB DEVICE 1"/2), "USB HOST 1"/2,
  "MIDI IO 1"/2, "MIDI 1"/"MIDI 2", "CTRL", case and spaces aside - with "Off", "None", "All",
  "Any", "All ports", "ALL PORT 1"/2, "Any port", "All interfaces" beside them (kept as they
  are), and at least one port name, is shown with the labels: "Port N" takes the label of port
  N's output that goes to the chain (MIDI IO, then USB DEV, then USB HOST), else MIDI IO N's; a
  named output takes its own; an item whose output has no label keeps its text. Mechanism: the
  item's record in the display's string store is not touched; `ListDataItem::getLabel` (and
  `getLabelAndBitmap`) asks `hostListLabelOverride(handle)` first (`ANTON_HOST` only; one
  `empty()` test when no map has labels). So the screen's list and detail views, the page view's
  `items`, a value event's `text` and the widget recorder all show the label, while values, the
  file, the state and the next relabelling see the preset's text; Lua reading the overlay
  (`overlay:getItems`, `getLabel`) gets the preset's text too (`getStoredLabel`). The window is
  repainted when the context is on screen; a relabelling changes the structure hash, so
  `ANTON_VIEW_CONTROLS_CHANGED` follows. Acid Machine's PORT list (overlay 10) shows e.g.
  "HW Out 1"/"Bass" (`test_port_map_presets`; a screenshot of its Setup page with the standalone's
  `ports` command shows "Bass" on the list and "Bass OUT"/"HW Out 1 OUT" in the status bar).
- *The firmware's windows.* The USB host ports window's PORT 1/PORT 2 (the unit's port a
  plugged device is on) show `usbhost1`/`usbhost2`'s labels; the status bar's MIDI 1/2 OUT/IN
  show `midi1`/`midi2`'s output and input labels ("HW Out 1 OUT"), for the source on screen.
- *Lua* (Anton extensions, `firmware-mk1/LUA-API.md`): `midi.portName(interface, port)` -> the
  label, else the unit's name ("MIDI IO 1", "USB DEV 2", "USB HOST 1", "CTRL"), nil for no
  such output; `midi.portRoute(interface, port)` -> "chain", "port" or nil. No side effects:
  not on the paint purity list. Registered only in the host build (`if midi.portName then`).
- *The standalone* (`build/anton`) has the control port command `ports SLOT [JSON]` (same JSON;
  labels and Lua only, its JACK client keeps `--jack-out`): `tests/portmap.sim`.
- *Not fixable:* text a preset's script draws or keeps itself. Key Zones' destination names are
  a table in its Lua (`{ USB_DEV, PORT_1, "USB DEV 1" }` ...), drawn by its keyboard widget and
  its own controls: they keep the unit's names. (Its zones' notes also go through the mk2's
  router, `routerLua`, which this firmware does not have: in this host only Key Zones' own Lua
  sends, e.g. its PANIC to each zone's destination - the message the test routes.)

**Tests.** `tests/anton_test.py` (`test_port_map`, the fixture `tests/fixtures/portmap`;
`test_port_map_presets`, data/), with and without `--jack`: the default from the fixture's
device on port 2 and Acid Machine's; the map's routes, `null` dropped and counted, the USB HOST
ports carrying a send to USB_HOST with nothing plugged in, `midi_out` only the chain's output;
the JACK ports' names and order (M3's, then `usbhost1`, `usbhost2`); labels cut to 10 characters
(ASCII and UTF-8); the fixture's overlays relabelled ("Port 1"/"Port 2"/"Off"; "USB DEV 1",
"midi io 2", "CTRL", "USB HOST 1", "ALL PORT 1", "OFF") and one kept ("Port 1"/"Legato"); a
list's value event text; `midi.portName`/`portRoute`; the doubling refused (EREFUSED, the
reason, the log line), bad maps EINVAL, the map unchanged after them; merge accepted; the map not
in the state and kept across a state restore and a reload; back to the default; ENOSOURCE;
Acid Machine's PORT list in the page view; Key Zones' zone 1 on USB DEV 1 reaching `midi_out`
with `usbdev1` to the chain and `"merge": true` (its PANIC: 32 control changes), not by default.
`tests/portmap.sim`: the screen before and after, a list turned, Lua's answers, a refused map,
the default again. `tests/jack_test.py`: the standalone's outputs with `usbhost1`/`usbhost2`.
The fuzz `api` target calls `anton_source_ports` with arbitrary and generated JSON.

**For electra-engine (P3).** Call `anton_source_ports` after every load and state restore with
the processor's map (it is kept across both anyway, but the engine owns it); `None` for the
default. "Off" is `"to": null`; "Chain" `"to": "chain"`; a zynthian MIDI destination `"to":
"port"` plus a connection from the output's JACK port (`stats` `sources[].ports.outputs[id]
.jackPort`; the names in the table above) to that destination. Show a refusal's
`anton_last_error`. Labels: short names; the library cuts at 10. After a map change the page
views' overlay items change: `ANTON_VIEW_CONTROLS_CHANGED` comes for the slot. `jack_out` still
picks the default's interface family; with `ANTON_PORT_DIN1` (the engine's) a preset whose
devices use port 2 now plays on `midi_out` from `midi2`, not `midi1` (§7.3).
