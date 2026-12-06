# Rename plan: Electra host → Anton

Status: plan (2026-12-06), nothing renamed yet. Decided by the owner: before anything is made
public, the project gets a name of its own, **Anton**, so it doesn't use the Electra One
trademark as its name: a friendly first name, as Electra is one (from Greek myth). The logo may
later write it **anTon** ("Ton an": sound on, in German); text and code always say "Anton".
zynthian's Electra-style theme is called **Slate** (zynthian-ui's naming). Considered and
dropped: Anton, Cynthia (close to zynthian, Synthia/Synthesia), Quantile (statistics noise).
Not legal advice; a quick check of trademark registers (EUIPO, USPTO; "ANTON" in classes 9 and
15, notably Anton Paar's marks) comes first. Don't use the Anton font (Google Fonts) in the
logo, and keep the logo clear of Electra One's wordmark.

## 1. The rule

- **Our names change**: the project, repository, binaries, libraries, modules, packages, JACK
  client names, environment variables, C API prefix, QML types, zynthian engine and docs
  titles.
- **Compatibility statements stay**: "runs Electra One presets (.epr, .eproj)", "the Electra
  One SysEx API", "built on the Electra One mk1 firmware (GPL)". Nominative use, always with
  "unofficial, not affiliated with Electra One".
- **The protocol stays byte for byte**: the SysEx manufacturer id `00 21 45`, the preset and
  state JSON formats, the card layout (`ctrlv2/`, `pNNN.epr`), the Lua API names. Presets must
  keep working unchanged.
- **The firmware fork stays Electra's code**: `firmware-mk1` is Electra One's GPL firmware. We
  keep its name, copyright notices and licence; our branch is an unofficial fork. Only our own
  additions inside it may be renamed (`ELECTRA_HOST`, below). Artwork that shows their brand
  (logos, splash) is not shown by Anton (§5).
- **Third-party names stay**: upstream zynthian's `zynthian_ctrldev_electra_one` (its driver
  for the real unit), the `electraone` CLI (`docs/electraone-cli.md`), DrivenByMoss's Electra
  support. They name the real product.

## 2. The mapping

### This repository

| Now | Anton | Notes |
| --- | --- | --- |
| repository `electra-one` | `anton-midi` (or `anton-host`; `anton` alone is likely taken on GitHub/PyPI) | directory `~/bastel/github/anton`; the hub stays `~/bastel/github/firmware-mk1` |
| CMake `project(electra)` | `project(anton)` | |
| binary `build/electra` | `build/anton` | the standalone emulator; its window title "Anton" |
| `libzynelectra.so`, target `zynelectra` | `libanton.so`, target `anton` | soname `libanton.so.N` (versioned at publication) |
| `include/zynelectra.h`, guard `ZYNELECTRA_H` | `include/anton.h`, `ANTON_H` | |
| C API prefix `ze_` / `ZE_` | `anton_` / `ANTON_` | ~60 calls, ~200 constants; `ze_runtime` → `anton_runtime`; `ANTON_API_VERSION` continues the count (8), so a stale wrapper fails loudly. A full word, not a two-letter prefix (in zynthian-ui `ts` reads as timestamp) |
| `host/lib/zynelectra.cpp`, `zynelectra.map` (version script `ze_*`) | `host/lib/anton.cpp`, `anton.map` (`anton_*`) | |
| `zynlibs/zynelectra/zynelectra.py`, `zynelectra_widget.py`, class `zynelectra`, `ZynElectraError` | `zynlibs/anton/anton.py`, `anton_widget.py`, class `anton`, `AntonError` | zynthian copies them unchanged |
| QML module `ElectraWidget`, classes `ElectraWidget`, `ElectraReplay`, target `electrawidget` | `AntonWidget`, `AntonWidget`, `AntonReplay`, `antonwidget` | `host/widget/` files renamed |
| `tools/electra_ctl.py`, `electra_png.py`, `electra_sim.py`, `electra_walk.py` | `tools/anton_ctl.py`, `anton_png.py`, `anton_sim.py`, `anton_walk.py` | |
| `tools/lv2/electra_layout.py`, `lv2_to_electra.py` | `tools/lv2/anton_layout.py`, `lv2_to_anton.py` | zynthian's byte-identical copy and its fixture hash follow (§4) |
| `tests/zynelectra_test.py`, `zynelectra-tsan.supp` | `tests/anton_test.py`, `anton-tsan.supp` | |
| env `ELECTRA_DATA`, `ELECTRA_SCREENSHOT_DIR`, `ELECTRA_LIB`, `ELECTRA_TOOLS`, `ELECTRA_SOURCES`, `ELECTRA_TRACE*`, `ELECTRA_WITH_CLI` | `ANTON_*` | `ELECTRA_TOOLS` is dead since §16 of the in-process plan: removed |
| env `ZYNELECTRA_TEST_SYSEX_THROUGH`, `ZYNELECTRA_TEST_POWER_COMMANDS` | `ANTON_TEST_*` | |
| JACK client default names (`electra`, the tests' `ze-a` etc.) | `anton`, `ts-a` | the engine's jacknames are zynthian's (§4) |
| docs `electra-display-list.md`, `lv2-to-electra.md`, `zynthian-electra-ui-brainstorm.md` | `display-list.md`, `lv2-to-anton.md`, `zynthian-anton-ui-brainstorm.md` | the display-list magic `"ED"` is kept: a format id, and changing it would only break stored lists |
| README title "Electra One host for Linux" | "Anton: a Linux host for Electra One presets and firmware (unofficial)" | plus the not-affiliated line and the GPL note |
| prose "the Electra", "the emulator" for our program | "Anton" | prose about the real unit keeps "the Electra One" / "the unit" |

### Inside the firmware fork (our additions only)

| Now | Anton | Notes |
| --- | --- | --- |
| macro `ELECTRA_HOST` (74 uses in `firmware-mk1`, 22 here) | `ANTON_HOST` | our host build switch; upstream never defines it |
| branch `electra-host` (+ `electra-host-*` worktree branches) | `anton-host` | in the hub and the submodule; old branch kept as an alias until the switch is verified, then deleted |
| upstream names (`ElectraMidi`, `processElectraSysex`, `Electra` in identifiers, `electra.one` URLs) | unchanged | their code |

### zynthian-ui (electra-engine's side, the user's fork)

Decided by the owner with electra-engine (2026-12-06) and kept: the engine code **`EL`** (per
preset entries `EL/<preset>`, the generic entry "Lua Sources", "Lua MIDI scripts (plays
Electra One presets)": compatibility prose), the layout **Grid** (`grid`/`grid4x2`, no
fallback), the theme **Slate**. None of them uses the mark as a name. What's left for R4:

| Now | Anton | Notes |
| --- | --- | --- |
| `zynlibs/zynelectra/` (the wrapper copies) | `zynlibs/anton/` (`anton.py`, `anton_widget.py`) | copied unchanged from here |
| envs `ZYNTHIAN_ELECTRA_LIB`, `_QML`, `_BIN` | `ZYNTHIAN_ANTON_*` | |
| `zyngine/electra_layout.py` (the shared rules' copy) | `zyngine/anton_layout.py` | new hash from R3 |
| jacknames `electra-NN`, instance dirs `<data>/electra/<jackname>` | `anton-NN`, `<data>/anton/<jackname>` | user-visible in routing: migration of snapshots' connections and a move of the instance dirs |
| preset dirs `presets/electra` (user banks, system data) | `presets/anton` | a move on first start |
| internal file and class names (`zynthian_engine_electra.py`, `zynthian_electra_model.py`, `ElectraModel`), docs `electra-engine.md`, `qt-electra-layout.md` | electra-engine's and the owner's call | not product names; renaming them is consistency, not a trademark need |
| favourites `preset-favorites/EL.json`, snapshots' engine code | unchanged | `EL` stays |
| `zynthian_ctrldev_electra_one` (upstream's driver for the real unit) | unchanged | |

### Packaging (nura-builds)

| Now (planned) | Anton |
| --- | --- |
| package `electra-one` | `anton` |
| `/usr/lib/libzynelectra.so` | `/usr/lib/libanton.so.N` |
| `/usr/lib/zynthian/qml/ElectraWidget` | `/usr/lib/zynthian/qml/AntonWidget` |
| `/usr/bin/electra` | `/usr/bin/anton` |
| `<zynthian-data>/presets/electra` | `<zynthian-data>/presets/anton` (the presets themselves keep their names) |

## 3. What is not renamed

- Saved data keeps working: the card layout, preset files, `electra-state` JSON
  (`"format": "electra-state"` names the Electra One's state format, used by our state
  get/set; **kept**, it's a format id) and snapshots zynthian stored with the engine (its code `EL` stays; the jacknames in
  their connections need the migration of R4).
- Commit history isn't rewritten. Old commit messages say "electra"; that's history.
- `data/` (the owner's presets, untracked) is untouched.

## 4. Steps

One coordinated pass, after the name check. Nothing is pushed until the end.

| Step | What | Where | Done when |
| --- | --- | --- | --- |
| R0 | Name check: trademark registers (EUIPO, USPTO, WIPO Global Brand Database) and music products for "Anton"; the GitHub name; the owner confirms | owner | confirmed |
| R1 | This repository: files and identifiers per §2 (a script: `git mv` for files, then a checked list of `sed` replacements on identifiers, not blind "electra" → "anton", since prose about the real unit and the protocol stays); `ze_` → `anton_`; API version 8; README and docs rewritten where they name our program | electra-one, branch `rename` in a worktree | all suites green (`tests/run.sh`, engine, lv2, jack, widget, presetfiles, fuzz_replay, the library test plain/`--jack`/ASan/TSan); the grep gate (§6) clean |
| R2 | The firmware fork: `ELECTRA_HOST` → `ANTON_HOST`, branch `anton-host` in the hub | firmware-mk1 | builds; R1's suites green on it |
| R3 | The shared layout rules renamed: the new file's hash sent to electra-engine | here | the hash recorded |
| R4 | zynthian-ui per §2 (wrapper copies, envs, the layout rules' copy, jacknames and instance dirs, preset dirs); a migration for snapshots' jacknames/connections and a move of the preset and instance dirs; `EL`, Grid and Slate unchanged | zynthian-ui (electra-engine) | their suite green; a snapshot saved before the rename loads after it |
| R5 | Directory and remotes: `~/bastel/github/electra-one` → `~/bastel/github/anton` (worktrees re-added with `tools/worktree.sh`), memory notes updated | owner's machine | builds from the new path |
| R6 | Publication: the GitHub repository `anton`, the firmware fork published as a fork of `electraone/firmware-mk1` (branch `anton-host`), README with the not-affiliated line, licence and attribution | owner | pushed (only when the owner says so) |

R1 and R2 can land together (the submodule pointer moves with R1); R4 follows R1-R3 so
zynthian re-copies once.

## 5. Brand assets

- `firmware-mk1/assets/ui-1.0.0.bmp` (1024 × 120, the firmware's UI bitmap) and anything the
  firmware draws as a logo or splash: check what Anton shows at boot and in menus. If the
  Electra One logo or wordmark appears, the host build shows a neutral "Anton" splash
  instead (a host-only replacement, `ANTON_HOST`), the asset stays in the fork untouched.
- Fonts: the firmware's fonts are part of the GPL repository; the hi-res renderer maps them to
  Open Sans / Liberation Sans (open licences). No change.
- Screenshots in docs: ours (emulator renders) are fine; don't publish `data/*.png` (third
  parties' preset screenshots).

## 6. The grep gate

After R1/R2, `git grep -in electra -- ':!firmware-mk1'` may only hit:
- compatibility prose ("Electra One presets", "the Electra One SysEx API", "the Electra One
  mk1 firmware", "not affiliated with Electra One");
- protocol and format ids (`electra-state`, the `Electra` in upstream identifiers we call);
- third-party names (`zynthian_ctrldev_electra_one`, `electraone` CLI, `electra.one` URLs,
  DrivenByMoss);
- history (`git log`, dated notes quoting old names).

A script (`tools/rename_gate.py`) lists every remaining hit with its class so the review is
mechanical; unknown hits fail it.

## 7. Open points

1. R0: the name check, and whether the GitHub owner name contains anything to avoid.
2. ~~The C prefix~~: `anton_` (a full word; electra-engine: two-letter prefixes like `ts` read as timestamps in zynthian-ui).
3. Whether `ELECTRA_HOST` is worth renaming (74 lines of the fork's diff) or stays as an
   internal macro name. Proposed: rename, so the fork's diff reads as Anton's.
4. What the firmware shows as a brand at boot and in menus (§5), checked before R6.
