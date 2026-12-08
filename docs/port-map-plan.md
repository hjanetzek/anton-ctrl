# Plan: MIDI ports that mean something in zynthian (port map, labels, a master instance)

Status: plan (2026-12-08), nothing built; to be agreed with the zynthian-ui session
"electra-engine". Asked by the owner: presets' MIDI selectors still show the unit's ports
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
| P1 | `anton_source_ports` (API 10): the map, `midi_out` from the "chain" outputs with the doubling check, USB HOST JACK ports, drops counted; default = today | here | Key Zones with a zone on USB DEV 1 mapped to the chain plays into `midi_out`; a doubled map refused; tests |
| P2 | labels: overlay relabelling in the unit's vocabulary, the firmware's windows, `midi.portName`/`midi.portRoute` | here (firmware) | Acid Machine's PORT list shows the map's labels in the page view and the widget; a fixture using `midi.portName`; tests |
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
options page shows why); labels and UI text stay neutral (no "Electra"), ids may be technical.
