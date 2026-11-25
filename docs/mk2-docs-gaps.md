# The official Electra One documentation (v4.0) against the emulator

Status: 2026-11-23, written from the official documentation set in `data/` (not committed):
the user guide `E1-UserGuide-v4.0.pdf` (169 pages) and the developer guides
`E1-DevelopmentGuides-v4.0/*.pdf`. Our side: `firmware-mk1/` (branch `electra-host`),
`firmware-mk1/SYSEX-API.md`, `LUA-API.md`, `COMMANDS.md`, `docs/mk2-lua-gaps.md`,
`docs/surface-link.md`, `docs/per-preset-contexts.md`, `TODO.md`. The plan for pinning and the
performance page is in `docs/pinning-performance-plan.md`.

## 0. How to read this

**Page references** are PDF page numbers: **UG** the user guide, **SX** `API-SysEx.pdf`,
**FT** `API-FileTransfer.pdf`, **LX** `API-LuaExtension.pdf`, **PF** `JSON-PresetFormat.pdf`,
**PERF** `JSON-PerformanceFormat.pdf`, **DO** `JSON-DeviceOverrides.pdf`.

**Marks:** **[V]** read in the official text or in our code (file given); **[I]** inferred,
not stated anywhere.

**Status values:** **implemented**, **partial**, **missing**, **differs** (we do something the
docs contradict), **ours** (an extension of ours that the docs do not have).

**Which firmware the docs describe.** Each guide says it needs "Firmware version 4.0 or
later" (SX p1, LX p1, FT p1), and the info example is `"versionText":"v4.0.0"` with an mk2
serial `EO2-…` and `hwRevision` 3.0 (SX p7) [V]. The mk1 firmware we run reports
`v5.0.6` (`firmware-mk1/src/settings.h:32`) [V], and the online reference we used before had a
"firmware 5.0" selector (`docs/mk2-lua-gaps.md`, Sources). The community presets in `data/`
use API that these PDFs do not mention: `preset.onEnter`/`onLeave` (HARP, Key Zones, Acid
Machine), the internal clock (`transport.setTempo` …), `midi.at`, `schedule`, the `snapshots`
module, `pipe.subscribe`, `persistJson`/`recallJson`, control `events` [V, grep over
`data/*.eproj`]. So **these PDFs are older than (or a subset of) what the presets target.
Absence from them is not a contradiction**; only an explicit statement is. Both cases are
marked below.

**The docs contradict themselves in places** (§9). Where they do, the more specific statement
and the byte breakdown are taken over the header line.

---

## 1. Ranked gaps

### A. Breaks or changes real presets

| # | Gap | Status | Evidence |
| --- | --- | --- | --- |
| A1 | **Loaded presets stay in memory, suspended.** The mk2 loads and initialises a preset the first time it is used; switching back "does not reinitialize" it; unselected presets are suspended (no MIDI, timers, callbacks or pipes) unless pinned. **Done (P2):** a preset left, not pinned, is suspended (MIDI in, timer, schedule, pipes and clock skipped; its sounding notes and a running clock stopped at suspension, the clock continued at resume) and resumed with `onEnter` only; at most `--max-suspended` (default 4) are kept, the least recently shown evicted with `onExit` | **implemented** | UG p32, p72-73; LX p6; `LUA-API.md` "preset"; `tests/lifecycle.sim`, `tests/contexts.sim`, `tests/realworld.sh` (Euclidean and Cartesian resume playing) |
| A2 | **`preset.onExit` on a switch.** LX: onExit "is not called when user switches to another preset". **Done (P2):** a switch calls `onLeave` only; `onExit` comes at a reload, a removal, an upload into the slot or an eviction | **implemented** | LX p64; `LUA-API.md` "preset"; `tests/lifecycle.sim` |
| A3 | **`transport.onClock` without `transport.enable()`.** LX: the callbacks run "once the transport is enabled" and not "until it is enabled again"; the transport "is disabled by default". We run them regardless (assumption 5 in `docs/mk2-lua-gaps.md`), which Send LFO relies on (it never calls `enable`) | **differs**, deliberately and kept: the 5.x presets (Send LFO) rely on it, newer firmware assumed (2026-11-23) | LX p72-73; `docs/mk2-lua-gaps.md` §"Assumptions", item 5 |
| A4 | **Device `interfaces`** (`"interfaces":["midiUsbDev"]` on Cartesian's SEQ OUT device). **Done:** parsed (`Preset::parseDevice`: `midiIo`, `midiUsbDev`, `midiUsbHost`; none or all three: every interface, as before); a device's messages (controls, SysEx templates) go out on those interfaces only (`Midi::sendMessage`). Lua sends name their interface themselves; no `Device:getInterfaces` in LX, none added | **implemented** | `data/CARTESIAN 1.0 mk2.epr`; not in PF; `tests/interfaces.sim`, `tests/realworld.sh` |
| A5 | **Persisted data, device overrides and performance as slot files** (`data.json`, `devices.json`, `performance.json`) and their SysEx (`02/01 12`, `02/01 0F`, `02/01 11`). `persist`/`recall` work, but into our own file (`ctrlv2/pNNN.json`), which no host can read or write | **missing** | SX p12-17, p28-29; FT p3; `SYSEX-API.md` "Not answered" |

### B. User-visible, no preset breaks without it

| # | Gap | Status | Evidence |
| --- | --- | --- | --- |
| B1 | **Pinning UI:** PIN PRESET in the page selection and the preset menu, the pinned icon in the preset selection, `isPinned` in `02 04`/`02 08`. **Done (P1):** both buttons (blue with an outline while pinned), the icon (`PresetButton`), `current`/`hasLua`/`isPinned` in `02 04` and `isPinned` in `02 08`, an upload into the slot ends its pin, `togglePinPreset` (ours) for `08 13`, buttons and Lua | **implemented** | UG p32-34, p71-73; SX p19-21; `tests/pinning.sim` |
| B2 | **Performance page** (file, SysEx, page, references, macros, toggling) | **implemented** but the swipe and the PERFORMANCE button (P6): the file and its SysEx (P3), the page with simple references, Toggle Performance, the orange bar (P4), macros with setValue, modulate and dataPipe (P5; arithmetic inferred, `docs/pinning-performance-plan.md`) | UG p68-70; PERF; SX p15-17, p29; `tests/performance-file.sim`, `tests/performance.sim`, `tests/performance-macro.sim` |
| B3 | **Swipe gestures:** down from the right (main menu), centre (performance), left (preset menu); up (bottom menu with page buttons). **Done (P6)** but the bottom menu: a swipe up opens the page selection instead [I]; threshold 120 px, at most half sideways, 800 ms (ours, [I]) | **implemented** (bottom menu: differs) | UG p6-7, p30, p70, p74; `TaskReadLCDTouch.cpp` `detectSwipe`; `tests/swipe.sim`, `tests/swipe-window.sim` |
| B4 | **Main menu** (PRESETS, PAGES, DEVICES, SNAPSHOTS, CAPTURES, PATCH REQUEST, ROUTER, USB HOST, SETTINGS, REBOOT, SLEEP). **Done (P6)**: the layout of UG p31; DEVICES, CAPTURES, ROUTER, SETTINGS dimmed (no window for them on this model) | **partial** | UG p30-31 (screenshot); `Windows/MainMenu.cpp` |
| B5 | **Preset menu contents:** the mk2 has SEND CONTROLS, SET DEFAULTS (explicit defaults only), SET ALL DEFAULTS, RANDOMIZE, PIN PRESET. **Done (P6)**, plus RESTART (ours) in the empty fifth cell; REQUEST moved to the main menu (PATCH REQUEST); user functions blue | **implemented** | UG p71-72 (screenshot); `PresetFunctions.cpp`; `tests/presetmenu.sim` |
| B6 | **Devices window** (device overrides: port and channel per device, swap on clash) | **missing** | UG p34-36 |
| B7 | **Snapshot morphing and randomisation** (sliders under the top two rows, two knobs each) | **missing** | UG p38-40; `SnapshotsView.cpp` has LOAD, LOAD & STAY, SHOW BANKS, REMOVE, SAVE only |
| B8 | **Settings screens** (Interface, Preset Banks, Remote Knobs, MIDI Control, Buttons with Alt mode, System Info) and the options behind them that the config file lacks: control set mode Global/Local/Custom (we have `activeControlSetType`), pot-touch selections, double-tap and long-touch actions, brightness, Alt mode, default-layout switch | **missing** (UI); **partial** (config) | UG p51-67; `Config/Config.cpp`, `Config/UiFeatures.h` |
| B9 | **Remote Knobs** (36 CC slots mapped to the 6×6 grid of every page and the performance page, inbound routing, outbound echo) | **missing** | UG p54-60 |
| B10 | **Captures** (record/play one SysEx message per slot, 12 × 36 per project) and their SysEx `02 30/31`, `05/04/06 32`, `14 33`, `7E 31` | **missing** (NACKed) | UG p40-42; SX p24-26, p32-35, p38-39, p50 |
| B11 | **Commands** the UG names: Toggle Performance (done, P4: `togglePerformance`), Toggle Alt Mode (UG p62, p66, p70); a pin command is not named anywhere (ours: `togglePinPreset`, P1) | **partial** | `COMMANDS.md` list |

### C. Nice to have

| # | Gap | Status | Evidence |
| --- | --- | --- | --- |
| C1 | Router as a 6×6 matrix with a MIDI monitor and log window | **missing** (config booleans only) | UG p42-46; `Config.cpp` keys `midiIoToUsbDev` … |
| C2 | File API: locations `modules`, `presets`, `updates`, `assets`; types `luaModule` (extra Lua files per slot, `require`), `deviceList`, `datafile`, `performance`, `firmware`, `bootloader`, `ui` | **missing** (refused) | FT p2-3, p6-7; `src/Midi/FileTransfer.cpp:66-160, 345-375` |
| C3 | Lua constants `VT_THIN`, `VT_VALUEONLY`, `VT_DIAL`, `VT_CHECKBOX`, `TOP_LEFT` … `BOTTOM_RIGHT`, `MODEL_ANY`, `MODEL_MINI_MK1`; globals `yield()`, `delay()` (we have `helpers.delay` only) | **missing** | LX p69-70, p85-87; `luaExtension.cpp:33-110`, `luaHelpers.h:60-72` [V]. No preset in `data/` uses them [V] |
| C4 | Lua debugging `7C 00/01` (line trace) | **missing** (unknown operation → NACK) | SX p46-47 |
| C5 | Sleep from the screen, REBOOT with held keys (no default preset / bootloader) | **partial** (`sleep`, `reboot` commands exist) | UG p18-19, p49-50 |
| C6 | Control variant `outline` (PF) | **missing** (not parsed) | PF p15; no `"outline"` in `Model/Control.cpp` [V] |

---

## 2. SysEx API (SX) message by message

Op/resource as in SX p3. "Ours" refers to `firmware-mk1/SYSEX-API.md` unless a file is given.

### 2.1 Queries

| Message | Official | Ours | Status |
| --- | --- | --- | --- |
| `02 7F` → `01 7F` info | p6-7: `versionText`, `versionSeq`, `serial`, `hwRevision` | the four, plus `model`, `modelNum`, `surface`; `versionText` v5.0.6, `hwRevision` 2.00 (`MidiOutput.cpp:500-510`) | implemented; extra keys **ours**; version values open (TODO.md) |
| `02 7E` → `01 7E` runtime | p7-8: `freePercentage` | `freePercentage` (`MidiOutput.cpp:472`) | implemented |
| `02 01 [bank slot]` preset | p8-10 | yes | implemented |
| `02 0C [bank slot]` Lua | p10-12 (main script only) | yes | implemented |
| `02 0F [bank slot]` device overrides | p12-13 | NACK | **missing** |
| `02 12 [bank slot]` persisted data | p14-15 | NACK | **missing** (the data exists, in `ctrlv2/pNNN.json`) |
| `02 11 [bank slot]` performance | p15-17 | yes (P3) | implemented |
| `02 02` configuration | p17-18 | yes | implemented (our config is the mk1's v2 shape; `configv4.cfg` keys such as `midiControl` partly) |
| `02 04` preset list | p18-20: `current`, and per preset `hasLua`, `isPinned` | all of them (P1) | implemented |
| `02 08 bank slot` slot info | p20-21: `isPinned`, `files` [name, md5] | `isPinned` (P1); no `files` | **partial** |
| `02 05 {projectId}` snapshot list | p21-22 | yes | implemented |
| `02 03 {projectId,bank,slot}` snapshot | p22-24 | yes | implemented |
| `02 31`, `02 30` captures | p24-26 | NACK | **missing** |
| `02 10` USB host devices | p26-27 | yes | implemented |
| `02 7C` app info, `02 41` parameter map, `02 50/51/52` | not in SX | yes | **ours** |

### 2.2 Uploads

| Message | Official | Ours | Status |
| --- | --- | --- | --- |
| `01 01` preset | p27-28 (to the selected slot, activated at once) | yes (deletes the slot's script, `SYSEX-API.md`) | implemented; whether the mk2 deletes `main.lua`, `devices.json`, `performance.json` on `01 01` is not stated (open) |
| `01 0C` Lua | p28 | yes | implemented |
| `01 0F` device overrides | p28-29 | NACK | **missing** |
| `01 12` persisted data | p29 | NACK | **missing** |
| `01 11` performance | p29-30 | yes (P3): checked, a malformed or invalid one NACKed | implemented |
| `01 02` configuration | p30 | yes | implemented |

### 2.3 Persistent commands

| Message | Official | Ours | Status |
| --- | --- | --- | --- |
| `05 01 bank slot` remove preset | p30 | yes | implemented |
| `05 0C bank slot` remove Lua | p31 | yes | implemented |
| `05 02` remove config | p31 | yes | implemented |
| `05 06 {…}` remove snapshot | p31-32 | yes | implemented |
| `05 32 {…}` remove capture | p32 (header line repeats `05 06`, byte list says `0x32`) | NACK | **missing** |
| `05 08 bank slot` clear slot | p32-33 (header repeats `05 01`, byte list `0x08`) | yes | implemented |
| `04 06 {…}` update snapshot | p33 | yes | implemented |
| `04 32 {…}` update capture | p33-34 (header says `04 06`) | NACK | **missing** |
| `06 06 {…}` swap snapshots | p34-35 | yes | implemented |
| `06 32 {…}` swap captures | p35 (header says `06 06`) | NACK | **missing** |
| `02 38`, `04 37`, `05 37`, `05 38` snapshot banks | not in SX | NACK | not documented in v4.0; nothing to do until a host uses them |

`SYSEX-API.md` listed captures as `02 30, 02 31, 04 06, 05 06, 06 06, 14 33, 01 30`. The
`04/05/06 06` were the doc's header typos; captures are resource `0x32` (SX p32-35 byte
lists). Fixed (P0): `04 32, 05 32, 06 32`.

### 2.4 Runtime commands

| Message | Official | Ours | Status |
| --- | --- | --- | --- |
| `09 08 bank slot` switch slot | p35-36 | yes | implemented (the mk2 resumes a loaded preset: A1) |
| `04 08 {bankNumber, slot, preset}` load preloaded preset | p36: copies `ctrlv2/presets/<ns>/<name>` into the slot and activates it | answered (`SysexApi::updatePresetSlot`, `SysexApi.cpp:477-501`); the `presets` location cannot be filled (C2) | **partial** |
| `04 08` with a "pinned" document | **not in SX** | NACK; was planned in `SYSEX-API.md` and per-preset-contexts S4, dropped (P0) | the premise is not in the v4.0 docs (§3) |
| `09 0A page` | p36-37 (page 0..11) | yes | implemented |
| `09 0B set` | p37 (0..2) | yes | implemented |
| `14 08 bank slot` select slot | p37-38 | yes | implemented |
| `14 09 {projectId,bank,slot}` select snapshot slot | p38 | yes | implemented |
| `14 33 {…}` select capture slot | p38-39 | NACK | **missing** |
| `08 0D text` (and `08 0C`) Lua command | p39-40 (65,535 bytes; p40 also "limited to 128 characters" for the legacy form) | yes, up to the 64 KB control-port datagram | implemented |
| `08 08 [bank slot]` reload slot | p40: terminates the running instance; re-initialises Lua, device overrides and performance | yes (preset and Lua) | implemented for what we store |
| `14 07 id {name,color,visible,value{id,text}}` | p40-42 | yes | implemented |
| `14 0E id valueIndex text` | p42-43 (value index table 0x00-0x08) | yes | implemented |
| `14 77 text` bottom bar | p43 (40 chars, empty restores) | yes | implemented |
| `14 7B port` events port | p43-44 | yes | implemented |
| `14 79 flags` subscribe | p44: bits 0-6; "currently only Page events and Pots events are supported" | `flags` as documented, plus an optional second byte (`flags2`) | implemented; `flags2` **ours** |
| `7F 7D on level` logger | p44-45 | yes | implemented |
| `14 7D port [reserved]` log port | p45-46 | yes | implemented |
| `7F 7A cmd [reserved]` repaints | p46 | yes | implemented |
| `7C 00/01` Lua line debugging | p46-47 (operation `0x7C`) | unknown operation → NACK | **missing** (C4) |
| `03 00/01` MIDI learn | p47 | yes | implemented |
| `7F 78` reboot | p47 | yes | implemented |
| `7F 76` screenshot, `7F 75` save, `7F 7F` update mode, `14 7E`, `08 13`, `09 50`, `14 51`, `14 53-56`, `7E 04` as a command | not in SX | yes | **ours** (`7E 04` "switch the snapshot bank" as a host command: SX knows `7E 04` only as an event the controller sends, p53) |

### 2.5 Events the controller sends

| Event | Official | Ours | Status |
| --- | --- | --- | --- |
| `7E 01 tid tid` ACK, `7E 00 tid tid` NACK | p48-50; transaction id 0 0 when none was sent | yes (`MidiOutput.cpp:299-337`) | implemented |
| `7E 02 bank slot` preset switch | p50 | yes | implemented |
| `7E 03` snapshot (list) change | p50, p53 | yes | implemented |
| `7E 31` capture list change | p50-51 | no | **missing** (with captures) |
| `7E 0A pot id(2) touched` pot touch | p51 (pot 0..11) | yes (`MidiOutput.cpp:244-260`) | implemented |
| `7E 05` preset list change | p51 | yes | implemented |
| `7E 06 page` page switch | p51-52 | yes | implemented |
| `7E 07 set` control set switch | p52 | yes | implemented |
| `7E 08 bank` preset bank switch | p52 | yes | implemented |
| USB host change | p53 says `7E 08`, the same bytes as the bank switch | `7E 09` (`ElectraCommand.h:123`) | doc typo [I]; keep `7E 09` |
| `7E 04 bank` snapshot bank switch | p53 | yes | implemented |
| `03 {json}` MIDI learn info | p54 | yes | implemented |
| `7F 00 text` log | p54-55 | yes | implemented |
| `7E 2D size×4` transfer progress | FT p9-10 | yes | implemented |
| `7E 60`, `7E 61`, `7E 62`, `7E 63` (the value change, `7E 0D` until P0) | not in SX | yes | **ours** |

---

## 3. Conflicts with the codes we invented

The codes of `docs/surface-link.md` §6a-6c and `firmware-mk1/SYSEX-API.md`:

| Ours | What the v4.0 docs assign there | Verdict |
| --- | --- | --- |
| Resources `0x50`-`0x56` (`09 50`, `02 50`, `14 51`, `02 51`, `02 52`, `14 53`-`14 56`) | nothing. The resource bytes in use are `0x01`-`0x12`, `0x2D`-`0x2F`, `0x30`-`0x34`, `0x77`, `0x79`-`0x7B`, `0x7D`-`0x7F` (SX p3-47, FT p3-9) | **no conflict** |
| Events `7E 60`, `7E 61`, `7E 62`, `7E 63` (the value change was `7E 0D`; moved in P0) | nothing. Events in use: `7E 00`-`08`, `0A`, `2D`, `31` | **no conflict**. `7E 0D` sat in the low range the official events grow into (`09`, `0B`, `0C` are next) [I]; moved to `7E 63` (P0), so all our events are one block. The DrivenByMoss provider documented `7E 0D` (not in its normal path) |
| Resource `0x41` (`02 41` parameter map), `0x13` (`08 13` commands) | nothing | no conflict. `docs/surface-link.md` §6a says the mk2 answers `02 41` too; the v4.0 docs do not mention it |
| `14 79 flags flags2` (second byte) | one byte (SX p44) | no conflict as long as hosts send the second byte only to us (they check the info reply's `surface`) |
| Resource `0x7C` (`02 7C` app info) | operation `0x7C` (`7C cmd`, debugging, SX p46-47) | different byte positions, **no conflict**; `7C cmd` is NACKed here |
| `04 08` with a `pinned` document (planned, S4; dropped in P0) | `04 08` is **Load Preloaded preset** with `{bankNumber, slot, preset}` (SX p36). No pin message exists in SX, FT or LX | **conflicting plan.** Do not overload `04 08`. Pinning is read-only over SysEx (`isPinned`, SX p19-21). For hosts and tests use `08 13` with a pin command (ours) |
| Upstream's Electra Link | operation `0x0A` (`F0 00 21 45 0A <opcode> <base64> F7`, `src/Link/LinkRecords.h:113-119`) | not ours and not in SX; no overlap with ours |

---

## 4. File transfer (FT)

| Item | Official | Ours | Status |
| --- | --- | --- | --- |
| Card layout | `ctrlv2/slots/bNN/pNN/{preset.json, main.lua, devices.json, data.json, performance.json}`, `ctrlv2/snaps/<projectId>`, `ctrlv2/captures`, `ctrlv2/lua/<ns>`, `ctrlv2/presets/<ns>`, `configv4.cfg` (p1-3) | flat files per slot (`Context::formatPresetFilename`), persist file `ctrlv2/pNNN.json` | **differs** (invisible to hosts as long as the API maps descriptors to our names) |
| `01 2D`, `01 2E id size×4`, `01 2F id data`, `04 2D {files}` | p3-7 (atomic, md5 checked, files stay in the cache on failure) | yes | implemented |
| Commit locations | `slots`, `updates`, `assets`, `modules`, `presets`, `root` (p6) | `slots`, `root` | **partial** |
| Commit types | `firmware`, `bootloader`, `preset`, `lua`, `luaModule`, `ui`, `config`, `deviceList`, `datafile`, `performance` (p7) | `preset`, `lua`, `performance` (slots, P3), `config` (root) | **partial**: `deviceList`, `datafile` belong to A5/B6; `luaModule` (`path`, several Lua files per slot, `require`) is C2 |
| `bankNumber` 0..5, `slot` 0..11 | p6 | 0-based (`FileTransfer.cpp:107-118`) | implemented |
| `02 34 {location…}` list | p7-8 (`version`, `path`, `exists`, `files` with md5) | `slots` and `tmp` | **partial**; `tmp` is ours |
| `05 34 {location…}` remove all | p9 | `tmp` | **partial** |
| `02 35`, `05 35`, `07 36`, `05 36` | not in FT | yes (`tmp`/`screenshot`) | **ours** |
| 8-bit payloads | p4-5: "7-bit encoded data", no packing scheme given | 7-bit text only | same as the docs say; firmware/bootloader/ui uploads would need the unstated packing |

---

## 5. Lua extension (LX), module by module

"Shim" = `docs/mk2-lua-gaps.md`. Functions were checked by extracting every documented
`module.f(` and `<object>:m(` from LX and grepping the registration tables
(`firmware-mk1/src/Lua/*`, `apps/controller/src/Lua/*`, `Midi/MidiCallbacks.cpp`) [V].

| Module (LX pages) | Status | Notes |
| --- | --- | --- |
| Script structure, init order (p3-6) | implemented | Order main chunk, `onLoad`, value functions with defaults, `onReady`, then events: ours too. Re-entry without re-init: A1 (P2) |
| `controls`, `Control` (p6-14) | implemented | `setSlot(slot[, page])`, callbacks, `repaint`, `print` all present. Variant numbers: C3. Our `controls.get` raises for a missing control; LX says nothing about missing ids |
| `controller` (p14-16) | implemented | `getModel` answers `'mk2'`/`'mini'` (and `mk1` with `--model mk1`). `MODEL_ANY`, `MODEL_MINI_MK1` missing (C3) |
| `pipe` (p16-17) | implemented, superset | Confirmed: `acquire(name)` → number, `send(id, float)` "delivered to all presets that are listening", `release(id)` frees it "for other presets". **`subscribe`/`unsubscribe` are not in LX**: the documented listener is the performance page's `dataPipe` mode (PERF p7-8). Pipe names up to 14 characters in PERF; ours 31. PERF addresses the sender with `bankNumber` 0..5 and `slot` 0..11; our `pipe.subscribe` (from Euclidean) takes 1-based bank and slot |
| `devices`, `Device` (p17-20) | implemented | `getByPortChannel`, `create`, `setRate`/`getRate` present. LX says device ids 1..32, PF says 1..16 (§9) |
| `events` (p20-22) | implemented | Only `PAGES` and `POTS` "currently supported" (p20). `onPageChange`, `onPotTouchChange`; the example spells it `onPotTouch`, and we call both (`luaEvents.cpp:68-81`) [V] |
| `graphics` (p22-26) | implemented | All functions. `fillCurve` segment constants `TOP_LEFT` … missing (C3) |
| `groups`, `Group` (p26-30) | implemented | `setSlot(slot, w, h)`, spans, `setVariant(VT_DEFAULT/VT_HIGHLIGHTED)` |
| `helpers` (p30-31) | implemented | `slotToBounds`, `boundsToSlot`; ours has more |
| `info` (p31) | implemented | `info.setText` |
| Logger `print` (p31-33) | implemented | prefixed `lua:` |
| `Message` (p33-37) | implemented | |
| MIDI callbacks (p37-45) | implemented | |
| MIDI functions (p45-54) | implemented | `sendControlChange14`, `sendNrpn(…, lsbFirst, reset)`, `flush` present |
| `overlays`, `Overlay` (p54-56) | implemented | LX documents only `get`, `create`, `print`; our object methods come from the 5.0 reference |
| `pages`, `Page` (p56-59) | implemented | |
| `parameterMap` (p59-62) | implemented | `modulate(dev, type, num, -1..1, depth 0..100)`: "sent, but it is not saved in the Parameter Map or processed by Lua callbacks" (p60) - present (`luaParameterMap.h:57`), the primitive the performance page's macros need |
| `patch` (p62-64) | implemented | |
| `preset` (p64-65) | implemented | LX documents `onLoad`, `onReady`, `onExit` only; `onExit` "is not called when user switches to another preset" (A2, done in P2). `onEnter`/`onLeave` are not in LX (presets use them). `preset.userFunctions` (`pot1`..`pot12`, `call`, `name`, `close`) implemented (`luaHooks.cpp:400-440`) |
| SysEx byte functions, `SysexBlock` (p65-69) | implemented | |
| System: `persist`, `recall`, `yield`, `delay` (p69-70) | **partial** | `persist`/`recall` present; stored as the slot's `data.json` on the mk2 (SX p14, FT p3), ours `ctrlv2/pNNN.json` (A5). `yield()` and global `delay(ms)` missing (C3) |
| `timer` (p70-72) | implemented | Confirmed: disabled by default, "starting rate is 120 BPM" (= 500 ms, which our new contexts use), period 10..60000 ms. `onTick()` has no argument in LX; ours passes `ticks` (Cartesian uses it) |
| `transport` (p72-75) | **differs** (A3); internal clock not in LX | LX: external clock only, `enable`/`disable`/`isEnabled`, callbacks with `midiInput`. `setTempo`, `startClock` …, `setClockSource`, `setClockOutputs` are not in LX |
| `Value` (p75-80) | implemented | `setRange(min, max, default, …)`, `overrideValue`, `cancelOverride`; formatter and function signatures `(valueObject, value)` |
| `window` (p81) | implemented | `repaint`, `stop`, `resume` |
| Data structures, globals (p81-87) | **partial** | Present: ports, interfaces, origins `INTERNAL`/`MIDI`/`LUA`, `PT_*` incl. `PT_RELCC`, `PT_NONE`, control sets, pots, colours, bounds, MIDI types, event flags, touch events. Missing: C3 |
| Not in LX at all | **ours** (from the 5.0 reference or inferred) | `snapshots`, `schedule`, `midi.at`, `json`, `persistJson`/`recallJson`, `surface`, `commands`, `dmx`/`osc`/`midici` stubs, `EVENT_*` |

### 5.1 Our assumptions against the docs

| Assumption (`docs/mk2-lua-gaps.md`, `TODO.md`) | v4.0 docs | Verdict |
| --- | --- | --- |
| Internal clock semantics (enable arms, pulses only between start and stop, Start/Stop/Continue out, callbacks with `{internal=true}` from the 1 ms task) | not documented | unconfirmed |
| Transport callbacks without `transport.enable()` (item 5) | "Once the transport is enabled, the transport.onClock() is run … will not be called until it is enabled again" (LX p72) | **contradicted** for v4.0; keep for Send LFO, record as a newer-firmware assumption |
| `getBpm` measured over 24 pulses; `setTempo` fractions | not documented | unconfirmed |
| `midi.at` (256 pending, `schedule.now()` clock) | not documented | unconfirmed |
| Snapshots 12 banks × 36 slots, per project id, shared by slots with the same project | UG p37: "12 banks, with 36 snapshots per bank", "stored per preset project ID" | **confirmed** |
| Snapshot numbering 1-based in Lua | SysEx uses 0-based `bankNumber`/`slot` (SX p22-23, p53); the screen shows "1-19" for bank 1 slot 19 (UG p38) | 1-based is the screen's convention; the Lua module is undocumented: unconfirmed |
| `snapshots.move` replaces the destination | SX `06 06` "If one of the slots is empty, the operation becomes a simple move instead of a swap" (p34) | **differs**: the SysEx operation swaps; check whether Lua `move` should swap too |
| A snapshot saves every control | UG p37: except controls whose message type is None | check ours excludes `none` |
| Pipes: addressed by the sender's bank and slot and a name | PERF p7-8 (`pipe: {name, bankNumber, slot}`), LX p16 | **confirmed** (0-based in PERF) |
| Pipes carry a float | LX p17 "a floating-point number" | **confirmed** |
| A pipe needs the sender running | UG p72-73: a suspended preset's "Data pipe logic" is paused; a pinned one keeps generating "Data pipe output" | **confirmed** |
| Pipe limits 16 pipes, 32 subscriptions, 64 queued, 31-char names | names "maxLength = 14" (PERF p8); nothing else | names: **differs** (ours longer, harmless); rest unconfirmed |
| `pipe.subscribe` replace rule, a preset hearing its own pipes | not documented (`subscribe` itself is not in LX) | unconfirmed |
| `EVENT_*` numbers, control `events` in the preset | not in PF or LX | unconfirmed |
| Touch constants `DOWN` 1, `MOVE` 2, `UP` 3, `CLICK` 5, `DOUBLECLICK` 6 | names confirmed (LX p86), values not given | names confirmed |
| The active value: knob touch + tap or next/previous | UG p17: hold the knob, tap the control, or press [SECTION 2] (next) / [SECTION 3] (previous) | **confirmed** (our `14 56` next/prev, `switchHandleNext/Prev`) |
| Persist file one per slot | `data.json` per slot (SX p14, FT p3) | **confirmed** (name and place differ, A5) |
| `controls.get` raises for a missing id | not stated | unconfirmed |
| Lifecycle as for "a preset the mk2 does not keep in memory" (`LUA-API.md:195`, before P2) | every preset stays in memory once loaded (UG p32, LX p6) | was contradicted (A1, A2); `LUA-API.md` rewritten in P2 |
| `timer.setPeriod` accepts fractions | "number … (10..60000)" | unconfirmed |

---

## 6. Preset format (PF)

PF is the version-2 schema (types `fader`, `list`, `pad`, `vfader`, `adsr`, `adr`,
`dx7envelope`, PF p14-15); it says nothing about the mk2 additions the `data/*mk2.epr` files
carry. Their keys were listed from the files [V].

| Item | Source | Ours | Status |
| --- | --- | --- | --- |
| Top level `version`, `name` (20), `projectId` (20), `pages`, `devices`, `overlays`, `groups`, `controls` | PF p1-5 | parsed | implemented |
| `targetDevice` (`mk2`, `mini`) | mk2 .epr files | ignored; Mini projects via `tools/eproj_convert.py` | partial (TODO: Mini) |
| Page `defaultControlSetId` | PF p7 | parsed (`Model/Page.cpp`) | implemented |
| Device `rate` (10..1000 ms) | PF p8 | parsed (`Preset.cpp:963`) | implemented |
| Device `interfaces` | Cartesian mk2 .epr | parsed, honoured when sending | implemented (A4) |
| Overlay text and 48×18 XBM bitmaps | PF p8-10 | parsed | implemented |
| Group `variant` (`default`, `highlighted`) | PF p12, PERF p9 | parsed | implemented |
| Control types `fader`, `list`, `pad`, `vfader`, `adsr`, `adr`, `dx7envelope`; also `ar`, `ahdsr`, `adssr` (UG p24), mk2 `custom`, `relative`, `xypad`, `textBox` | PF p14-15; UG p21-26; .epr files | all parsed and drawn (`Model/Control.cpp:270-300`) | implemented (UG's "FOUR STAGE" envelope is presumably `dx7envelope` [I]) |
| Variants `default`, `thin`, `outline`, `valueOnly`, `dial`; mk2 `checkbox` | PF p15; Acid Machine .epr | all but `outline` (`Control.cpp:360-380`) | partial (C6) |
| Modes `default`, `unipolar`, `bipolar`, `momentary`, `toggle` | PF p16 | parsed | implemented |
| `inputs` (`potId`, `valueId`) | PF p17-18 | parsed | implemented |
| Value `min`/`max`/`defaultValue`/`formatter`/`function`/`overlayId` | PF p18-20 | parsed | implemented |
| Message types (incl. `spp`, `tune`, `start`, `stop`, `atpoly`, `atchannel`), `onValue`/`offValue`, `lsbFirst`, `signMode`, `bitWidth`, SysEx `data` templates | PF p20-24 | parsed (`Model/Message.cpp`, `Midi/SignMode.cpp`) | implemented |
| Control `events` (touch/switch begin/end/press/release with lua/message/command actions) | mk2 .epr (Cartesian, Euclidean); not in PF | parsed (`Model/ControlEvents.cpp`) | implemented, semantics unconfirmed |
| **MESSAGE / LOGIC buttons** in Euclidean's editor SVG | `data/euclidean3.svg:113-118, 205-210` | these are **Custom controls** named `MESSAGE` (id 19) and `LOGIC` (id 270), drawn by Lua; the editor shows only a dashed placeholder (`data/Euclidean 1.2 mk2.epr`) [V] | **not a gap**: `TODO.md` ("mk2-only control types … MESSAGE and LOGIC") and `docs/fidelity-findings.md:239` misread them |

---

## 7. Device overrides (DO) and the performance format (PERF)

### 7.1 Device overrides

- **What:** `devices.json` in the slot, `{"version":1,"devices":[{id, name, port, channel,
  rate, instrumentId}]}` (DO p1-3, SX p12-13). It changes ports and channels "without modifying
  the preset itself" (SX p12, UG p34). Edited on the Devices screen: 16 channels per port, a
  form with port and channel, swapping on a clash (UG p34-36).
- **SysEx:** `02 0F [bank slot]`, `01 0F` (to the selected slot); FT type `deviceList`;
  `08 08` re-initialises it (SX p40).
- **Ours:** none of it (NACK, refused type, no window). **Missing.**
- **Gaps in the doc:** DO's introduction is the performance text pasted (DO p1); `port` is a
  number 1..2 in DO p3 but `"port1"` in the SX example (p13); `instrumentId` is in the example
  only.

### 7.2 Performance

Summarised here; the plan is `docs/pinning-performance-plan.md`.

- One extra page per preset, `performance.json` in the slot, "must always be associated with a
  preset" (PERF p1). Introduced "in firmware version 4.0" (PERF p1).
- `references`: `controlSetId` (1..3) and `potId` (1..12) place it; `controlId` (simple
  reference) or `valueRefs` (multi-reference: up to 16, each `controlId`, `valueId`, `mode`
  `setValue` | `modulate` (+`depth`) | `dataPipe` (+`pipe {name, bankNumber, slot}`); `name`
  required, 14 chars) (PERF p2-8). `groups` without `id`/`pageId` (PERF p3, p8-9).
- SysEx `02 11 [bank slot]`, `01 11` (SX p15-17, p29-30); FT type `performance`.
- **Ours:** none. **Missing.**

---

## 8. User guide features against the emulator

| Feature (UG pages) | Emulator | Status |
| --- | --- | --- |
| Six buttons; default mapping: left three = control sets, right top = patch request, right middle = snapshots, right bottom = MENU (p2) or page selection (p11) | F1-F6; right bottom opens the page selection (README) | implemented (the UG contradicts itself on [RIGHT-BOTTOM], §9) |
| Hold [RIGHT-BOTTOM] and touch a knob to preview a page (p12) | page selection follows the held button (`PageSelection.cpp:42-48`) | implemented [V partly] |
| Status bar with port activity, "2 devices" for two USB host devices (p4-5) | status bar from the mk1 | implemented (TODO: indicator mix-up) |
| Bottom bar: preset, page, info text, mode indicators (p4, p6) | yes; mode indicators (Alt, MIDI learn) not checked | partial |
| Bottom menu (swipe up: page buttons, status bar hidden) (p6-7) | none | **missing** (B3) |
| Active control set by buttons or touch (p5-6, p14) | yes | implemented |
| Control detail by long touch or knob + [LEFT-TOP]; lock icon; double-tap reset (p14-17) | yes | implemented |
| Active value of envelopes by knob hold + tap or SECTION 2/3 (p17) | yes | implemented |
| Preset selection: 6 banks × 12, tap or knob touch, bank buttons (p31-33) | yes | implemented |
| Loaded presets kept, suspended (p32) | kept, suspended (P2) | implemented (A1) |
| Pinned icon in the preset selection (p32, p73) | none (`PresetButton::setFlag` draws a three-bar mark at the top left, but no window uses `PresetButton`) | **missing** (B1) |
| Page selection with PERFORMANCE and PIN PRESET buttons (p33-34) | both (P1, P6) | implemented |
| Main menu (p30-31) | the window, four items dimmed (P6) | **partial** (B4) |
| Devices / device overrides (p34-36) | none | **missing** (B6) |
| Snapshots: LOAD, LOAD & STAY, SHOW BANKS, REMOVE, SAVE CURRENT; 6×6 grid with "bank-slot" labels (p36-38) | yes | implemented |
| Snapshot morphing and randomisation (p38-40) | none | **missing** (B7) |
| Captures (p40-42) | none | **missing** (B10) |
| Patch request (p42) | yes | implemented |
| Router matrix and MIDI monitor (p42-46) | config only | **missing** (C1) |
| USB host window, port assignment, SAVE DEVICE ASSIGNMENTS (p46-49) | window (`UsbHostPorts.cpp`), config `usbHostAssigments` | partial |
| Settings tabs (p51-67) | config file only, partly | **missing** UI (B8) |
| Remote Knobs (p54-60) | none | **missing** (B9) |
| MIDI Control: learn new, assign commands, inbound routing (p61-65) | `midiControl` in the config, all commands reachable (`COMMANDS.md`) | partial (no learn, no screen) |
| Buttons: commands per button, Alt mode, default layout switch (p65-66) | `hardware.buttons` (`primary`, `knobTouch`) | partial (no Alt mode, B11) |
| System info (p66-67) | `02 7F`, `02 7E` | partial (no screen) |
| Reboot with held keys, Sleep, wake with [RIGHT-BOTTOM] (p18-19, p49-50) | `reboot`, `sleep` commands | partial (C5) |
| Performance page (p68-70) | simple references (P4), macros (P5); no swipe yet (P6) | **implemented** (B2) |
| Preset menu (p71-74) | FUNCTIONS window with other actions | **differs** (B5) |
| Preset user functions, `close`, blue buttons, knob touch (p73-74) | yes | implemented |
| Web editor, account, firmware update (p75-162) | the web editor works against the emulator over ALSA (README) | out of scope |
| Bootloader, USB disk mode (p163-169) | the card is a directory (`--card`) | out of scope |

---

## 9. Inconsistencies inside the docs

Worth knowing before trusting a single sentence:

- **[RIGHT-BOTTOM]** is [MENU] in UG p2 but opens the page selection in UG p11; UG p30 opens
  the menu by a swipe.
- **USB host change event** `7E 08` (SX p53) collides with the bank switch `7E 08` (SX p52).
- **Capture messages** repeat the snapshot header `0x06` while their byte lists say `0x32`
  (SX p32-35). `02 08`'s response header says `01 04` (SX p20).
- **Lua command length:** 65,535 bytes (SX p39), 65,353 (LX p2), 128 characters (SX p40).
- **Devices:** up to 16 (PF p7, DO p2), 32 (UG p29, LX p17).
- **DO** begins with the performance description (DO p1). The **PERF** example's groups carry
  `id` and `pageId`, which PERF p3 says performance groups do not have (PERF p10); the SX
  example has a `channel` in a value reference and `depth` on a `setValue` (SX p16-17).
- **`02 11`**: the "currently active preset" form is printed with bank and slot bytes
  (SX p15).
- **Persisted data** is "a JSON file" whose example is written in Lua table syntax (SX p15).
- **LX** says scripts "cannot create new objects" (p1) and documents `devices.create` and
  `overlays.create` (p18, p55).

## 10. What upstream's Electra Link reveals (not in the docs)

`firmware-mk1/src/Link/` (upstream, Martin Pavlas, 2026-09-26; "byte for byte the mk2's",
`apps/link/README.md`) carries mk2 concepts [V]:
- a preset list with flags `Live`, `Pinned`, `OnScreen` (`LinkRecords.h:361-380`): the mk2
  tracks running and pinned presets separately;
- a **master performance** view: the controls a second panel subscribed to, "gathered from
  whichever presets they live in", including background ones (`LinkRecords.h:426-441`). This is
  the link's own view, not the performance page of PERF, which belongs to one preset.
