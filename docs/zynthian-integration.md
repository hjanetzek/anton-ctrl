# Deep integration of the Electra One and Anton into zynthian

Status: design (2026-11-22), nothing built. Sources: the user's zynthian-ui fork
(~/bastel/github/zynthian-ui, `main`, about 400 commits on top of upstream's tomita), its
`docs/architecture.md`, `zyngine/ctrldev/`, `zyngine/zynthian_chain_manager.py`. Zynthian may be
extended as needed. Companion: `docs/lv2-to-anton.md` (static presets from LV2 metadata, being
written) and `docs/surface-link.md` (the SysEx extensions this builds on: §6b rows/selection,
§6c page view and input, `02 41`, `7E 63`).

## 1. Levels

| Level | What | Zynthian side | Electra One / Anton side |
| --- | --- | --- | --- |
| **L0: static presets** | one Electra One preset per plugin, from its LV2 metadata (`tools/lv2/lv2_to_anton.py`) | MIDI-learn bindings, or a deterministic addressing scheme zynthian follows | a normal preset, works on a real Electra One too |
| **L1: a zynthian ctrldev driver** | the Electra One as zynthian's own control surface: it shows the active chain's controllers, pages follow zynthian's controller screens, no DAW | `zyngine/ctrldev/zynthian_ctrldev_electra_one.py` | Anton (mk2 build, with the extensions), a real mk2 partly |
| **L2: the sequencer loop** | the Electra One's moves recorded and played back by zynseq; the Electra One's own sequencer presets clocked by zynseq and playing zynthian's chains | zynseq clock and automation | the mk2 transport shims, `midi.at` |
| **L3: Anton on the zynthian** | Anton running on the device (Qt is available on the targets), optionally shown inside zynthian's Qt UI | autoconnect, a QML view | the frame/event socket (`TODO.md`, Later) |

L1 is the core; L2 and L3 build on it. L0 stays useful on its own (offline presets, a real Electra One
without the driver).

## 2. L1: the ctrldev driver

### 2.1 Why a ctrldev driver

Zynthian's ctrldev framework (`docs/architecture.md` §2.2 "ctrldev drivers") does exactly what's
needed:
- a driver is loaded per device (`dev_ids`, autoload) and gets every MIDI event of its device
  **first** (`midi_event`), SysEx included (reassembled by `zynmidi_read`);
- it can take the device away from the chains (`zmip_set_ui_midi_chans`), so the Electra One's
  messages don't also hit a synth;
- it sends to the device with `dev_send_*` (SysEx too);
- it has the whole zyngine API: `chain_manager` (active chain, processors, `controllers_dict`,
  `get_ctrl_screen`), `zctrl.set_value`/`nudge`, `send_cuia`, and zynsigman signals
  (`on_active_chain`, `S_PROCESSOR` ctrl screens, `S_STEPSEQ`);
- its state is saved in the ZS3's MIDI capture state.

### 2.2 One source of truth: zynthian's controller model

The Electra One becomes a display plus encoders for **zynthian's** model, like zynthian's own V5
encoders, rather than holding its own copy of the values:

- **Layout.** For the active chain's selected processor, the driver builds an Electra One preset from
  `processor.ctrl_screens` (zynthian's pages of 4) and the zctrls (name, range, `labels`/`ticks`
  for enums, toggle, integer, logarithmic, the envelope/filter designations). The grouping and
  mapping rules are shared with the LV2 converter (one Python module used by both), so they work
  for **every engine**, not only LV2: ZynAddSubFX, setBfree, FluidSynth, Pianoteq, Pd …
  - Electra One page = a run of zynthian screens grouped by name prefix (the converter's rule), up to
    36 controls; each zynthian screen of 4 = 4 adjacent cells, two screens per Electra One knob row
    of 12 (one control set = 3 screens … to be fitted).
  - Upload: the staged upload (`01 2D … 04 2D`) into a reserved slot, cached by engine/plugin URI
    and version, so switching between chains of known types is a slot switch (`09 08`), not an
    upload.
- **Turns, Electra One → zynthian.** Controls in the generated preset are `relative` controls
  (relative CC, two's complement) addressed by knob position, sent on the Electra One's CTRL/Port 1
  to the driver. The driver maps (page, control set, knob) → zctrl and calls `zctrl.nudge(delta)`.
  So zynthian's own stepping applies (log curves, enum steps, integer ranges), and two value
  models never fight. Touch: knob-touch events (`7E 0A`) → the driver can show the touched
  controller big on zynthian's screen.
- **Values, zynthian → Electra One.** The driver polls the shown zctrls' `is_dirty` (zynthian has no
  per-value signal; the Tk and Qt UIs poll too, every 32/50 ms), or registers with the CC feedback
  broker, and updates the Electra One:
  - the position via `14 55 {"controlId":…,"value":…}` (§6c) on a virtual parameter, so the
    Electra One sends nothing out;
  - the text via `14 0E` with zynthian's own formatting (`zctrl.get_value2label()`/value string),
    so the Electra One shows exactly what zynthian shows, without Lua formatters.
- **Navigation.**
  - Electra One page switch (`7E 06`) ↔ zynthian's current controller screen (both UIs in sync).
  - Active chain changed in zynthian (`on_active_chain`) → the driver switches the Electra One to that
    processor's preset.
  - The Electra One's right buttons / a dedicated page → CUIAs: chain select, preset/bank, snapshot,
    ZS3, transport (`send_cuia`).
  - The bottom bar (`14 77`) shows the chain and processor name.
- **Mixer and launcher pages** (later): the base classes `_zynmixer` (strips: volume, pan, mute,
  solo) and `_zynpad` (launcher pads with colours from the sequencer state) already exist for
  APC-style drivers; the driver can offer an Electra One mixer page and a launcher page built the same
  way.

### 2.3 Anton as the device

- Autoconnect gives hardware ports stable slots and loads drivers by device id. Anton's
  ALSA client ("Electra One Controller", ports Port 1/Port 2/CTRL) must be recognised: either the
  driver's `dev_ids` match it, or Anton is given an id like the USB device's
  (`--client-name`, see `docs/electraone-cli.md`).
- On the same machine Anton appears as an ALSA (or PipeWire bridge) client; autoconnect
  counts network MIDI, TouchOSC and similar as hardware (`zynthian_autoconnect.py:717-729`), so it
  needs to be added there.
- A real mk2 lacks Anton's extensions (`14 55` values, `7E 63`, §6b/§6c): the driver can
  fall back to `14 07`/`14 0E` and value CCs, with less fidelity.

### 2.4 Chains as groups (the target, 2026-11-24)

The owner's direction: **each zynthian chain is a group on the Electra One**, the thing the
firmware calls a preset bank today. It builds on the per-preset contexts
(`docs/per-preset-contexts.md`, S0-S2 done) and on pinning, suspension and the performance page
(`docs/pinning-performance-plan.md`, P1-P5 done).

**Today [V].** Banks are fixed: 6 banks × 12 slots (`CommandManager.cpp:37-38`,
`Presets.cpp:210`), each slot a file `ctrlv2/pNNN.epr` (+ `.lua`, `.prf`, `.json`). Several
presets can be in memory: the foreground, up to 4 suspended (resumed with `onEnter` only, their
Lua globals and values intact; `--max-suspended`) and pinned ones (running in the background),
at most 16 contexts. Switching events: `7E 02` preset switched, `7E 08` preset bank switched.

**The mapping.**

| zynthian | Electra One |
| --- | --- |
| a chain (id, name, MIDI channel) | a **group**: name, colour |
| the chain's processors, in chain order (MIDI effects, the synth, audio effects) | the group's **slots**, one preset per processor, generated from its zctrls (`tools/lv2/anton_layout.py`, any engine) |
| the chain's mixer strip (level, pan, mute, solo, sends) | slot 1 of the group: a "Chain" preset, plus the group's **performance page** with macros over the processors' main controls (proposal) |
| the active chain | the current group |
| the selected processor | the foreground preset |
| a controller screen | an Electra One page (or a 2×2 block of one, §2.2) |
| chain added, removed, renamed, moved (`S_CHAIN_MAN`) | the group list updated |

**Contexts.** Entering a group loads its processors' presets as contexts: the selected one in
the foreground, the others suspended, so switching processors within the chain is a resume
(instant, page and values kept). Leaving a group suspends them; the suspension cap evicts the
oldest. A chain the user wants live while another is on screen (an Electra One sequencer, an LFO
feeding pipes) is pinned. Values for a suspended preset are pushed by the driver when it comes
forward (`7E 02`), so only the foreground needs live `14 55`/`14 0E` updates.

**Sync both ways.**
- zynthian → Electra One: active chain → switch group; processor selected → switch slot;
  controller screen → page (`09 0A`); chain list changes → group list.
- Electra One → zynthian: group switched (event) → `chain_manager.set_active_chain`; preset
  switched (`7E 02`) → select the processor; page switched (`7E 06`) → the controller screen.
- The origin byte (as in §6b of `surface-link.md`) avoids echo loops.

**What the firmware needs (an Anton extension, codes to be allocated as in
`surface-link.md`).**
1. **Groups as a second preset source, beside the card's banks.** A host defines them; the
   user's own 6×12 card slots stay as they are. Proposed: a group table set by SysEx
   (`{groups:[{id, name, color, slots:[{name, presetRef}]}]}`), a "switch group" message and a
   "group switched" event with origin, and a group-aware preset selection window (group buttons
   instead of bank buttons, paged when there are more than 6; slot tiles named after the
   processors).
2. **Preset delivery without filling the card.** Generated presets go to a cache keyed by
   content (`presetRef` = a hash, or plugin URI + version), not to `pNNN` slots: the staged
   upload with a new location (e.g. `"groups"`), or a store on the host side the firmware reads
   (Anton's card directory, `ctrlv2/groups/<ref>.epr`). Two chains running the same
   plugin share one cached preset and differ only in values.
3. **Contexts keyed by group and slot**, not only by card bank/slot: `PresetContexts` gets the
   group as a key; suspension and pinning work the same.
4. **A group's performance page** (later): macros referencing controls in *several* presets of
   the group (today a performance file references controls of its own preset). This is the
   natural "chain macros" page.

**What the driver does.** On start and on `S_CHAIN_MAN` signals it sends the group table;
for each processor it builds the preset from the zctrls (cached by engine/URI and its controller
list) and delivers it when missing; it follows and drives the active chain and processor as
above; turns stay relative CCs → `zctrl.nudge` (§2.2), mapped through the foreground preset's
knob map (`02 52` gives the encoder map).

**Decisions (the owner, 2026-11-24).**
1. **Two modes.** Anton runs either in **mk2 mode** (the card's banks, standalone, as
   now) or in **DAW mode**, where a host defines the groups; zynthian is the first host. In DAW
   mode the groups replace the banks in the preset selection; the card's slots are untouched
   and come back in mk2 mode.
2. **A group is the whole chain:** its MIDI processors, the sound engine, the audio effects,
   the mixer strip, **plus Electra One sequencers and modulation sources** (native Electra One
   presets such as Euclidean, Cartesian, Send LFO) placed in that chain. Every parameter of the
   chain can be driven by those sources through **MIDI learn**.
3. **Sources are pinned by default.** A sequencer or modulation source keeps running when the
   group changes; processor presets are suspended and evicted as usual.
4. **The chain model lives in zynthian.** No Anton-side "set" file: which sources belong to a
   chain, their state and every learn binding are part of zynthian's chain state and
   snapshots. Anton holds only a cache.

#### 2.4.1 Group contents

| Slot kind | Preset | Context |
| --- | --- | --- |
| MIDI processor (arpeggiator, chord, …) | generated from its zctrls | suspended when not in front |
| sound engine | generated from its zctrls (or the LV2 converter's) | suspended |
| audio effect, one slot each | generated | suspended |
| mixer strip (level, balance, mute, solo, sends) | generated from the mixer processor's zctrls | suspended |
| Electra One sequencer | a native Electra One preset (Euclidean, Cartesian, …) | **pinned** |
| Electra One modulation source | a native Electra One preset (Send LFO, envelopes, …) | **pinned** |

The processors come in chain order; sources follow (or wherever the user adds them). The
16-context limit bounds the number of pinned sources across all chains; adding one beyond it
fails with a clear message (raise the limit if it bites).

#### 2.4.2 Sources and learn

**What a source puts out.** A sequencer plays notes; a modulation source a stream of values.
Both reach zynthian as MIDI from the Electra One (its Port 2, kept routed to the chains while the
driver owns Port 1 and CTRL, §3):
- **notes** on the chain's MIDI channel (the driver sets the source preset's device channel,
  `Device:setChannel`, when the source is added to a chain, so a source follows its chain);
- **value lanes** as 14-bit NRPN on a per-source address: each source output (an LFO, a
  sequencer's CC lane, a macro) gets a number from the driver when it's added, e.g. a range
  reserved for sources so it can't collide with the processors' own NRPN addresses
  (`docs/lv2-to-anton.md` §5.3). Inside the Electra One a source's lanes can also run over pipes
  (as Send LFO → Euclidean does today); the MIDI lane is what reaches zynthian.

**Learn, chain-wide.** Learning binds a source output to any zctrl of the chain, from either
side:
- on zynthian: zynthian's MIDI learn on a parameter, then move (or tap) the source output;
- on Anton: long-press a parameter in a processor preset → "learn" → pick a source output
  from a list the driver shows (or move it).

The binding is stored in **zynthian** (decision 4): the chain's MIDI-learn table, saved in the
ZS3 and snapshot like any chain binding.

**Set or modulate.** Zynthian's learned CCs set a parameter absolutely; an LFO should rather
move it *around* its base value with a depth. So zynthian gets a small extension, **modulation
bindings**: (source address → zctrl, depth, mode `set` | `modulate`, optional curve), applied as
base + depth × source without overwriting the stored base (like the Electra One's own performance
macros' `modulate`, P5). The base stays editable from both UIs; the depth is editable on
Anton (the parameter's learn page) and in zynthian. Stored in the chain state.

**Sequencer notes** go to the chain's synth through zynthian's router as now (Port 2 routed to
the chain, channel set by the driver); a sequencer's CC lanes are value lanes as above, so they
can be learned like any modulation source and recorded by zynseq (§3) if wanted.

#### 2.4.3 What zynthian stores

Per chain, in its state (saved in the ZS3 and snapshot):
- the Electra One sources of the chain: preset reference (the native Electra One preset, by content
  hash or name), its state (the values and its Lua `persist` data, fetched from Anton on
  save: `02 12` persisted data, `02 41`), pinned flag, its NRPN address range;
- the modulation bindings and learned bindings;
- nothing about processor presets beyond their cache key (they are regenerated from zctrls).

On snapshot load the driver rebuilds the groups, delivers missing presets, loads the sources
(pinned) with their saved state, and re-applies the channels.

#### 2.4.4 Steps (proposal)

| Step | What | Where |
| --- | --- | --- |
| Z1 | DAW mode in the firmware: host-defined groups replacing the banks (table, switch, event), a group-aware preset selection, a preset cache, contexts keyed by group/slot | firmware (`anton-host`), emulator, sims |
| Z2 | The zynthian driver, processors only: group table from `S_CHAIN_MAN`, presets from zctrls (`anton_layout.py`), relative turns → `nudge`, values/texts back, chain/processor/screen sync | zynthian-ui fork (`zyngine/ctrldev/`) |
| Z3 | Mixer strip slot; Electra One sources in a chain: add/remove from zynthian and Anton, pinned, channel follow, NRPN lane addresses, state saved in the chain | both |
| Z4 | Learn: chain-wide MIDI learn of source lanes, modulation bindings (set/modulate, depth) in zynthian, the learn page on Anton | both |
| Z5 | Group-wide macros (a performance page per group over several presets) | firmware |

## 3. L2: the sequencer loop

- **Automation playback.** zynseq plays CC automation into the router's `step_in`
  (`ZMIP_STEP`); each zctrl on a MIDI chain gets a **ZynStep binding** (the chain's channel, a CC
  < 128, `zynthian_chain_manager.py` `midi_cc_binding` with `ZMIP_STEP`), and those CCs are kept
  from the MIDI outputs (`update_automate_cc_filter`). Values set by playback mark the zctrls
  dirty, so the driver's polling shows them on the Electra One: the Electra One follows the automation.
- **Automation recording.** The driver consumes the Electra One's messages, so they don't reach the
  router's outputs or zynseq's recording path by themselves. Options to decide after reading
  zynseq's record path (`zynlibs/zynseq`): (a) the driver, on each nudge while zynseq records, also
  injects the zctrl's automation CC into the step path (e.g. `ui_send_ccontrol_change` toward the
  chain, or a zynseq API to add a CC event at the playhead); (b) a zynseq API "record controller
  value" keyed by zctrl, independent of CC numbers. (a) needs a deterministic automation CC per
  zctrl: the same addressing question as L0 (§4).
- **Clock and transport.** zynseq is the timebase master and sends MIDI clock to selected outputs.
  With the Electra One among them, the mk2 shims' `transport.onClock` follows zynseq: Electra One
  sequencer presets (Euclidean, Cartesian) run in zynthian's tempo, and their notes go into
  zynthian's chains through the router (notes are routed directly to engines). The driver can
  also mirror zynseq's play state and tempo (`S_STEPSEQ`) on the Electra One.
- **The Electra One's sequencers as zynthian chains' sources** need the Electra One routed as a MIDI input
  to those chains (ACTI or MULTI mode), while its control messages still go to the driver: the
  driver takes only its own channel/CTRL port (`ui_midi_chans`), and the sequencer's note channel
  stays routed.

## 4. Addressing (shared with L0)

One scheme serves the static presets (L0), automation (L2) and a real Electra One without the driver:
a deterministic controller address per zctrl. CC is limited to < 128 per channel in zynthian's
bindings and in the automation filter; NRPN isn't handled by `midi_control_change`. Options:
- extend zynthian's bindings to NRPN (14-bit address per processor slot and zctrl index), used
  by the L0 presets and by zynseq automation;
- or keep CC, with a per-processor allocation (zctrl index → CC) written as MIDI-learn bindings
  into the ZS3 when the driver or a preset is set up.

The L1 driver itself doesn't need it (relative CCs by knob position, mapped by the driver).
`docs/lv2-to-anton.md` will carry the decision for L0; this section and that one must agree.

## 5. L3: Anton on the zynthian

- Run `build/anton` on the device (Qt 6 and ALSA are there), started with the chain/session;
  autoconnect connects it like hardware (§2.3).
- Optionally show its screen inside zynthian's Qt UI: a QML view fed by the frame/event socket
  (`TODO.md`, Later; `docs/qt-frontend-plan.md` Q6), touches and knob events going back. Then a
  zynthian with a touchscreen has an "Electra One page" without the hardware.

## 6. Open questions

- Which device ids the driver loads for (real mk2 USB name vs Anton's client name), and
  whether Anton should present the real name by default.
- How zynthian's screens of 4 best fill the Electra One's 6×6 grid and 12 knobs per control set
  (2 or 3 zynthian screens per knob row?).
- zynseq's automation record path (§3), and whether a "record zctrl value" API is preferable to
  CC injection.
- NRPN bindings in zynthian (upstreamable?) vs CC allocation (§4).
- Whether the driver lives in the user's zynthian-ui fork only, or is offered upstream.
- Relation to zynthian-dbm (DrivenByMoss on zynthian): the native driver vs a DBM provider for
  zynthian's model through the surface link (§5 of surface-link.md).
