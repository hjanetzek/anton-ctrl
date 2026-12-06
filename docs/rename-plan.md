# Rename plan: Electra host → Anton

Status: R1-R3 done (2026-12-06, branch `rename`, firmware `electra-host-rename`; see §8); R4-R6
open. Decided by the owner: before anything is made
public, the project gets a name of its own, **Anton**, so it doesn't use the Electra One
trademark as its name: a friendly first name, as Electra is one (from Greek myth). The logo may
later write it **anTon** ("Ton an": sound on, in German); text and code always say "Anton".
zynthian's Electra-style theme is called **Slate** (zynthian-ui's naming). Considered and
dropped: Tessera, Cynthia (close to zynthian, Synthia/Synthesia), Quantile (statistics noise).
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
| repository `electra-one` | `anton-ctrl` (owner, 2026-12-06; `anton` alone is likely taken on GitHub/PyPI) | directory `~/bastel/github/anton-ctrl`; firmware-mk1 is a subtree since 2026-12-06 (no hub needed) |
| CMake `project(electra)` | `project(anton)` | |
| binary `build/electra` | `build/anton` | the standalone emulator; its window title "Anton" |
| `libzynelectra.so`, target `zynelectra` | `libanton.so`, target `libanton` (`OUTPUT_NAME anton`) | soname `libanton.so.1` (`VERSION 1.0.0`); the CMake target can't be `anton`, the executable's |
| `include/zynelectra.h`, guard `ZYNELECTRA_H` | `include/anton.h`, `ANTON_H` | |
| C API prefix `ze_` / `ZE_` | `anton_` / `ANTON_` | ~60 calls, ~200 constants; `ze_runtime` → `anton_runtime`; `ANTON_API_VERSION` continues the count (8), so a stale wrapper fails loudly. A full word, not a two-letter prefix (in zynthian-ui `ts` reads as timestamp) |
| `host/lib/zynelectra.cpp`, `zynelectra.map` (version script `ze_*`) | `host/lib/anton.cpp`, `anton.map` (`anton_*`) | |
| `zynlibs/zynelectra/zynelectra.py`, `zynelectra_widget.py`, class `zynelectra`, `ZynElectraError` | `zynlibs/anton/anton.py`, `anton_widget.py`, class `anton`, `AntonError` | zynthian copies them unchanged |
| QML module `ElectraWidget`, classes `ElectraWidget`, `ElectraReplay`, target `electrawidget` | `AntonWidget`, `AntonWidget`, `AntonReplay`, `antonwidget` | `host/widget/` files renamed |
| `tools/electra_ctl.py`, `electra_png.py`, `electra_sim.py`, `electra_walk.py` | `tools/anton_remote.py`, `anton_png.py`, `anton_sim.py`, `anton_walk.py` | the control-port client is `anton_remote`, not `anton_ctl`, so it isn't read as the package `anton-ctrl` |
| `tools/lv2/electra_layout.py`, `lv2_to_electra.py` | `tools/lv2/anton_layout.py`, `lv2_to_anton.py` | zynthian's byte-identical copy and its fixture hash follow (§4) |
| `tests/zynelectra_test.py`, `zynelectra-tsan.supp` | `tests/anton_test.py`, `anton-tsan.supp` | |
| env `ELECTRA_DATA`, `ELECTRA_SCREENSHOT_DIR`, `ELECTRA_LIB`, `ELECTRA_TOOLS`, `ELECTRA_SOURCES`, `ELECTRA_WITH_CLI`, the tests' `ELECTRA` (the binary) | `ANTON_*`, `ANTON` | `ELECTRA_TOOLS` is dead since §16 of the in-process plan: removed. `ELECTRA_TRACE`/`ELECTRA_TRACE_BUFFER_SIZE` are the firmware's own macros (upstream): kept |
| env `ZYNELECTRA_TEST_SYSEX_THROUGH`, `ZYNELECTRA_TEST_POWER_COMMANDS` | `ANTON_TEST_*` | |
| JACK client default names (`electra`, the tests' `ze-a` etc.) | `anton`, `an-a` etc. | the engine's jacknames are zynthian's (§4); the ALSA client and ports keep the unit's USB names ("Electra Controller", "Electra Port 1/2", "Electra CTRL"): the editor, electraone-cli and the compat harness find the ports by them |
| docs `electra-display-list.md`, `lv2-to-electra.md`, `zynthian-electra-ui-brainstorm.md` | `display-list.md`, `lv2-to-anton.md`, `zynthian-anton-ui-brainstorm.md` | the display-list magic `"ED"` is kept: a format id, and changing it would only break stored lists |
| README title "Electra One host for Linux" | "Anton: a Linux host for Electra One presets and firmware (unofficial)" | plus the not-affiliated line and the GPL note |
| prose "the Electra", "the emulator" for our program | "Anton" | prose about the real unit keeps "the Electra One" / "the unit" |

### Inside the firmware fork (our additions only)

| Now | Anton | Notes |
| --- | --- | --- |
| macro `ELECTRA_HOST` (74 uses in `firmware-mk1`, 22 here) | `ANTON_HOST` | our host build switch; upstream never defines it |
| branch `electra-host` (+ `electra-host-*` worktree branches) | `anton-host` | made in the hub 2026-12-06, `electra-host` deleted; since the subtree conversion (`d2b553e`) a historical branch only |
| upstream names (`ElectraMidi`, `processElectraSysex`, `Electra` in identifiers, `electra.one` URLs) | unchanged | their code |

### zynthian-ui (electra-engine's side, the user's fork)

Decided by the owner with electra-engine (2026-12-06): the engine code becomes **`AT`** (per
preset entries `AT/<preset>`; it was `EL`, changed in R4 by the owner's decision), the generic entry "Lua Sources", "Lua MIDI scripts (plays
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
| engine code `EL`, favourites `preset-favorites/EL.json` | `AT`, `AT.json` | no migration (only test use so far); test snapshots rewritten |
| `zynthian_ctrldev_electra_one` (upstream's driver for the real unit) | unchanged | |

### Packaging (nura-builds)

| Now (planned) | Anton |
| --- | --- |
| package `electra-one` | `anton-ctrl` |
| `/usr/lib/libzynelectra.so` | `/usr/lib/libanton.so.N` |
| `/usr/lib/zynthian/qml/ElectraWidget` | `/usr/lib/zynthian/qml/AntonWidget` |
| `/usr/bin/electra` | `/usr/bin/anton` |
| `<zynthian-data>/presets/electra` | `<zynthian-data>/presets/anton` (the presets themselves keep their names) |

## 3. What is not renamed

- Saved data keeps working: the card layout, preset files, `electra-state` JSON
  (`"format": "electra-state"` names the Electra One's state format, used by our state
  get/set; **kept**, it's a format id) and snapshots zynthian stored with the engine (its code is `AT` since R4, without a migration: only test snapshots existed; the jacknames in
  their connections need the migration of R4).
- Commit history isn't rewritten. Old commit messages say "electra"; that's history.
- `data/` (the owner's presets, untracked) is untouched.

## 4. Steps

One coordinated pass, after the name check. Nothing is pushed until the end.

| Step | What | Where | Done when |
| --- | --- | --- | --- |
| R0 | Name check: trademark registers (EUIPO, USPTO, WIPO Global Brand Database) and music products for "Anton"; the GitHub name; the owner confirms | owner | confirmed |
| R1 | This repository: files and identifiers per §2 (a script: `git mv` for files, then a checked list of `sed` replacements on identifiers, not blind "electra" → "anton", since prose about the real unit and the protocol stays); `ze_` → `anton_`; API version 8; README and docs rewritten where they name our program | electra-one, branch `rename` in a worktree | **done** 2026-12-06 (§8) |
| R2 | The firmware fork: `ELECTRA_HOST` → `ANTON_HOST`, branch `anton-host` in the hub | firmware-mk1 | **done** 2026-12-06 on `electra-host-rename` (§8); the branch `anton-host` is made in the hub at the merge |
| R2b | Open fonts (low priority, after the rename is merged): a host build variant of the firmware's faces (`firmware-mk1/src/Graphics/Fonts/Fonts.inc`, made by `tools/makefont/makefont.py` from macOS Helvetica, Arial Bold and Menlo, plus Open Sans) from open fonts: Liberation Sans for Helvetica and Arial (metric-compatible, so layouts keep the unit's widths), DejaVu Sans Mono for Menlo, Open Sans unchanged. Why: to match the zynthian themes' fonts (Slate and the others). The 1× reference screens are regenerated; text widths and positions stay the unit's. The hi-res renderer and the widget replay use open fonts already | firmware-mk1 (host build), here | **done** 2026-12-06 (§9): `makefont.py --open` → `FontsOpen.inc`, `-DOPEN_FONTS` (default ON); advances identical but one (Liberation Sans Bold 17 px `z`, kept at the unit's); 1× references regenerated, suites green |
| R3 | The shared layout rules renamed: the new file's hash sent to electra-engine | here | **done** 2026-12-06: `tools/lv2/anton_layout.py` sha256 `a00c0af5454ed9a31fb098693205111c533e7838d557f4453db43c28e5de5d1e`; zynthian re-copies it in R4 |
| R4 | zynthian-ui per §2 (wrapper copies, envs, the layout rules' copy, jacknames and instance dirs, preset dirs); engine code `EL` → `AT`; no migrations (only test use: test snapshots rewritten); Grid and Slate unchanged | zynthian-ui (electra-engine) | **done** 2026-12-06 (zynthian-ui `electra-ui` 38d26366c, then the internal names 1e27a2618..639e2cc2d): `zynthian_engine_anton` (AT, "Lua Sources"), `zynthian_anton_runtime.py`, `GridModel` (`zynthian_grid_model.py`), `zyngine/anton_layout.py`, `tools/sync_anton.sh`, docs `anton-engine.md`/`qt-grid-layout.md`; the Qt internals (`control_electra.py`, `Electra*.qml`, `electra*` theme tokens) go to `grid*` on the theme session's branch |
| R5 | Directory and remotes: `~/bastel/github/electra-one` → `~/bastel/github/anton-ctrl` (worktrees re-added with `tools/worktree.sh`), memory notes updated | owner's machine | builds from the new path |
| R6 | Publication: the GitHub repository `anton-ctrl`, the firmware fork published as a fork of `electraone/firmware-mk1` (branch `anton-host`), README with the not-affiliated line, licence and attribution. GPL-3; keep upstream copyright headers and the bundled libraries' licence files; a short "modified for Anton, unofficial, not affiliated with Electra One" notice; `data/` is never published | owner | pushed (only when the owner says so) |

R1 and R2 landed together (the submodule pointer moved with R1; a subtree since); R4 follows R1-R3 so
zynthian re-copies once.

## 5. Brand assets

- `firmware-mk1/assets/ui-1.0.0.bmp` (1024 × 120, the firmware's UI bitmap) and anything the
  firmware draws as a logo or splash: check what Anton shows at boot and in menus. If the
  Electra One logo or wordmark appears, the host build shows a neutral "Anton" splash
  instead (a host-only replacement, `ANTON_HOST`), the asset stays in the fork untouched.
  **Checked 2026-12-06:** the boot splash (`src/Graphics/SplashScreen.cpp`, upstream) fades in
  the E1 mark's outline and prints "electra one mk1" over the version: the host build now
  skips the mark and prints "Anton" (`#ifdef ANTON_HOST` there; the device build unchanged).
  The menus (the six hardware buttons' windows: preset list, pages, ...) show no logo or
  wordmark. `assets/ui-1.0.0.bmp` is a glyph and icon atlas with no logo, and the host never
  shows it (only its file name is in the SysEx upload code). The window front end draws no
  image; its title is "Anton".
- Fonts: the firmware's fonts are part of the GPL repository; the hi-res renderer maps them to
  Open Sans / Liberation Sans (open licences). The host build's 1× faces are open too since
  R2b (§9); the device build keeps the unit's.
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
3. ~~Whether `ELECTRA_HOST` is worth renaming~~: renamed `ANTON_HOST` (R2).
4. ~~What the firmware shows as a brand at boot and in menus~~: the splash only, replaced (§5).

## 8. What R1-R3 did (2026-12-06)

- Applied as §2 with these differences: the repository and package `anton-ctrl`; the
  control-port client `tools/anton_remote.py`; the library's CMake target `libanton`
  (`OUTPUT_NAME anton`, soname `libanton.so.1`); the tests' JACK names `an-*`; the QML module
  compiled into the window `Anton` (was `Electra`); thread names `anton-fw`, `anton-hires`,
  `anton-alsain` ...; the tools' `--electra` option `--anton`; the LV2 fixture's URI
  `urn:anton-ctrl:test:mapping`; `electraCommandName` (ours) `sysexCommandName`; the wrapper's
  system fallback `libanton.so.1`; `ZYNELECTRA_LIB` `ANTON_LIB`.
- Kept: the ALSA client and port names (the unit's USB names, §2), `ELECTRA_TRACE*` (upstream
  macros), the firmware's `electraLuaEnter`/`electraLuaLeave` and `electra.dataFile` (named in
  the firmware's style, like upstream's `executeElectraLua`), the binding's SysEx id `7D 5A 45`
  ("ZE", a format id), recorded paths in `tests/fixtures/compat/` (the repository's directory
  until R5), dated history (old branch names, tags `electra-host-before-*`).
- In the fork: `ELECTRA_HOST` and `ARDUINOJSON_ELECTRA_HOST_SCALE` → `ANTON_HOST`,
  `ARDUINOJSON_ANTON_HOST_SCALE`; comments naming the zynelectra library → libanton; the
  splash (§5).
- `tools/worktree.sh` puts a worktree beside the main checkout, named after its directory
  (`../electra-one-NAME` now, `../anton-ctrl-NAME` after R5); since the subtree conversion
  (2026-12-06) without firmware branches or the hub.
- The gate: `tools/rename_gate.py` passes. Its classes: compat (`Electra One`, `Electra
  SysEx`, `Electra info`), format (`electra-state`, `"ZE"`), device-names, upstream
  (identifiers, log texts, the compat harness's files, Electra Link, the splash text quoted),
  third-party (electraone CLI, electra.one URLs, `zynthian_ctrldev_electra_one`, DrivenByMoss's
  Electra controller), zynthian (zynthian-ui's own names and electra-engine), repo-dir
  (recorded paths until R5), history (`electra-host-*`, old names in dated lines), plan (this
  file and the gate).
- zynthian (R4) re-copies `zynlibs/anton/` and `tools/lv2/anton_layout.py` (hash in §4); the
  in-process plan's UI strings now say "Anton engine unavailable", "Anton runtime stopped".

## 9. What R2b did (2026-12-06)

- `firmware-mk1/tools/makefont/makefont.py --open` writes `src/Graphics/Fonts/FontsOpen.h` and
  `FontsOpen.inc`: the eighteen faces of `Fonts.inc` cut from Liberation Sans Regular/Bold (for
  Helvetica and Arial Bold) and DejaVu Sans Mono Book/Bold (for Menlo), found with `fc-match`
  (or named by flags). Open Sans's four faces are carried over from `Fonts.inc` byte for byte:
  they were cut from the mk2's variable `OpenSans[wdth,wght].ttf` at wdth 87.5 / wght 550 and
  700, which isn't on this machine (Arch's ttf-opensans 3.003 is static, at 75 and 100 width);
  `--open-sans FILE` re-cuts them from a variable Open Sans (Google Fonts' current one: three
  advances round the other way, `/` `\` at 17 px and `*` at 22 px, one pixel narrower).
- Each open face takes its pixel size, baseline row, digit ink box and every advance from
  `Fonts.inc`, so every table and the layout code work unchanged. The comparison (the advances
  the open faces would have had at the unit's sizes): Liberation Sans against Helvetica 0 of
  95 at 11 and 46 px; Liberation Sans Bold against Arial Bold 0 at 11 and 47 px and 1 at 17 px
  (`z` 9 → 8, kept at 9); DejaVu Sans Mono against Menlo 0 in all eight faces. Liberation Sans
  Bold at 11 and 17 px reaches a row above the unit's cell (the top row of `` ` `` and of `$`
  is cut); its Huge digits are a row or two shorter than the unit's (the unit's ink box kept).
  Feeding every face of `Fonts.inc` back through the generator reproduces `Fonts.h` and
  `Fonts.inc` byte for byte, so the default output is unchanged; those files are untouched.
- The switch: `src/Graphics/Fonts/Faces.h` includes `FontsOpen.h` under `ANTON_OPEN_FONTS`, else
  `Fonts.h` (`TextAtlas.h`, `host/ra8876/hostshadow.cpp`, `host/bsp/hostwidgets.cpp` include
  it), and `FontData.cpp` picks the `.inc` the same way. CMake's `OPEN_FONTS` (default ON)
  defines `ANTON_OPEN_FONTS` for the host build; the device's Makefile never does.
- The 1× references: all 44 `tests/fixtures/screens` and the walk fixtures regenerated. Every
  difference is in glyph pixels: over the 48 screenshots the sims take, the hi-res render
  (`--hires 2`, which draws vector glyphs at the pens and baselines the 1× layout hands it) is
  pixel-identical between `-DOPEN_FONTS=OFF` and `ON`, so every position, width, line break and
  truncation is the unit's; the 1× differences (55872 pixels over the 44 references) fall in
  clusters no taller than a face's ink (12 px, 34 px for the Huge digits), and the same holds
  for the 97 screenshots of a walk over the four compat presets. `tests/pages.sim` and
  `tests/pagetouch.sim` checked a pixel inside a glyph (the `A` of "PAGE 01"); they check one
  of the tile above the name now.
