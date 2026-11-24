# Brainstorm: an Electra-like UI inside zynthian, the JAM via DrivenByMoss

Status: brainstorming (2026-11-24), for discussion between the owner, the DrivenByMoss agents
(drivenbymoss-rust, the surface link) and the zynthian agents (the zynthian-ui fork). Nothing
decided or built. It questions the path in `docs/zynthian-integration.md` §2.4 ("chains as
groups", with the Electra emulator as the UI and a zynthian ctrldev driver) and proposes an
alternative and a hybrid.

Background documents:
- electra-one: `docs/zynthian-integration.md` (§2.4 chains as groups, the owner's decisions,
  steps Z1-Z5), `docs/surface-link.md` (the generic 6×6 page surface; §6b rows and selection,
  §6c the page view and input, agreed and tested with DrivenByMoss), `docs/lv2-to-electra.md`
  (page layout from zynthian's controller model, `tools/lv2/electra_layout.py`),
  `docs/per-preset-contexts.md`, `docs/pinning-performance-plan.md` (several presets in memory,
  pinned and suspended).
- zynthian-ui fork: `docs/architecture.md` (ctrldev drivers, zctrls, signals, snapshots/ZS3,
  zynseq automation), the existing DrivenByMoss drivers.
- drivenbymoss-rust: `doc/SURFACE_LINK.md`, the Electra controller, the JAM controller, the
  generic provider (branch `generic-provider`).

## 1. The owner's decisions that stand

From `docs/zynthian-integration.md` §2.4 (2026-11-24), independent of the path chosen:
1. Two modes: an Electra runs in **mk2 mode** (standalone) or **DAW mode** (a host defines what
   it shows); zynthian is the first host.
2. A **group is a whole chain**: MIDI processors, sound engine, audio effects, mixer strip,
   plus Electra sequencers and modulation sources; every parameter of the chain can be driven
   by those sources through **learn**.
3. Sequencer and modulation sources are **pinned** (keep running) by default.
4. The **chain model lives in zynthian**: sources, their state, learn and modulation bindings
   are part of zynthian's chain state and snapshots.

## 2. The question

Should the "Electra" for zynthian be

- **A. the Electra emulator as the UI** (the current §2.4 path): zynthian's chains become
  host-defined groups in the Electra firmware (step Z1), a zynthian ctrldev driver generates a
  preset per processor, uploads and caches them, and keeps values and texts in sync over SysEx;
  or
- **B. an Electra-like UI inside zynthian**: zynthian itself provides the page model (chains as
  groups, processors as slots, 6×6 pages from the zctrls, rows, selection) in its Qt UI, and
  controllers attach to that model: the Maschine JAM through DrivenByMoss's surface link, a real
  or emulated Electra through DrivenByMoss's Electra controller; or
- **C. a hybrid**: B for the UI and the model, with the Electra emulator kept headless only as
  the runtime for Electra-native sequencer and modulation presets?

The deciding question: **does the zynthian path need the Electra runtime** (Electra-native Lua
presets: Euclidean, Cartesian, Send LFO, community presets; pipes, Lua formatters), or only the
Electra's **layout and interaction model** (groups, 6×6 pages, rows, the encoder map)?

## 3. The paths compared

| | A: emulator as UI | B: Electra-like UI in zynthian | C: hybrid |
| --- | --- | --- | --- |
| Model | two: zynthian's zctrls and the Electra's presets, kept in sync | one: zynthian's | one for the UI; sources in the emulator |
| Processor pages | generated presets, uploaded, cached; limited by the 16 contexts | views of zctrls, no limit | as B |
| Value sync | SysEx (`14 55`, `14 0E`, `7E 63`), echo handling | none (direct) | none for processors; sources via MIDI lanes |
| JAM | DBM's Electra provider over SysEx (§6b/§6c), or a zynthian provider | DBM surface link with zynthian as the provider | as B |
| Real/emulated Electra | is the UI | a surface, through DBM's Electra controller | a surface (B) and a source runtime |
| Electra-native sources | yes, as pinned presets | no | yes, headless |
| Learn, modulation bindings, snapshots | in zynthian, with sync to the Electra | native in zynthian | native in zynthian; sources' state fetched from the emulator |
| Rendering | the emulator's display (1×, hi-res) | QML at any resolution on zynthian's screen | as B |
| Firmware work | Z1 (DAW mode, groups, cache, contexts by group), Z5 | none | none for the UI; the sources need what exists now |
| Main cost | sync and caching between two models | a QML UI and a provider in zynthian | B plus running and binding the emulator |

## 4. Path B in more detail

### 4.1 The page model in zynthian

A model object in the zynthian-ui fork (Python, shared by the Qt UI and the providers):
- **groups** = chains (id, name, colour, MIDI channel), in zynthian's chain order;
- **slots** of a group = the chain's processors in chain order (MIDI processors, the engine,
  audio effects) plus the mixer strip;
- **pages** of a slot: 6×6 cells built from the processor's controller screens with the rules
  of `tools/lv2/electra_layout.py` (one zynthian screen of 4 = a 2×2 block, three per knob
  row, sections by name prefix);
- **cells**: zctrl, name, colour, type (fader, list with labels, toggle, trigger, envelope),
  value, value text (`zctrl` formatting), enabled;
- **rows** (6, three control sets) and the **selection**;
- change notification: zynthian has no per-value signal (the UIs poll `is_dirty`), so the model
  polls the shown zctrls and emits changes, the way the Qt control screen does (50 ms).

### 4.2 The UI

An "Electra" screen in zynthian's Qt UI (QML): group bar (chains), slot tiles (processors),
the 6×6 grid of the current page with rows, the selected cell large, detail view on long press.
It doubles as a touch UI on zynthian's own screen, independent of any controller.

### 4.3 Controllers attach through DrivenByMoss

- zynthian already has DrivenByMoss drivers (DBM treats zynthian as its DAW). The JAM's direct
  DAW control stays as it is.
- New: zynthian's page model is offered as a **provider of the surface link** (`surface-link.md`
  §2-§5: page, 36 slots, rows, selection, `slot.turn/press/touch`, `row.select`,
  `selected.turn`, capabilities). The JAM's surface mode attaches to it; so can any other DBM
  surface.
- A real or emulated Electra can show the same pages through DBM's Electra controller (its
  existing path: values as CCs, names via `14 07`, texts via `14 0E`, rows/selection via §6b).

Questions for DrivenByMoss:
- How does a zynthian-side provider reach the surface link: in process (the link's registry is
  in the DBM core; zynthian's Python and DBM's native library in one process?), or over a
  transport (OSC/UDP, a socket) between zynthian's Python and DBM?
- Is DBM's existing zynthian-as-DAW driver the natural home for the provider (it already sees
  chains, devices, parameters), or a separate provider fed by zynthian's model object?
- Which side owns acceleration and fine steps (the surface link says the provider)?

Questions for zynthian:
- Where the model object lives (zyngine, beside the chain manager, or a Qt-side model) and how
  it is exposed to DBM.
- The Qt screen's place in the UI (a main-menu entry, a control-screen mode).
- How modulation bindings (§5.3) fit the controller and MIDI-learn code.

## 5. Path C: the hybrid

### 5.1 The emulator as a source runtime

The Electra emulator runs headless on the zynthian device (Qt and ALSA are there), started with
the session, ports connected by autoconnect like hardware. It runs only **Electra-native source
presets** (sequencers, LFOs, envelopes, community presets), each pinned (the per-preset
contexts allow 16 in memory). It is not the UI; its screen is not needed (optionally shown via
the frame socket for editing a source's own pages).

### 5.2 Sources in a chain

- A source is added to a chain from zynthian's Electra-like UI; zynthian tells the emulator to
  load it (a slot, pinned) and sets its output channel to the chain's (`Device:setChannel` over
  SysEx/Lua).
- **Notes** from a sequencer reach the chain's synth through zynthian's router on the chain's
  channel.
- **Value lanes** (an LFO, a sequencer's CC lane, a macro) leave the emulator as 14-bit NRPN on
  addresses zynthian assigns from a range reserved for sources.
- A source's own parameters (rate, depth, pattern) are shown in zynthian's UI as a slot of the
  group, through the emulator's page view and input (`surface-link.md` §6c: `02 52`, `14 53`,
  `14 55`, `7E 63`), or on the emulator's screen.

### 5.3 Learn and modulation in zynthian

- Learn binds a source lane to any zctrl of the chain, from zynthian's UI or a controller.
- Zynthian's learned CCs set values absolutely; modulation needs **modulation bindings**:
  (source address → zctrl, depth, mode `set` | `modulate`, curve), applied as base + depth ×
  source without overwriting the stored base (the Electra's performance macros' `modulate` is
  the model, `docs/pinning-performance-plan.md` P5).
- Stored in the chain state (ZS3/snapshot): bindings, the sources (preset reference, values
  and Lua persisted data fetched from the emulator on save: `02 41`, `02 12`), pinned flag,
  address range. On snapshot load zynthian restarts the sources with their state.

### 5.4 What C keeps from A

The Electra-native sources and their runtime (Lua 5.4 mk2 API, pipes, transport clock,
`midi.at`), the community presets, and the emulator's SysEx extensions (§6b/§6c, `02 41`,
`7E 63`) as the control path for sources.

## 6. What changes in the plan

- **If B or C:** drop Z1 (firmware DAW mode with groups) and Z5 (group-wide macros in the
  firmware); macros over a chain become a zynthian feature. Z2 becomes "zynthian's page model,
  its Qt screen and the surface-link provider". Z3/Z4 (sources, learn, modulation bindings)
  stay, on zynthian's side.
- **The mk2/DAW mode distinction** stays meaningful for a real or emulated Electra as a
  surface: DAW mode = shown by DBM's Electra controller (as today), mk2 mode = standalone.
- **The LV2 converter** (`tools/lv2/`) keeps its layout module as the shared rule set for
  zynthian's page model (B/C) and for static Electra presets (L0).

## 7. Open points for the discussion

1. Electra runtime needed for the zynthian path (C), or not (B)?
2. The transport between zynthian's model and DBM's surface link.
3. Ownership of the 6×6 layout rules: a Python module shared by zynthian and the converter, or
   reimplemented in DBM for its own providers.
4. Modulation bindings: a zynthian core feature (useful beyond the Electra: any MIDI source),
   or limited to the integration.
5. Whether zynthian's Electra-like screen should also run without any controller (a touch UI
   for chains as groups on zynthian's own display).
6. Value-change notification in zynthian: keep polling, or add a per-zctrl signal (useful for
   every provider and driver).
7. For C: how the emulator is started and supervised on the device, and how its sources'
   pages are edited (zynthian's UI via §6c, or the emulator's screen via the frame socket).
