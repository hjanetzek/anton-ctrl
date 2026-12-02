# Plan: an Electra-like UI in zynthian, Electra sources and modulation bindings

Status: plan (2026-12-02); M2 done (§11), M3 built (§12); reviewed by the zynthian-ui widgets session the same day, its changes in §9, which supersedes the sections above where they differ. Decided by the owner (relayed through the zynthian-ui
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
  starts on a new row; a page holds up to 36 controls. (Rules as built: below.)
- `tools/lv2/electra_layout.py` has the row-packing mode next to the 2×2 one (the LV2 converter
  keeps 2×2 by default), so the zynthian copy and its test fixture come from the same rules.

**The row rules as built** (`electra_layout.pack_rows(screens, columns=6, rows=6,
keep_paths=False)` → `[RowPage]`; one implementation, zynthian-ui's `zyngine/electra_layout.py`
is a copy of the file; the same for LV2 ports and zctrls):
1. Controls fill rows of `columns` cells in zynthian's order; a page is `rows` rows (mk2 6 × 6,
   Mini 4 × 2).
2. Sections: consecutive groups sharing a name prefix (" - ", ": ", " | "), else the first word.
   A section starts a new row. One that fits on a page is not split: it starts a new page when
   it doesn't fit in the rows left. One larger than a page starts a new page and fills pages.
3. **Short sections share a row:** a section that is one row of at most half the columns (3 of
   6, 2 of 4) goes on the current row when the rest of that row holds it, whole, after what is
   there; else it starts a new row. Sections stay contiguous and in order. This is for engines
   without zctrl groups (ZynAddSubFX, the mixer strip), whose groups fall back to the screen
   titles, so every small screen was a section and a row of its own. On zynthian-ui's fixture
   screens (6 × 6): the mixer 5 rows → 3 (`gain level balance` / `mute solo pfl ab` / `mono
   phase ms | record | level mode`), ZynAddSubFX 10 rows → 9 (its sections are 4, 3, 10, 4, 3, 4,
   3, 3, 2 controls: a 4 and a 3 never share a row of 6, only `bandwidth | depth` do), FluidSynth
   4 → 3, Helm 31 rows on 7 pages → 29 on 6, padthv1 18 on 4 → 16 on 3, amsynth 10 → 9; Obxd,
   setBfree and Nekobi unchanged.
4. An A/D/S/R or A/D/R screen (`envelope_type`) is **one envelope cell spanning one column per
   stage** (stages in order A, D, S, R; each stage keeps its encoder, the one under its column);
   it starts the next row when the rest of the row is too short, and stays plain controls on a
   row narrower than its stages.
5. `path` controls are left out unless `keep_paths` (zynthian keeps them: a file selector).
6. Labels: one over each run of a group's cells in a row (`label_text`: without the section's
   prefix when the page holds that section alone).
7. Page names: `name_pages()`, the same for both packings: a page of one section its name ("Name
   2" for its second part), several joined by "/" (`page_title`), same names numbered.
8. **Spans** (2026-12-03, for zynthian's Lua widget cells: Electra Custom controls with a paint
   callback). `Control(span=(columns, rows))`, default (1, 1); zynthian derives it from the
   widget's Electra bounds (the mk2's 6 × 6 cells over 1024 × 600, about 170 × 100 px a cell:
   Euclidean's PATTERNS 6 × 4, QUICK MODE and RUN 1 × 1, Cartesian's 16 STEP cells 1 × 1).
   Spans are clamped to the grid (a 6 × 4 on the Mini's 4 × 2 is 4 × 2).
   - One row high, wider than a column: placed like an envelope (rule 4): on the row when the rest
     of it holds it, else at column 0 of the next row. 1 × 1 widgets are ordinary cells and flow.
   - Taller than a row: starts a row at column 0 (`RowCell.rows` = its height) and **takes its rows
     whole**: the rows under its first are `ReservedRow`s (an empty list subclass: iterating it
     gives no cells, so `for cell in row` code needs no change, and a row's index stays its grid
     row; `len(RowPage.rows)` counts them). Nothing joins them or the tall cell's own row: the
     short-section rule (3) counts them full; labels (6) skip them; the section's next control
     starts the row after them. This holds for a narrow tall cell too (a 2 × 2 leaves 4 columns
     of its rows empty): one active row of encoders then always drives one thing (the widget's
     columns, or a row of controls), never a mix that changes as the active row moves, the rule
     stays simple and deterministic, and it is what zynthian's own placement (`place_widgets`)
     did. Real widgets taller than a row are full width anyway (PATTERNS).
   - Page breaks never fall inside a tall cell's rows: a section that holds one and fits on a
     page is not split (rule 2, the reserved rows count), and in a section larger than a page a
     tall cell that doesn't fit the rest of the page starts the next one (its height is at most
     the grid's, so it fits there).
   - Output: `RowCell.rows`; `row_page()` gives `Cell.vspan = rows - 1` (`Cell.rows` = vspan + 1,
     as for the 2 × 2 envelopes); `layout_json()` carries it as each cell's `"rows"`.
   - The 2 × 2 blocks (`pages_of`'s default, the LV2 converter's) ignore spans: a block is a
     zynthian screen of up to 4 one-cell controls, and the converter's Controls have none. The
     project builder draws a spanned control in its top-left cell (no widget tiles: zynthian draws
     widgets itself).

`pages_of(screens, packing, columns, rows)` and `layout_json()` give both packings as `Page`s of
`Cell`s (what the project builder and the fixtures use). Fixtures: `tests/fixtures/layout-rows/`
(made-up controls, both packings) and `tests/fixtures/layout-zynthian/` (`screens.json`:
zynthian-ui's fixture input, ZynAddSubFX, FluidSynth, setBfree, mixer, Helm, Obxd, amsynth, Nekobi,
padthv1; `widgets.json`: made-up screens with spanned widget controls, Euclidean-like and
Cartesian-like; rows on 6 × 6 and 4 × 2 in `expected-rows.json`); `tests/lv2_test.py
--update-layout-fixture` writes the expected files.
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

## 12. M3 status: the emulator's interface as built (2026-12-02)

Branch `m3` (firmware `electra-host-m3`). The reference is README.md "Running as a zynthian
engine"; this is the summary for the engine's author.

**Starting an instance** (one per source processor):

```sh
electra --instance DIR --midi jack --client-name JACKNAME [--port N] \
        [--load PRESET [--slot N]] [--pin SLOT]
```

- `--instance DIR`: card `DIR/card`, EEPROM `DIR/card.eeprom`, headless, a free control port
  (`--port 0`) unless `--port N`; nothing written outside DIR. Several instances never share
  anything.
- `--midi jack --client-name JACKNAME`: a JACK client of exactly that name (a name in use:
  exit 1). Ports in registration order: `midi_out` (what the presets send on Port 1; the
  first output), `Port 1 in` (the first input), then `Port 1 out`, `Port 2 in/out`,
  `CTRL in/out`, `MIDI 1 in/out`, `MIDI 2 in/out`. Autoconnect's `get_ports(jackname)[0]`
  therefore picks `midi_out` and `Port 1 in`; a MIDI Tool processor's output reaches the next
  processor with no special case. `--jack-out din1|merge|…` changes what `midi_out` carries.
  Note: `get_ports` takes a regular expression, so `electra_1` also matches `electra_10`'s
  ports: give jacknames that are not prefixes of each other (or anchor them).
- `--client-name` names the ALSA client too (`--midi alsa`, the default).

**Ready:** one line on stdout, `ready port=PORT midi=jack transport=jack pid=PID
client=JACKNAME`, when the presets loaded at the start have run `onReady`. Read it with
Popen/pexpect; the port is the control port (UDP, 127.0.0.1).

**Transport** (`--transport jack`, the default with `--midi jack`): JACK transport (zynseq,
the timebase master) becomes the clock the presets follow, as MIDI arriving on MIDI IO port 1
(`--clock-port`): Start (rolling from frame 0 or a bar's first beat) or Song Position +
Continue (elsewhere), 24 ppq clock phase-locked to the BBT position at its tempo, Stop. A jump
while rolling: Stop, Song Position, Continue. `transport.getTempo()` and the internal clocks
follow `beats_per_minute`; `getBpm()` answers it exactly. MIDI clock arriving on any input is
dropped. Euclidean's defaults are the **internal** clock and output on MIDI IO 1 (correction
from M4: not an external clock); Cartesian (ALL port 1) and Send LFO (follows any) follow the
JACK transport without configuration. The `09 0A [page]` page index is **0-based**. Measured with pipewire-jack: beats within
1 ms of the grid, latency two JACK periods.

**Lanes:** `lanes list` → `lane BANK SLOT NAME sent N min X max Y range 0..1|-1..1|raw|unknown`
per pipe (the range is what has been seen: pipes declare none; values are the raw floats the
script sends; Send LFO's is -1..1 by its convention, so `bipolar=True`); `lanes subscribe
[HOST:]PORT [RATE]` → datagrams `lane BANK SLOT NAME VALUE` (latest sample per pipe, at most
RATE/s, default 200, only when a new one came); `lanes unsubscribe`. Send LFO: `lane 1 1
output VALUE` at 50/s, -1..1.

**State:** `state get FILE` → `ok FILE BYTES` (JSON `{"format": "electra-state", "version":
1, "foreground", "presets": [{slot, name, foreground, pinned, suspended, epr, lua, data,
performance, values}]}`; inline `state get` only while it fits a datagram, which a preset with
a script does not); `state set FILE` (or `state set {JSON}`) → `ok state restored foreground
N pinned M` once the presets are up again. For `get_extended_config`/`set_extended_config`:
write to a file in the instance directory, store the JSON. Values come back before the script
runs and again after its `onReady` (Euclidean resets its values in `onReady`); Lua data
(`persist`/`persistJson`, `ctrlv2/pNNN.json`) before it. Not in the state: the Electra's own
snapshots.

**Tests:** `tests/engine_test.py` (instances, ready, lanes with the fixture and Send LFO,
state round trips with the fixture, a pinned preset, Send LFO and Euclidean: same values, same
data, same screen and LFO), `tests/jack_test.py` (ports, name, MIDI in, transport, tempo;
skipped without a JACK server).

**Layout rules:** `tools/lv2/electra_layout.py` `pack_rows(screens, columns, rows)`,
`pages_of(screens, packing="blocks"|"rows")` and `layout_json(...)` (§10 "The row rules as
built"); `lv2_to_electra.py --packing rows`; fixtures `tests/fixtures/layout-rows/` and
`tests/fixtures/layout-zynthian/` (`tests/lv2_test.py --update-layout-fixture` writes them
again).

## 13. M1, M4 and M5 status (zynthian-ui, reported 2026-12-02)

All on the user's zynthian-ui fork, not pushed; the combined branch `electra-ui` = M2 + M4 + M1
+ M5, its full suite green in the Qt VM.
- **M1** (`electra-layout`, `2e63b495e`): the "electra" layout of chain control, `ElectraModel`
  (`zyngui/zynthian_electra_model.py`), grid size a parameter (6×6, `electra4x2` experimental),
  this repository's `electra_layout.py` copied whole (`ac9d993`, hash `2d7a91df…`).
- **M4** (`electra-engine`; `docs/electra-engine.md`): engine `EL`, one emulator per processor
  (jackname `electra-NN`, `--midi jack --port 0 --jack-out din1`), controllers from `02 52`
  (pages via `09 0A`, 0-based), set via `14 55`, `7E 63` back; SysEx through a small JACK bridge
  on the CTRL ports (the control port's `vmidi` cuts at 21000 bytes); state as the processor's
  plugin state. Checked: Euclidean plays Nekobi in zynseq's tempo (100 BPM: 0.6001 s, sd 0.6 ms),
  Send LFO's lane modulates Nekobi's cutoff around its base, a snapshot restores values, lane and
  binding, also while rolling. zynseq's JACK position (BBT) fixed on their side.
- **M5** (`docs/qt-electra-layout.md` "Modulation", `docs/modulation.md` "UX"): bind a lane in
  three touches (long press a cell → pick a source → close; depth +0.50, modulate), modulation
  markers on cells, a learn-modulation mode (auto-picks the single moving lane), a "Lanes" page
  in an Electra source's slot with "bind to…".

**Open requests to this repository (from M4):**
1. Song Position + Continue to a preset whose `onReady` runs while the transport rolls (instead
   of zynseq repositioning).
2. Keep the clock running when the master's tick doesn't advance within a beat (interpolate
   from frames).
3. `vmidi log` without the 21000-byte cut, or a control-port SysEx command, to drop the bridge.
4. Bundled presets we may ship and an install target (binary plus `tools/`).
Not ours: Euclidean's `getValue("port")` on a single-value control returns its first value, as
the mk2 documents for an unknown value id (a bug in the third-party preset).
