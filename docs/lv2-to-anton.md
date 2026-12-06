# LV2 plugins on zynthian as Electra One presets

Status: L0 of `docs/zynthian-integration.md` (2026-11-22). The converter, its test and the
zynthian-side spec are here; the zynthian side is designed, not built.

`tools/lv2/lv2_to_anton.py` turns an LV2 plugin's metadata (its TTL, as curated in
zynthian-data's `lv2-custom`) into an Electra One editor project (`.eproj`, mk2 layout, uploadable to
app.electra.one) and the preset the firmware reads (`.epr` + `.lua`, through
`tools/eproj_convert.py`). The controls come out grouped as zynthian groups them, so the Electra One
shows the same pages as zynthian's screen, nine zynthian pages at a time.

```sh
tools/lv2/lv2_to_anton.py --list                              # the plugins in lv2-custom
tools/lv2/lv2_to_anton.py amsynth --out /tmp/presets          # by name, URI or bundle name
tools/lv2/lv2_to_anton.py ~/some/plugin.lv2 --out DIR --name "My Synth"
tools/lv2/lv2_to_anton.py Obxd --midi cc --channel 5          # CCs for MIDI learn instead
tools/lv2/lv2_to_anton.py amsynth --packing rows --out DIR    # rows of 6, not 2x2 blocks
build/anton --headless --no-alsa --port 5601 --card /tmp/card --load /tmp/presets/amsynth.eproj
tools/lv2/check_presets.py /tmp/presets/*.epr --port 5601       # load each: parse and Lua errors
tests/lv2_test.py                                               # the fixture test
```

`--packing rows` (docs/zynthian-page-model.md §10, the rules zynthian's Grid layout uses):
the controls fill rows of 6 in zynthian's order, a page holds 36; a section starts on a new row,
except a short one (one row of at most 3 controls) that the rest of the current row holds; a
section that does not fit the rest of a page starts a new one, one larger than a page fills
pages ("Steps", "Steps 2"); an A/D/S/R or A/D/R screen is one envelope cell spanning a column
per stage, in one row, each stage on its own encoder. `anton_layout.pack_rows(screens,
columns, rows)` is the one implementation (any grid: mk2 6 x 6, Mini 4 x 2; zynthian-ui's
`zyngine/electra_layout.py` is a copy of this file); `pages_of(screens, packing)` and
`layout_json()` serve both packings, `name_pages()` names the pages of both. Fixtures:
`tests/fixtures/layout-rows/` (made-up controls, both packings) and
`tests/fixtures/layout-zynthian/` (real engines' screens from zynthian-ui's fixture, rows on
6 x 6 and 4 x 2). Over the 49 bundles `rows` gives 165 pages (`blocks` 165 too); all 56 presets
load. The default stays `blocks`.

Options: `--out DIR`, `--name`, `--uri` (one plugin of a bundle with several, e.g. calf.lv2),
`--source DIR` (where names and URIs are looked up, default `~/bastel/github/zynthian-data/lv2-custom`),
`--list [--json]`, `--midi zynthian|cc`, `--channel N`, `--colors HEX,HEX,...` (the palette),
`--color-by group|section|kind`.

Output per preset: `<name>.eproj`, `<name>.epr`, `<name>.lua`, and `<name>.map.json` (each
control's NRPN or CC, symbol, kind, port index; with `--midi cc` also a snapshot `midi_learn`
fragment). A plugin with more than 12 Electra One pages (the firmware's `Preset::MaxNumPages`) gives
several presets, `<name> 1`, `<name> 2`, ... (Surge XT and Vaporizer2: 3 each). Generated presets
are derived from third-party metadata: they are not committed (only the test's own fixture is).

## 1. The pieces

| File | What |
| --- | --- |
| `tools/lv2/ttl.py` | a Turtle reader (rdflib isn't installed here and isn't needed): `@prefix`/`@base`/`PREFIX`, IRIs resolved against the file, prefixed names, `a`, `[ ]` and `_:x` blank nodes, `( )` collections, `;` and `,` lists, short and long strings with escapes, `@lang`, `^^type`, numbers, booleans. Reads all 49 bundles' 56 files (VASTvaporizer2, 27840 triples, in 0.2 s). Not covered: RDF-star, escapes in local names. |
| `tools/lv2/lv2model.py` | the plugin's control ports as zynthian-ui describes them (`zynthian_lv2._get_plugin_ports`, `zynthian_engine_jalv.get_lv2_controllers_dict`) and zynthian's pages (`zynthian_engine.generate_ctrl_screens`), §2 |
| `tools/lv2/anton_layout.py` | the mapping and layout rules (§3, §4), from a neutral list of zynthian pages of `Control`s: no TTL in it, so the L1 driver can call it with zctrls (`docs/zynthian-integration.md` §2.2) |
| `tools/lv2/lv2_to_anton.py` | the command: ports → `Control`s with their addresses (§5), files, `--list` |
| `tools/lv2/check_presets.py` | loads presets in `build/anton` one at a time, reports parse and Lua errors, optionally runs an `anton_sim.py` script against each |
| `tests/lv2_test.py`, `tests/fixtures/lv2/mapping-test.lv2/` | a made-up plugin with a port for each case, and the checks (§7) |

`anton_layout.build_projects(title, uri, screens, Options(midi, channel, colors, color_by))`
takes `screens = [(page name, group key, group name, [Control])]`, zynthian's pages in its order,
and returns `[(title, project, lua, mapping)]`. A `Control` has name, symbol, kind
(`float|integer|list|toggle|trigger|path`), minimum, maximum, default, points (`[(value,
label)]`), logarithmic, unit, envelope (the designation's stage), group name, address (the NRPN
number), cc_hint and index. A zctrl gives all of these (`labels`/`ticks`, `is_toggle`,
`is_integer`, `is_logarithmic`, `envelope`, `group_name`).

## 2. What zynthian makes of LV2 metadata

**Sources.** zynthian-data's `lv2-custom/` has 49 curated bundles: a copy of the plugin's TTL
with zynthian's additions, installed over the plugin's own by `update_zynthian_data.sh`
(the zynthian-lv2-plugin skill, case B). The additions are LV2-standard, nothing zynthian-specific:
port groups (`pg:group` → a group with `lv2:name`/`rdfs:label`, `lv2:symbol`, sometimes
`lv2:displayPriority`), scale points, units, ranges, `epp:notOnGUI`, and the parameter
designations (`param:attack` ... `param:release`, `param:cutoffFrequency`, `param:resonance`,
`lv2:enabled`). 20 of the 55 plugins have `patch:writable` parameters (`lv2:Parameter`, set by
patch messages) besides or instead of control ports; for 9 (Surge XT, Vaporizer2, OB-Xf,
RipplerX, TAL-U-NO-LX, KR-106, CloudReverb, Multi-Comp, JC303: JUCE and DPF builds) they are all
the controls, 2036 of the 4030 in the 55 plugins. jv880.lv2 has no TTL (a list of preset names). The "LV2 Zynthian UI
Widget extension" (`zyngui:widget` bundles, `zynthian-ui/lv2/*-zyngui.lv2`) adds a Tk widget per
plugin and nothing about controls or pages; it isn't used here.

**Controllers** (`zynthian_lv2.py` 1318-1600, `zynthian_engine_jalv.py` 449-640):
- every input control port, then every `patch:writable` parameter (`world.find_nodes`);
  `epp:notOnGUI` ports are kept but not shown;
- a port with **two or more scale points is a list** of exactly those values, whatever its port
  properties (`lv2:enumeration` or not); else `lv2:toggled` a toggle (off/on), `epp:trigger` a
  trigger, `lv2:integer` an integer, else a float (logarithmic with `epp:logarithmic`);
  `atom:Path` parameters are file selectors;
- the envelope designations (delay, attack, hold, decay, sustain, fade, release) and the filter
  ones become the zctrl's `envelope`/`filter` attributes; zynthian then shows its envelope or
  filter widget on that page;
- for an Audio Effect, a port with `lv2:enabled` (or symbol bypass/enable) becomes zynthian's
  bypass; without one zynthian adds a jack-routing "bypass" zctrl (not a port: not mapped here).

**Pages** (`zynthian_engine.generate_ctrl_screens`, `get_ctrl_screen_name`):
1. controllers sorted by display priority, highest first: the port's `lv2:displayPriority` plus
   1000000 × its group's (stable, so port order otherwise);
2. grouped by the group's **symbol** in the order the groups first appear; the page name is the
   group's name (or the symbol); controllers without a group symbol (no group, or a group without
   `lv2:symbol`) all go into **"Params"**;
3. each group cut into pages of **4**: a group of up to 4 is one page named like the group, a
   bigger one gives "Name 1", "Name 2", ... (counted before the notOnGUI controllers are left
   out).

So zynthian has no explicit page objects: **its page names are the group names**, with " N"
appended for the pages of a group bigger than 4. The curated TTLs (soft rules of the skill:
groups of 4, multiples of 4) encode the structure in the group names, with **prefixes**:
`"Filter 1 - Main"`, `"Filter 1 - Mod"` (Odin2), `"Synth 1 - DCO1"` (synthv1),
`"PADsynth - GEN1"` (padthv1), `"Part 1: OSC"` (Vex), `"Multiband | Low"` (Multi-Comp),
`"LFO1 - Rate"` (OB-Xf), `"Resonator A - Model"` (RipplerX), or a shared first word: `"OP1 EG
Rate"`, `"OP1 EG Level"`, `"OP1 Pitch"` (Dexed), `"Osc Tune"`, `"Osc Waveform"` (Noize Mak3r),
`"Filter"`, `"Filter Env"` (amsynth). `lv2model.py` reproduces steps 1-3 exactly.

## 3. Pages and layout

**A zynthian page is a 2 × 2 block.** zynthian has 4 knobs per page; the V4/V5 layout puts them
top left, bottom left, top right, bottom right (`zynthian_gui_config.layout['ctrl_pos']`, order
0, 1, 2, 3). The mk2 has 12 knobs per control set, in two rows of 6. So each zynthian page takes
a 2 × 2 block of cells **in the same arrangement**, a control set holds 3 zynthian pages side by
side, and an Electra One page 9 (36 controls). The knob under a control is the one zynthian's knob
would be in the same corner; a zynthian page of 3 leaves its bottom right cell empty, as
zynthian's screen does. (This fits the "two zynthian screens per knob row" idea of
`docs/zynthian-integration.md` §2.2: three per control set.)

**Sections by prefix.** Consecutive zynthian groups whose names share a prefix form a section:
the part before `" - "`, `": "` or `" | "` when there is one, else the first word. Sections are
packed onto Electra One pages in zynthian's order:
- a section goes onto the current page if all its blocks fit in what's left, else it starts a
  new page (a section is never split when it fits on one page);
- a section bigger than a page (Helm's 38-step sequencer, Surge's "A LFOs") fills pages and goes
  on, its pages named "Name 2", "Name 3";
- 12 pages are a preset; more give another preset.

(`Control.span`, the cells zynthian's Lua widgets span in the row packing, docs/zynthian-page-model.md
§10 rule 8, does not apply here: blocks ignore it, and the converter's controls have none.)

**Names.**
- Page: the section's prefix (`"Filter 1"`), the common first words of its groups (`"OP1"`,
  `"Mono LFO"`), or the group name for a section of one group; a page with several sections
  joins them with "/" (`"Master/Amp/Osc"`), falling back to first words and `"+"` within 20
  characters (`Preset::MaxNameLength`). Same names get numbers.
- Group label: one label over each run of a group's blocks in a control set (span 2 per block,
  in the label band above the block); its text is the group name, without the section's prefix
  when the page holds that section alone (`"Main"`, `"Mod"` on page `"Filter 1"`), with it
  otherwise (`"Filter 1 Main"`). A group continued on the next control set gets the label again.
- Control: the port's name without a leading group or section name it repeats ("Amp Attack"
  under "Amp Env" → "Attack"; not when only a number would be left: "Step 1" stays), then
  shortened to 14 characters: common abbreviations (Frequency → Freq, Resonance → Reso, ...),
  then the longest words cut to 4 letters. List items 14 characters, labels 18.

**Colours.** A palette of the editor's five colours (blue 529DEC, orange F49500, green 03A598,
purple C44795, red F45C51) cycled per group (`--color-by group`, default), per section, or by
control kind (`--color-by kind`); `--colors` replaces the palette. A group's label has its
controls' colour.

## 4. Controls

| zynthian controller | Electra One control | Value |
| --- | --- | --- |
| float | fader | display 0..16383 (−8191..8192 and `bipolar` when the range is symmetric around 0), message 0..16383, Lua formatter `lv2Format` shows the port's value with its unit |
| float, `epp:logarithmic`, minimum > 0 | fader | as float, the position logarithmic (§5); the formatter shows `lo·(hi/lo)^t` |
| float, logarithmic, minimum ≤ 0 | fader | linear (approximated: 2 ports, MDA DX10) |
| integer (range ≤ 16383) | fader | display minimum..maximum (integer steps, `bipolar` when the range crosses 0), message 0..max−min; the formatter only for a unit |
| list (≥ 2 scale points) | list | overlay of the labels in value order, item values 0..n−1 (the index), default the nearest point |
| toggle | pad, toggle | off 0, on 1; default on when the default is above the minimum |
| trigger | pad, momentary | off 0, on 1 |
| a zynthian page that is exactly attack, decay, sustain, release (designations, or names in a group called "...Env...", "ADSR", "EG") | `adsr` over the 2 × 2 block (`--packing rows`: one cell spanning 4 columns of a row, stages in order A D S R) | each stage a value as a float above, its own NRPN, its own knob: the knob in the corner where zynthian has that stage (rows: the knob under its column) |
| same with attack, decay, release | `adr` | same, 3 knobs |
| delay / hold / fade stages, mixed pages | faders | (2 stages in Calf Monosynth) |
| `epp:notOnGUI` | left out | as zynthian |
| `atom:Path` parameter (files) | left out | can't be set from a knob |
| output control ports | left out | noted in the map for later meters (76 in the 55 plugins) |

The formatter is one Lua function for every value: a table maps the NRPN (or CC) number to
{kind, lo, hi, decimals, unit}; decimals from the range (span ≥ 100: 0, ≥ 10: 1, ≥ 1: 2, else
3); Hz above 1000 as kHz, ms above 1000 as s. The default value of each control is the port's
`lv2:default`. The `filter` designations get no special control (zynthian's filter widget has no
Electra One counterpart); cutoff and resonance are faders.

## 5. Addressing: NRPN by port index, a small zynthian feature

### 5.1 What zynthian has today

- **MIDI learn** (`zynthian_chain_manager.add_midi_binding`, `_midi_control_change`): CC only
  (7 bit, 0..127 → the range; logarithmic zctrls `min + range·(10^(v/127)−1)/9`), per input
  device, channel and optionally chain; stored in the snapshot's `midi_capture` →
  `<device uid>` → `midi_learn`: `{"<chain><chan><cc>" hex: [[processor id, symbol]]}`.
  Absolute/relative mode is detected from the first values.
- **No fixed scheme**: no NRPN anywhere in zyngine (`midi_control_change` handles CC < 128; bank
  select CC 0/32 is special), no per-engine CC map for LV2 beyond a few MIDI controllers per
  synth (`plugin_ctrl_info`: mod wheel, volume ... sent to the plugin as MIDI). LV2's
  `midi:binding` appears in one bundle (Nekobi, 8 ports) and zynthian ignores it.
- **Automation** (zynseq) uses its own CC per zctrl on `ZMIP_STEP` (ZynStep bindings), < 128 per
  channel (`docs/zynthian-integration.md` §3).
- **ctrldev drivers** get a device's events first; DrivenByMoss on zynthian
  (drivenbymoss-rust `backends/zynthian`, used by the zynthian-dbm fork) maps parameter pages of
  8 (two zynthian screens) for its controllers dynamically, by knob position. That's the L1
  approach, not a static preset's.

CC learn can't carry these presets: 128 CCs a channel against up to 775 controls (Surge XT), 7
bit for 14-bit faders, processor ids that exist only inside a snapshot, and learning or writing
bindings per snapshot. OSC isn't reachable from the Electra One (no network).

### 5.2 The decision

**NRPN on the chain's MIDI channel, the NRPN number deterministic per controller, the value 14
bit, handled by zynthian's core (not a driver):**

| | |
| --- | --- |
| channel | the MIDI channel of the chain to control (zynthian's `midi_chan`), the preset's device channel (`--channel`, default 1) |
| NRPN number | the LV2 **port index** (0..8191); for `patch:writable` parameters **8192 + n**, n the position of the parameter among the plugin's parameters **sorted by symbol** (lilv's symbol: `lv2:symbol`, else derived from the URI) |
| messages | CC 99 (NRPN MSB), CC 98 (LSB), CC 6 (data MSB), CC 38 (data LSB), as the Electra One sends them (`lsbFirst` false, no RPN reset); the value is applied on CC 38 |
| value | by the controller's kind (the binding kinds, numbered as in the SysEx): |

| kind | | NRPN value v → zctrl value x |
| --- | --- | --- |
| 0 linear | float | x = min + (max − min) · v / 16383 |
| 1 logarithmic | float, `is_logarithmic`, min > 0 | x = min · (max / min)^(v / 16383) |
| 2 integer | integer, max − min ≤ 16383 | x = min + v |
| 3 index | list (labels/ticks) | x = ticks[v] (clamped) |
| 4 toggle | toggle | x = max if v else min |
| 5 trigger | trigger | x = max if v else min (momentary) |

min and max are the zctrl's (`value_min`, `value_max`): for a list zynthian's are the first and
last scale point, and the index needs only `ticks`. The kind follows from the zctrl's own flags,
so zynthian needs no table from the preset.

Why port index: it comes from the plugin binary, so it stays when zynthian-data's curated TTL is
edited (groups, names, ranges), it's unique, and it fits 14 bits (the highest in the 49 bundles is
Odin2's 262). Symbols are zynthian's stable API but aren't numbers; the parameters have no index,
hence their sorted position (stable as long as the plugin's parameter set is; the SysEx binding
below covers changes). The scheme works for any MIDI source, a real Electra One without a driver
included, and needs nothing per snapshot.

### 5.3 The zynthian-side feature (spec, not built)

In the user's zynthian-ui fork:

1. **Addresses.** `zynthian_lv2._get_plugin_ports` records `'index': i` for control ports, and
   for `patch:writable` parameters `'index': 8192 + position in sorted(symbols)`.
   `zynthian_engine_jalv.get_lv2_controllers_dict` passes it as a new zctrl option `nrpn`
   (`zynthian_controller`: `self.nrpn = options.get('nrpn')`). Other engines may give their
   zctrls `nrpn` numbers by their own rule later (the same field).
2. **Parsing.** `zynthian_chain_manager.midi_control_change(zmip, chan, cc, val)`: a small NRPN
   state per (zmip, chan): CC 99/98 set the number, CC 101/100 (RPN) clear it, CC 6 keeps the
   MSB, CC 38 completes v = MSB·128 + LSB and dispatches; a CC 6 without a CC 38 within 5 ms
   dispatches v = MSB·128 (a sender of 7-bit data entry).
3. **Dispatch.** The target chains are those on that MIDI channel (`_midi_chan_2_chain_ids[chan]`);
   in each, the processor bound to the announced URI (4.), else the first processor that has a
   zctrl with that `nrpn`. An optional setting "NRPN active chain channel"
   (`ZYNTHIAN_MIDI_NRPN_ACTIVE_CHAN`, default off) makes one channel always address the active
   chain, which reaches audio-effect chains (they have no MIDI channel). The value is decoded
   per kind (table above) and set with `zctrl.set_value(x)`.
4. **Filtering.** CC 98, 99, 6, 38 (and 100, 101) on a channel in NRPN use are not passed to the
   engines on that channel (a zyncore CC filter like the automation filter,
   `update_automate_cc_filter`), so a synth doesn't see data entry.
5. **Feedback.** When a zctrl with `nrpn` changes from elsewhere (zynthian's knobs, presets,
   automation, a ZS3), zynthian sends the NRPN (kind encoding, 4 CCs) to the output of the device
   that last addressed that chain with NRPN (`lib_zyncore.dev_send_ccontrol_change`); the
   Electra One parses incoming NRPN and moves the control. This is the CC feedback broker's job
   (`zynthian_cc_feedback.py`), extended to NRPN.
6. **Selection and state.** On by default for every input (NRPN numbers don't collide with CC
   learn); a per-device flag `"zctrl_nrpn": false` in the snapshot's `midi_capture` state turns
   it off. Nothing else goes into a snapshot.
7. **The preset's announcement (SysEx, optional to implement).** The generated Lua sends, when
   the preset is ready and when asked (manufacturer id 7D, non-commercial, then "ZE"):

   | Message | Direction | Meaning |
   | --- | --- | --- |
   | `F0 7D 5A 45 01 <URI ASCII> F7` | Electra One → zynthian | this preset is for that plugin: bind (device, channel) to the processor with that URI in the chain on the channel |
   | `F0 7D 5A 45 02 (<NRPN MSB> <LSB> <kind> <symbol ASCII> 00)… F7` | Electra One → zynthian | the binding, in pieces of ≤ 200 bytes: NRPN number → zctrl symbol and kind; overrides the deterministic numbers (a TTL that changed since the preset was made still works) |
   | `F0 7D 5A 45 03 F7` | Electra One → zynthian | end of the binding: send me the current values (zynthian answers with every bound zctrl's NRPN) |
   | `F0 7D 5A 45 10 F7` | zynthian → Electra One | hello: announce yourself again (zynthian started after the preset, the device was plugged in, the chain on the channel changed) |

   A minimal implementation ignores 01/02 and answers 03 with the dump; the deterministic numbers
   alone work.
8. **Automation (L2).** Unchanged: zynseq keeps its ZynStep CC per zctrl. A zctrl set by NRPN is
   recorded through its ZynStep CC (`docs/zynthian-integration.md` §3, option (a)); the Electra One's
   address and the automation CC don't need to be the same number. This is the first option of
   that document's §4 ("extend zynthian's bindings to NRPN").

### 5.4 Fallback: `--midi cc`

CCs 1-119 without 0/6/32/38/96-101, channel after channel from `--channel` (a device per
channel); a port's `midi:binding` CC is used when it's free (Nekobi). Values 0..127 as
zynthian's learn reads them (linear; logarithmic with zynthian's `10^` curve, which the
formatter mirrors). `<name>.map.json` has `midi_learn`, the snapshot fragment
(`"ff<chan><cc>": [["PROC_ID", symbol]]`, global binding): replace PROC_ID with the processor's
id and merge it into the snapshot's `midi_capture["<device uid>"]["midi_learn"]`, or learn by
hand in the order of the map. Works with today's zynthian; 7 bit, and limited to what 16 × 110
CCs hold.

## 6. Results over the 49 bundles

All 49 bundles of `lv2-custom` (55 plugins: calf.lv2 has 2, zeroconvo.lv2 6) converted with the
defaults and loaded in `build/anton` headless (`tools/lv2/check_presets.py`): **56 presets from
52 plugins, all loaded, 0 parse errors, 0 Lua errors**. Not converted: jv880 (no TTL) and the
three x42 Preset Convolvers (no input controls). Columns: input control ports + `patch:writable`
parameters; mapped (controls on the Electra One, envelope stages counted singly); zynthian's pages;
Electra One pages (presets when more than one); envelope controls; lists; pads; logarithmic faders;
left out: notOnGUI / file paths / output ports.

| Bundle | Plugin | Ports + params | Mapped | zynthian pages | Electra One pages (presets) | Env | Lists | Pads | Log | Skipped: hidden / path / outputs |
|---|---|---|---|---|---|---|---|---|---|---|
| 4k-eq-2 | 4K EQ 2 | 26 + 0 | 22 | 7 | 1 | 0 | 2 | 6 | 0 | 4 / 0 / 3 |
| AIDA-X | AIDA-X | 21 + 2 | 21 | 7 | 1 | 0 | 2 | 5 | 0 | 0 / 2 / 3 |
| amsynth | amsynth | 41 + 0 | 41 | 14 | 2 | 2 | 9 | 0 | 0 | 0 / 0 / 0 |
| argotlunar2 | Argotlunar2 | 39 + 0 | 38 | 13 | 2 | 0 | 11 | 0 | 0 | 1 / 0 / 1 |
| cabsim-IR-loader | IR loader cabsim | 1 + 1 | 1 | 1 | 1 | 0 | 0 | 0 | 0 | 0 / 1 / 0 |
| calf | Calf Monosynth | 52 + 0 | 51 | 16 | 2 | 0 | 7 | 2 | 13 | 1 / 0 / 0 |
| calf | Calf Organ | 125 + 0 | 125 | 42 | 5 | 3 | 25 | 1 | 18 | 0 / 0 / 0 |
| CHOWTapeModel | CHOWTapeModel | 53 + 0 | 52 | 17 | 2 | 0 | 18 | 0 | 0 | 1 / 0 / 1 |
| CloudReverb | CloudReverb | 2 + 46 | 46 | 15 | 2 | 0 | 9 | 0 | 0 | 2 / 0 / 1 |
| dexed | Dexed | 168 + 0 | 168 | 46 | 7 | 0 | 30 | 3 | 0 | 0 / 0 / 0 |
| drmr | DrMr Sampler | 65 + 0 | 65 | 17 | 3 | 0 | 0 | 0 | 0 | 0 / 0 / 0 |
| fil4 | x42-eq - Parametric Equalizer Mono | 33 + 0 | 32 | 9 | 1 | 0 | 11 | 0 | 8 | 1 / 0 / 1 |
| fil4 | x42-eq - Parametric Equalizer Stereo | 33 + 0 | 32 | 9 | 1 | 0 | 11 | 0 | 8 | 1 / 0 / 1 |
| gx_barkgraphiceq | GxBarkGraphicEQ | 24 + 0 | 24 | 6 | 1 | 0 | 0 | 0 | 0 | 0 / 0 / 24 |
| gx_graphiceq | GxGraphicEQ | 11 + 0 | 11 | 3 | 1 | 0 | 0 | 0 | 0 | 0 / 0 / 11 |
| Helm | Helm | 140 + 0 | 139 | 40 | 6 | 3 | 51 | 0 | 0 | 1 / 0 / 1 |
| JC303 | JC303 | 2 + 15 | 15 | 4 | 1 | 0 | 1 | 0 | 0 | 2 / 0 / 1 |
| jv880.lv2 | (no TTL: preset names only) | | | | | | | | | |
| mod-mda-DX10 | MDA DX10 | 16 + 0 | 16 | 5 | 1 | 1 | 0 | 0 | 0 | 0 / 0 / 0 |
| mod-mda-JX10 | MDA JX10 | 24 + 0 | 24 | 8 | 1 | 2 | 3 | 0 | 0 | 0 / 0 / 0 |
| mod-mda-TestTone | MDA TestTone | 8 + 0 | 8 | 2 | 1 | 0 | 2 | 0 | 0 | 0 / 0 / 0 |
| Multi-Comp | Multi-Comp | 2 + 99 | 99 | 29 | 5 | 0 | 34 | 0 | 0 | 2 / 0 / 1 |
| MVerb | MVerb | 9 + 0 | 9 | 3 | 1 | 0 | 0 | 0 | 0 | 0 / 0 / 0 |
| Nekobi | Nekobi | 8 + 0 | 8 | 2 | 1 | 0 | 1 | 0 | 0 | 0 / 0 / 0 |
| neural_amp_modeler | Neural Amp Modeler | 3 + 1 | 3 | 1 | 1 | 0 | 0 | 0 | 0 | 0 / 1 / 0 |
| Neuralrack | Neuralrack | 28 + 5 | 25 | 9 | 1 | 0 | 0 | 8 | 0 | 4 / 4 / 3 |
| novachord | Novachord | 16 + 0 | 16 | 5 | 1 | 0 | 13 | 0 | 0 | 0 / 0 / 0 |
| OB-Xf | OB-Xf | 2 + 102 | 102 | 31 | 4 | 2 | 35 | 0 | 0 | 2 / 0 / 1 |
| Obxd | Obxd | 81 + 0 | 80 | 22 | 3 | 2 | 24 | 0 | 0 | 1 / 0 / 0 |
| Odin2 | Odin2 | 259 + 0 | 258 | 73 | 10 | 4 | 40 | 0 | 0 | 1 / 0 / 1 |
| OS-251 | OS-251 | 33 + 0 | 32 | 10 | 2 | 1 | 8 | 0 | 0 | 1 / 0 / 1 |
| padthv1 | padthv1 | 90 + 5 | 93 | 30 | 4 | 0 | 6 | 6 | 0 | 0 / 2 / 0 |
| raffo | Raffo Synth | 32 + 0 | 32 | 8 | 1 | 2 | 12 | 0 | 0 | 0 / 0 / 0 |
| Ratatouille | Ratatouille | 17 + 4 | 13 | 5 | 1 | 0 | 0 | 7 | 0 | 4 / 4 / 3 |
| regrader | Regrader | 21 + 0 | 21 | 6 | 1 | 0 | 0 | 5 | 1 | 0 / 0 / 1 |
| RipplerX | RipplerX | 2 + 77 | 77 | 21 | 3 | 3 | 12 | 0 | 0 | 2 / 0 / 1 |
| samplv1 | samplv1 | 81 + 13 | 91 | 29 | 4 | 1 | 4 | 11 | 0 | 0 / 3 / 0 |
| Surge XT | Surge XT | 2 + 775 | 775 | 196 | 25 (3) | 0 | 0 | 0 | 0 | 2 / 0 / 1 |
| synthv1 | synthv1 | 145 + 5 | 148 | 46 | 6 | 1 | 12 | 17 | 0 | 0 / 2 / 0 |
| TAL-Dub-3 | Tal-Dub-3 | 15 + 0 | 12 | 4 | 1 | 0 | 3 | 0 | 0 | 3 / 0 / 0 |
| TAL-NoiseMaker | Noize Mak3r | 93 + 0 | 83 | 25 | 3 | 2 | 28 | 0 | 0 | 10 / 0 / 0 |
| TAL-Reverb-3 | Tal-Reverb-III | 11 + 0 | 9 | 3 | 1 | 0 | 2 | 0 | 0 | 2 / 0 / 0 |
| TAL-U-NO-LX-V2 | TAL U-No-LX-V2 | 2 + 73 | 73 | 20 | 3 | 1 | 36 | 0 | 0 | 2 / 0 / 1 |
| tape-echo-2 | Tape Echo 2 | 20 + 0 | 17 | 5 | 1 | 0 | 3 | 2 | 0 | 3 / 0 / 2 |
| Ultramaster KR-106 | Ultramaster KR-106 | 2 + 55 | 55 | 18 | 3 | 1 | 29 | 0 | 0 | 2 / 0 / 1 |
| VASTvaporizer2 | Vaporizer2 | 2 + 755 | 755 | 210 | 27 (3) | 5 | 249 | 0 | 0 | 2 / 0 / 1 |
| vex | Vex | 93 + 0 | 92 | 32 | 4 | 6 | 0 | 0 | 0 | 1 / 0 / 0 |
| ZamComp | ZamComp | 8 + 0 | 8 | 3 | 1 | 0 | 0 | 1 | 1 | 0 / 0 / 2 |
| ZamCompX2 | ZamCompX2 | 9 + 0 | 9 | 3 | 1 | 0 | 1 | 1 | 1 | 0 / 0 / 2 |
| ZamEQ2 | ZamEQ2 | 12 + 0 | 12 | 4 | 1 | 0 | 0 | 0 | 6 | 0 / 0 / 0 |
| zeroconvo | x42 - Preset Convolver Mono | 0 + 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 / 0 / 1 |
| zeroconvo | x42 - IR Convolver Mono | 4 + 1 | 4 | 2 | 1 | 0 | 0 | 2 | 0 | 0 / 1 / 1 |
| zeroconvo | x42 - Preset Convolver Stereo | 0 + 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 / 0 / 1 |
| zeroconvo | x42 - IR Convolver Stereo | 4 + 1 | 4 | 2 | 1 | 0 | 0 | 2 | 0 | 0 / 1 / 1 |
| zeroconvo | x42 - Preset Convolver Mono => Stereo | 0 + 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 / 0 / 1 |
| zeroconvo | x42 - IR Convolver Mono => Stereo | 4 + 1 | 4 | 2 | 1 | 0 | 0 | 2 | 0 | 0 / 1 / 1 |
| **total** | 55 plugins | 1994 + 2036 | 3950 | 1140 | 165 | 42 | 744 | 81 | 56 | 58 / 22 / 76 |

Totals: 3950 controls mapped (of 4030 ports and parameters), 1140 zynthian pages in 165 Electra One
pages, 42 envelope controls, 744 lists, 81 pads, 56 logarithmic faders; left out 58 notOnGUI,
22 file paths, 76 outputs. Approximated: 2 logarithmic ports with minimum 0 (MDA DX10) are
linear; 2 envelope stages without an Electra One equivalent (delay/hold, Calf Monosynth) are faders;
toggles that have scale points (CHOWTapeModel's On/Off, ...) are lists of two, as in zynthian.
How well a plugin comes out depends on its curation: the plugins whose groups are curated to 4
(Odin2, Dexed, OB-Xf, synthv1, RipplerX) fill the blocks; a few have big unsplit groups
(Surge XT's "FX" of 212, Vaporizer2's FX buses of 132, Helm's sequencer) that become runs of
pages; plugins without groups (Nekobi, GxGraphicEQ, MDA TestTone) are one "Params" section.

Contact sheets looked at (every page and control set, `tools/anton_walk.py`): amsynth (synth,
2 envelopes), CHOWTapeModel (effect), Vex and MDA JX10 (envelopes), Helm (51 lists), Odin2 (10
pages of prefixed sections). Things seen and fixed on them: page names cut mid-word (now joined
section names), labels that lost their section on mixed pages ("Main" → "Filter 1 Main"), names
cut mid-word ("Compression Am" → "Comp Amt").

## 7. Test

`tests/lv2_test.py` (stdlib; `--no-emulator` skips the emulator part; port 5610):
`tests/fixtures/lv2/mapping-test.lv2/mapping-test.ttl` is a made-up plugin with a port or
parameter for each case: an adsr by designations, an adr by names, delay/hold stages, an
enumeration (labels with escapes, points out of order), scale points on a float, a symmetric float
and integer (bipolar), a toggle, a trigger, `lv2:enabled`, a logarithmic port with a unit and a
`midi:binding`, an integer with a unit, a notOnGUI port, a group without `lv2:symbol`, a group
with `lv2:displayPriority`, a group of 6 (two zynthian pages), prefixed groups (one section), a
20-control section that starts the second page, a `patch:writable` float and a path parameter, an
output port. Checked: the Turtle reader on tricky syntax, lilv's symbol rule, zynthian's pages
and kinds, every control of the `.epr` (type, range, NRPN, knob, envelope stages and knobs, list
labels, pad values, labels, page names), the Lua's formatter entries and binding table, the map,
`--midi cc` (the midi:binding hint, the first channel, the midi_learn fragment); then in
`build/anton`: loads without parse or Lua errors, answers the hello with the URI, the binding
and the end message, knob 1 sends its NRPN, and an incoming NRPN moves the list.

## 8. Open questions

1. **The zynthian feature (§5.3)**: NRPN in the core as specified, or only in the L1 ctrldev
   driver? The core version serves a real Electra One and any NRPN controller; the driver version
   needs the driver loaded. Who builds it, and is the SysEx announcement (§5.3 7.) wanted or is
   the deterministic numbering enough?
2. **Parameters' numbering**: 8192 + position by symbol changes if a JUCE plugin adds a
   parameter; acceptable with the announcement as the safety net, or should zynthian hash the
   symbol into 13 bits (collisions to handle)?
3. **Which chain**: the chain's MIDI channel (default), plus an optional "active chain" channel.
   Should the default be the active chain instead (one preset follows whichever chain of that
   plugin is selected), and what for two chains of the same plugin on one channel?
4. **Block order**: zynthian's V4/V5 corner order (A top left, D bottom left, S top right, R
   bottom right) mirrors the zynthian knobs but reads column-wise on the Electra One; row-wise (A D /
   S R) reads better on the Electra One's screen. Keep zynthian's?
5. **Density**: groups of 3 leave a cell empty, and small sections leave blocks empty at a page's
   end (1140 zynthian pages in 165 Electra One pages, 77 % of the blocks used). The denser mode is
   `--packing rows` (above); it loses the alignment with zynthian's pages.
6. **Big plugins**: Surge XT and Vaporizer2 need 3 presets each. Split by section into themed
   presets (Oscillators, LFOs, FX) instead of by 12 pages? Or leave such plugins to the L1 driver,
   which shows any page on demand?
7. **zynthian's MIDI controllers page** (mod wheel, volume ... for synths, `plugin_ctrl_info`)
   isn't in the LV2 data; add it as a first page with those CCs on the chain's channel?
8. **Lists with many items** (Vaporizer2 has 249 lists, some with hundreds of entries) use an
   overlay each (identical ones shared); they load, but a list of hundreds is slow to turn
   through: a fader with labels instead above some size?
9. **Output ports** (76) could become meters (custom controls fed by NRPN or SysEx from zynthian):
   wanted, and from which zynthian feature (the widget monitors)?
10. The device ids of a real mk2 on zynthian (ALSA "Electra Controller", ports Port 1/2/CTRL) for
    the per-device NRPN flag and feedback: to confirm on the device.
