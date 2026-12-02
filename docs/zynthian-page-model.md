# Plan: an Electra-like UI in zynthian, Electra sources and modulation bindings

Status: plan (2026-12-02), nothing built; reviewed by the zynthian-ui widgets session the same day, its changes in §9, which supersedes the sections above where they differ. Decided by the owner (relayed through the zynthian-ui
widgets session "plugin-widgets", 2026-12-02, and confirmed in this session):
- **Path C of `docs/zynthian-electra-ui-brainstorm.md`:** the Electra-like UI is native in
  zynthian's Qt UI (Tk is not needed); the Electra emulator runs headless only as the runtime of
  Electra-native sequencer and modulation sources.
- **Not limited to LV2:** everything is built on zynthian's controllers (zctrls), which every
  engine has (jalv, OSC, MIDI CC engines: ZynAddSubFX, FluidSynth, sfizz, setBfree, Pianoteq,
  Aeolus, LinuxSampler, …). The Electra runtime is a **native zynthian engine**, not an LV2
  plugin.
- The owner's earlier decisions stand (`docs/zynthian-integration.md` §2.4): a group is a whole
  chain plus its Electra sources; sources are pinned (keep running); the chain model lives in
  zynthian.
- DrivenByMoss (the JAM through the surface link) is left out for now; the input API below is
  shaped so a surface-link provider can wrap it later (step M6).

Who does what: the zynthian-ui side (M1, M2, M4, M5) by the "plugin-widgets" session in the
user's zynthian-ui fork; the emulator side (M3) and the shared layout rules in this repository.

## 1. Overview

```
 zynthian UI process (Python + Qt)
 ├─ chain manager, processors, zctrls (every engine)
 ├─ ElectraModel (new)          groups = chains, slots = processors, 6×6 pages, cells, rows
 │    ▲ polls dirty zctrls        ▼ input: turn / press / touch / select / row / page
 ├─ Qt "Electra" screen (QML, zynwidgets cells)
 ├─ ModulationManager (new)     bindings: source lane → zctrl, base + depth × source
 └─ zynthian_engine_electra (new, one processor per source)
        │ UDP control port, lanes over UDP          │ MIDI (notes, clock) via JACK/ALSA
        ▼                                            ▼
   electra emulator, headless (one process per source processor; Electra-native presets pinned)
```

## 2. The page model (`ElectraModel`, zynthian-ui)

A Python object in zyngine (e.g. `zyngine/zynthian_electra_model.py`), UI-independent, shared by
the Qt screen and later providers.

**Groups.** One per chain, in zynthian's chain order: chain id, name, colour (from the chain or a
palette), MIDI channel. Rebuilt on `S_CHAIN_MAN` signals (chain added, removed, renamed, moved,
processor added or removed).

**Slots of a group.** The chain's processors in chain order: MIDI processors, the engine, audio
effects; then the mixer strip (the chain's mixer controllers); then the chain's Electra sources
(processors of `zynthian_engine_electra`, §4).

**Pages of a slot.** Built from the processor's controller screens
(`processor.get_ctrl_screens()`, `zyngine/zynthian_processor.py:640`; screens of up to 4 zctrls)
with the layout rules already implemented in this repository for LV2 presets
(`tools/lv2/electra_layout.py`, `docs/lv2-to-electra.md` §4):
- one zynthian screen = a 2×2 block of the 6×6 grid, in zynthian's knob order;
- three blocks per knob row (one control set = two rows = 12 knobs), nine blocks per page;
- consecutive screens sharing a name prefix (" - ", ": ", " | " or the first word) form a
  section, packed in order, not split if they fit on a page; page names from the sections;
- an A/D/S/R (or A/D/R) screen becomes one envelope cell spanning its block.

The rules take a neutral list of controls, so they work from zctrls as from LV2 ports. To share
them: copy the module into zynthian-ui (`zyngine/electra_layout.py`, with an origin note) or
make it a tiny package both import; decide in M1.

**Cells.** Per cell: the zctrl (processor id, symbol), name (shortened), colour (section
colour), kind (fader, bipolar fader, list with `labels`, toggle, trigger, envelope part),
value (normalised and the zctrl's own), value text (the zctrl's own formatting), enabled.
From the zctrl's `value_min/max`, `labels`/`ticks`, `is_toggle`, `is_integer`,
`is_logarithmic` (`zyngine/zynthian_controller.py:80-171`).

**State.** Current group (follows zynthian's active chain), current slot (follows the selected
processor), current page (follows the controller screen shown), rows 1-6 (three control sets
of two rows), the selected cell.

**Change notification.** zynthian has no per-value signal; the model polls `is_dirty` of the
zctrls on the current page (and the selected one) every 50 ms, as the Qt control screen does,
and emits `cellChanged(group, slot, page, cell)`; structural changes emit `modelChanged`.

**Input API** (what the screen calls, and a later surface-link provider wraps; the names follow
`docs/surface-link.md` §3):
- `turn(cell, delta, fine)` → `zctrl.nudge(delta)` (zynthian's own steps: log, enum, integer);
- `set(cell, value)` (absolute, for touch faders), `press(cell)`, `release(cell)`,
  `touch(cell, on)`;
- `select(cell)`, `row_select(r)`, `page_select(n)`, `slot_select(i)`, `group_select(i)` (→
  `chain_manager.set_active_chain`, processor selection, controller screen);
- `selected_turn(delta, fine)`, `selected_reset()` (the zctrl's default).

## 3. The Qt screen (zynthian-ui)

A screen of its own in the Qt UI (`zynqt/`), not a per-plugin widget:
- a group bar (chains, scrollable), slot tiles (processors, mixer, sources) for the current
  group, the 6×6 grid of the current page, a row indicator, the selected cell large;
- cells drawn with zynwidgets components (faders, knobs, steppers, toggles, envelope),
  themed, multitouch;
- long press: a detail view (bigger control, the zctrl's MIDI learn and modulation bindings,
  §5);
- **encoders:** zynthian's 4 V5 encoders drive the selected 2×2 block, which is one zynthian
  controller screen, so the hardware and the grid line up; touching a block selects it;
  encoder pushes as zynthian's own (the control screen's conventions);
- entry: a main-menu item and/or a mode of the control screen (zynthian-ui decides).

## 4. The Electra source engine (`zynthian_engine_electra`, zynthian-ui)

A native engine like the setBfree or Aeolus wrappers (`zyngine/zynthian_engine_*.py`).

- **Process:** one emulator per source processor (simple, isolated; a shared process with
  several pinned presets is a later optimisation): `electra --headless --port N --card DIR
  --load PRESET` with the instance's own card directory under zynthian's data dir and its own
  control port; started and stopped by the engine (`end_process` semantics).
- **Presets:** Electra-native presets (Euclidean, Cartesian, Send LFO, community presets) as
  the engine's "presets"; the bank list from a directory of `.eproj`/`.epr` files; loading
  uses the control port's `load FILE SLOT` (`README.md` "Loading presets").
- **MIDI:** the emulator's notes and clock go down the chain like any MIDI-producing engine's:
  its port connected by autoconnect to the next processor (needs a JACK MIDI port named
  after the processor, M3). zynseq's clock comes in on the same path; the source's transport
  follows it (the mk2 shims' `transport.onClock`).
- **Controllers:** the source preset's own parameters as zctrls of the processor, generated
  from the emulator's page view (`02 52`, `docs/surface-link.md` §6c): one zctrl per control
  value; `set_value` → `14 55` (or `14 53` for relative), feedback from the value events
  (`7E 63`). So a source's parameters show on zynthian's screens and in the Electra screen
  like any processor's, can be learned and automated by zynseq, and are saved in ZS3s as
  values.
- **Lanes (outputs):** a source's modulation outputs. The emulator already has data pipes
  (`pipe.send` in Lua; Send LFO publishes its LFO on a pipe; the control port has `pipe list`,
  `pipe send`, `host/linux/control.cpp:49-53`). M3 adds a **lane tap**: the engine subscribes
  to named pipes and receives each sample over UDP (`lane <name> <value>`, latest value,
  coalesced at a set rate, e.g. 200 Hz). Each lane becomes a modulation source of the engine
  (§5). A source preset can also put out lanes as MIDI CC/NRPN; the engine may accept those too.
- **State:** the engine's own state hooks (processor `get_state`/`set_state`, the engine's
  extra state, saved in snapshots and ZS3s): the loaded preset (by reference or embedded),
  its Lua persisted data and values (fetched over the control port at save time: M3's `state
  get`/`state set`), the lanes offered. On load, the engine starts the emulator and restores.
- **Pinned:** each source runs while its processor exists, whichever group is shown (the
  owner's decision 3).

## 5. Modulation bindings (`ModulationManager`, zynthian-ui)

Learned MIDI CCs set a zctrl absolutely; a modulation source should move it around its base.

- **Binding:** source (engine lane id, or a MIDI address on a device), target zctrl
  (processor id, symbol), depth (−1…1 of the zctrl's range), mode `modulate` (default) or
  `set`, optional curve and range limits.
- **Applying:** effective value = clamp(base + depth × source × range); `base` is the zctrl's
  stored value (what the user sets, what ZS3s save); the effective value is sent to the engine
  without overwriting `base` (a new zctrl path: e.g. `send_value(effective)` while `value`
  stays the base; the UI shows the base with a modulation indicator). `set` mode writes the
  source value as the value (like a learned CC).
- **Rate:** on each lane sample (UDP from the source engine), coalesced per target to a
  maximum rate (e.g. 100 Hz) to protect slow control channels (jalv stdin, OSC); MIDI-CC
  engines get CCs at most at that rate.
- **Storage:** in the chain state (ZS3/snapshot), next to the chain's MIDI learn.
- **Learn UX:** from the Electra screen's detail view (pick a lane from a list of the chain's
  sources, set depth) and from zynthian's own MIDI-learn flow (a "learn modulation" mode:
  touch the target, then move or select the source).
- Works for every engine's zctrls, also beyond the Electra (any MIDI source could be a lane:
  a useful zynthian core feature).

## 6. What the emulator needs (M3, this repository)

| Item | Why |
| --- | --- |
| A JACK MIDI backend option (or ALSA client and port names set from the command line, e.g. `--client-name`) | autoconnect connects the source like any engine; one client per processor |
| Headless instances with an instance directory (card, EEPROM, no user slots touched) and no window | one emulator per source processor |
| The lane tap: subscribe to pipes over the control port, samples pushed over UDP (rate-limited, latest value) | modulation sources without MIDI |
| `state get` / `state set` over the control port: the loaded preset, its Lua persisted data, its values (`02 41` content), as one JSON | the engine's snapshot state |
| A "ready" handshake (the control port's `ping` after boot is enough, document it) | the engine waits for the emulator |
| The control port's 64 KB datagram limit checked against `state get` sizes; a file path variant if needed | large presets |

## 7. Steps

| Step | What | Where | Done when |
| --- | --- | --- | --- |
| M1 | `ElectraModel` + the Qt screen, processors and mixer only; shared layout rules | zynthian-ui (+ the rules from this repo) | every chain shows as a group, every processor's controllers on 6×6 pages, encoders and touch drive them, active chain/processor/screen in sync |
| M2 | `ModulationManager` with bindings on zctrls, tested with a simple built-in source (an LFO inside zynthian, or a MIDI CC as source) | zynthian-ui | a binding modulates a parameter of an LV2 and of a non-LV2 engine around its base; ZS3 save/load keeps bindings and bases |
| M3 | The emulator items of §6 | electra-one | an engine-like client can start an instance, load a source, read lanes over UDP, save and restore its state |
| M4 | `zynthian_engine_electra`: process, presets, MIDI to the chain, zctrls from `02 52`, lanes as modulation sources, state in snapshots | zynthian-ui | Euclidean plays the chain's synth in zynseq's tempo; Send LFO's lane modulates a synth parameter; a snapshot restores both |
| M5 | Learn UX in the Electra screen (detail view, lane picker, depth) and in zynthian's learn flow; sources as slots of their group | zynthian-ui | a user binds a lane to any chain parameter from the Electra screen in three touches |
| M6 (later) | A surface-link provider over `ElectraModel` for DrivenByMoss (the JAM), the chain's group-wide macros page, the real/emulated Electra as a surface | zynthian-ui, DBM | with DrivenByMoss |

## 8. Open points

1. The layout rules: copied into zynthian-ui, or a shared package?
2. One emulator process per source (planned) or one shared process with several pinned presets
   (the per-preset contexts allow 16): memory on a Pi vs isolation.
3. The zctrl change for modulation (effective value sent, base kept): where in
   `zynthian_controller` and how each engine type sends it (jalv `set`, OSC, MIDI CC).
4. Lane rate vs control-channel cost (jalv stdin, OSC, MIDI CC), per engine type.
5. Where the Electra screen sits in zynthian's Qt navigation.
6. A source preset's own pages: shown from `02 52` in zynthian's screen (planned), or also the
   emulator's own screen for editing (the frame socket, `docs/qt-frontend-plan.md` Q6).

## 9. Review changes (plugin-widgets, 2026-12-02)

These supersede the sections above where they differ.

**§2 ElectraModel**
- **No `is_dirty`:** it's a single-consumer flag the existing screens clear
  (`zynqt/screens/control.py:133,264,274,282`, and Tk). The model keeps a value snapshot per
  shown cell and compares every 50 ms (cheap at 36 cells).
- **The chain/mixer slot** uses the fork's existing "Chain Controllers" (positions and named
  pages; `docs/upstream-candidates.md` "Features: Chain Controllers …" in zynthian-ui) instead
  of a new list.
- `turn` → `zctrl.nudge(val, send, fine)` (`zyngine/zynthian_controller.py:403`).

**§3 the screen: a layout of the existing chain control screen, not a new screen**
- The Qt UI has `ZYNTHIAN_QT_CONTROL_LAYOUT` = list / grid4x6 / grid8x6 (`zynqt/qml/ControlGrid.qml`:
  grid model, page groups, encoder cursor, learn/options overlays, plugin widgets over it). An
  **"electra" 6×6 layout** reuses navigation, encoder pushes, MIDI learn, the side chain and the
  widget overlay; encoders → the selected 2×2 block works as grid8x6 already drives a block.
- The group bar and slot tiles are that layout's header. Entry: the usual chain control path
  (plus a main-menu shortcut if wanted). Answers open point 5; M1 shrinks.

**§4 the source engine**
- **A MIDI processor ("MIDI Tool" type) placed before the synth:** the chain routing feeds its
  MIDI out to the synth (`zyngine/zynthian_chain.py` `_rebuild_midi_routes`), and since
  zynthian-ui `0efc35162` also to audio effects with MIDI inputs. No autoconnect special case.
- **Clock via JACK transport, not MIDI clock:** the chain MIDI path passes notes and pedal CCs,
  not clock (unverified for MIDI-tool slots); zynseq is the JACK timebase master, so the
  emulator as a JACK client follows transport, tempo and bar position directly.
- **Controllers per preset:** copy `zyngine/zynthian_engine_sfizz.py`'s pattern (regenerate the
  processor's zctrls and screens on preset load).
- **State:** `get_extended_config` / `set_extended_config` (base in `zyngine/zynthian_engine.py`,
  used by setBfree and Aeolus) carry the emulator's `state get` JSON.
- **A JACK MIDI client named after the processor's jackname** (M3), so autoconnect and the
  chain routing treat it like any engine.

**§5 modulation**
- Engines read `zctrl.value` in `send_controller_value` (`zyngine/zynthian_engine.py:876`,
  jalv `zynthian_engine_jalv.py:718`). So:
  - `zctrl.get_send_value()`: default `self.value`; modulated: clamp(base + depth × src × range);
  - `zctrl.send_effective()`: calls the engine without touching `value`;
  - engines migrate to `get_send_value()` one by one (jalv, the MIDI-CC engines via
    `get_ctrl_midi_val`, OSC/ZynAddSubFX); others report `supports_modulation = False` and the
    UI doesn't offer modulation for them.
- **Echo trap:** jalv parses `#CTR>` lines into the zctrl (`zynthian_engine_jalv.py:386`
  `zctrl.set_value(val, False)`); a modulated send echoed back would overwrite the base. Ignore
  `#CTR` for modulated zctrls, or values equal to the last effective value sent.
- **Rate:** 100 Hz per target, plus a cap per jalv process (one stdin, one parser): coalesce
  per engine per tick. 100-200 Hz in from lanes, at most 100 Hz out.
- **Order of sources:** the user, MIDI learn, zynseq automation and ZS3 loads move the **base**;
  modulation sits on top.

**§8 answers**
1. Layout rules: copied into zynthian-ui as `zyngine/electra_layout.py` with an origin note,
   plus a test fixture whose expected pages come from this repository's tool, so the copies
   can't drift silently.
2. One process per source to start; measure RSS on a Duet/Pi 4 with 4 sources before
   optimising.
3. As in §5 above.
4. As in §5 above.
5. A layout of the chain control screen (§3 above).
6. A source preset's pages from `02 52` in zynthian's screen; the emulator's own screen for
   desktop editing.

**Order:** M1 and M2 don't need M3 and can start at once (the zynthian-ui side confirms with the
owner first). M4 needs M3. **M3, revised:**
- a JACK MIDI client named after the processor's jackname (with JACK transport for tempo,
  bar position and start/stop, feeding the transport shims);
- headless instances with their own directory;
- the ready handshake (documented `ping`);
- `state get`/`state set`, with a file-path variant for large states;
- the lane tap (pipe samples pushed over UDP, rate-limited, latest value).

## 10. Owner's change: one encoder row, no 2×2 mapping (2026-12-02)

Supersedes the 2×2 block rule (§2 "Pages of a slot", §3 "encoders", §9 §3):
- **Assume an 8×1 encoder row; use 6 of them for now.** The 6 encoders drive the **active row**
  of the 6×6 grid (row selection as in the emulator's compact panel and `surface-link.md` §6b:
  six rows, three control sets of two rows).
- **Packing is row-wise:** a page is 6 rows of 6 cells; controls fill rows in zynthian's order
  (its controller screens of 4 are no longer blocks). A section (screens sharing a name prefix)
  starts on a new row; a page holds up to 36 controls; envelope cells take consecutive cells of
  a row (one per stage) or one cell, to be decided in M1.
- `tools/lv2/electra_layout.py` gets a row-packing mode next to the 2×2 one (the LV2 converter
  keeps 2×2 by default), so the zynthian copy and its test fixture come from the same rules.
- The V5's 4 encoders, later: **emulate the Electra Mini's layout** (its `mini-4x2` grid:
  4 columns × 2 rows per page, 800×480; `.eproj` projects already carry a Mini layout and
  `tools/lv2/eproj_convert.py --layout mini` reads it), so the 4 encoders drive one row of 4,
  as the 6 encoders drive a row of 6 on the mk2 grid. The page model then has two grids
  (mk2 6×6, Mini 4×2) chosen by the hardware.

## 11. M2 status (zynthian-ui, reported 2026-12-02)

Done on branch `modulation` in `~/bastel/github/zynthian-ui-modulation` (design in its
`docs/modulation.md`): an LFO modulates an LV2 (jalv) and a non-LV2 engine (ZynAddSubFX over OSC)
around the base; ZS3s and snapshots keep bindings and bases.

**For M4, per lane:**
```python
src = ModulationSource(f"proc:{processor.id}:{lane}", name=lane, bipolar=False, owner=processor)
state_manager.modulation.register_source(src)
src.push(value)   # any thread, any rate; 0..1 (bipolar=True: -1..1)
```
- The `proc:<id>:<lane>` id form is remapped by snapshot merges.
- The engine saves its lane list in its extended config; the manager saves the bindings.
- Sources go with their processor; `remove_bindings(source_id=…)` when a lane is gone for good.
- Push at the lane tap's rate (up to ~200 Hz); the manager ticks at 100 Hz, sends only on
  change, caps per target and per engine (jalv 16, others 8 per tick).
- The M4 engine maps a pipe's raw values to 0..1 or -1..1 (`bipolar`), from the range the lane
  tap reports or the preset's convention (Send LFO: -1..1).

**Change from §5:** bindings are stored **per ZS3** (next to MIDI learn's `midi_capture`), not in
the chain state, so they can target processors without a chain; recalling a ZS3 replaces the
bindings of its restored processors.

**Engines that modulate:** jalv, generic OSC/MIDI CC, ZynAddSubFX, FluidSynth, setBfree, sfizz.
Aeolus, the mixers and a few others don't, and aren't offered.
