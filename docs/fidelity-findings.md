# Fidelity findings

How closely the Linux host build behaves like an Electra One mk1, measured
against the firmware's own references (PLAN.md §6, phase 7). Every difference
is explained as one of: an **intended change** since the reference was
recorded, a **host artefact** (of this build or of the reference's recording
setup), or a **firmware bug** (then also in `docs/upstream-candidates.md`).

## 1. The compatibility scenarios against the v3.5.4 baselines

**What was compared.** `firmware-mk1/tools/compat` has six scenarios with
baselines recorded on a unit running v3.5.4 (`baseline/v3.5.4-*.json`): the
firmware's behavioural trace (MIDI in and out inside the firmware, Lua calls
and returns, parameter map changes) read over a J-Link, and the MIDI on the
wire captured by receivemidi on the three USB cables.

`tools/compat_replay.py` plays the same scenarios against the host's trace
build (`cmake -DTRACE=ON`, `build-trace/electra --trace FILE`): the trace is
the same firmware code (`src/System/Trace.cpp`) writing into a file instead of
an RTT buffer, the stimuli go in through the control port's virtual cables,
and the MIDI the firmware sends is collected from them. The result is written
in the harness's own recording format and judged by the harness's own
`electra_compat.py compare`. Each scenario starts with a fresh process (the
unit's reset) on a fresh card with the compat preset in bank 1 slot 2 and the
EEPROM pointing at it, as on the baselines' unit.

```sh
cmake -S . -B build-trace -G Ninja -DTRACE=ON && cmake --build build-trace
tools/compat_replay.py --compare --probes      # recordings and reports in tests/build/compat/
```

The recordings and the harness's reports are kept in `tests/fixtures/compat/`.

**Result** (2026-11-21, firmware v5.0.6 + `electra-host`): in all six
scenarios (boot, cc-sweep, cc-channels, notes, nrpn, program-change), the
**MIDI on the wire is identical** to the baseline on all three cables (the
boot's logger lines and the "available" message on CTRL; nothing on Port 1
and 2), and the **trace differs in exactly two records**, the same two in
every scenario. The harness says "BROKEN COMPATIBILITY" because one of them is
a record the baseline has and the host does not; both are explained:

| Difference | Kind | Explanation |
| --- | --- | --- |
| `+ LX kind=preset fn=onEnter` (the host calls the Lua `preset.onEnter`, which compat.lua does not define) | intended change | `481556b` "Call the whole preset lifecycle, as the mk2 does for one preset" (2026-10-29): a load now runs onEnter after onReady. v3.5.4 never called it. |
| `- LC kind=midi fn=onSysex` (one call of `midi.onSysex` the baseline has) | host artefact (the baseline's) | Traffic the recording host sent unasked: right after the boot the baseline logs "processGeneralSysex: manufacturer 0" and calls `midi.onSysex`, i.e. a SysEx starting `F0 00` arrived on Port 1 or 2. Nothing in the scenario sends it, and the trace does not record SysEx input bytes, so which program sent it is not known (the harness's README notes that macOS probes ports when they are opened). |

**The macOS probes.** The baselines also show two more `midi.onSysex` calls
("processGeneralSysex: manufacturer 7E", twice) and an ignored SysEx on CTRL
("message ignored. Not an Electra.One message") after the boot: the device
inquiries (`F0 7E 7F 06 01 F7`) macOS sends to each of the three ports as
receivemidi opens them. With `--probes`, the replay sends those three
inquiries after the boot, and the host's trace then has the same three records
at the same place; without it, the comparison lists them as lost too.

**What this does not show.** The baselines' stimuli are few (six scenarios, all
on the compat preset), and the trace's LOG and MEM records are not compared
(the harness leaves them out: they differ by design between versions).

## 2. The stress presets and the RAM model

The firmware refuses a preset that leaves less than 62,000 bytes of
`RamMonitor::adj_free()` once its model is built (`Presets::loadPreset`). The
host answers `adj_free()` from a model of the Teensy's 256 KB
(`host/bsp/HostRamMonitor.h`, `hostmemory.cpp`): 256 KB less 60 KB of static
data (ARCHITECTURE.md §1: 59 KB in the production image) less 6 KB of stack,
less the heap the firmware thread holds, scaled.

**What the unit loads.** All three stress presets load on a unit:
`tools/compat/SRAM-CANDIDATES.md` measured stress-mixed (288 controls, 576
values) and stress-max (216 controls, 864 values) loaded on the hardware with
60,560 and 53,808 bytes free afterwards, and the README's `--pages` advice says
the generator's output is meant to sit just under the ceiling.

**What the host loads** (2026-11-21): compat, stress-mixed, stress-max and
stress-sysex all load. `adj_free` after the load: compat 163,174, stress-mixed
117,142, stress-max 104,530, stress-sysex 104,500.

**Findings on the way there:**

- Phase 4 set the heap factor to 5/8 because stress-mixed sat on the threshold.
  That was a host artefact, not the factor: the host's own log tail (5,000
  lines kept for the control port's `log` and `logsearch`) was allocated on the
  firmware thread and counted as the firmware's heap, over 200 KB after a big
  preset's parse logs. It is now kept out (`HostHeapUncounted`).
- **The factor is now 3/4, assumed.** The preset model's types are 0.8 of their
  host size on the unit (Control 32 / 40 bytes, ControlValue 52 / 64, Message
  12 / 12; LookupEntry 8 / 16 and vectors of pointers 1/2), and the control
  value pool is the largest single part of a big preset's heap (massif:
  55 KB of 120 KB for stress-max). The unit's own figures cannot settle it more
  closely: fitting `free = base - f * heap` to the two measured presets gives
  f = 0.40 with a base of 102 KB, which contradicts the unit's own boot figure
  (v3.5.4: 158,776 bytes `adj_free` before a preset), because those
  measurements were taken after loading presets in a row and free RAM is
  bounded by the allocator's high water mark (SRAM-CANDIDATES.md says so). The
  v3.5.4 boot trace gives one more point: the compat preset grew the unit's
  heap by 40,904 bytes, the host's (v5.0.6, unscaled) by 32,056; the versions
  differ (the SRAM work since v3.5.4 shrank the model).
- With any factor up to about 1.1 all three stress presets load on the host;
  with the old 5/8 and the log tail counted, stress-max and stress-sysex did
  not. A unit measurement of `adj_free` right after a fresh boot with each
  stress preset would settle the factor (`tools/compat/measure_memory.py`).
- `--ram-model unlimited` loads anything.

## 3. Rendering

`tools/electra_walk.py OUTDIR` walks each compat preset on a fresh card: every
page (switched with `09 0A n` until a NACK), control sets 1-3 on each (the
left buttons), the detail view of the first three controls of page 1, the
page selection window. It found 1 page in compat, 8 in stress-mixed, 6 in
stress-max and 12 in stress-sysex (98 screenshots, 1 m 45 s). The contact
sheets and a curated set of full-size references are in `tests/fixtures/walk/`
(e.g. `stress-max-contact.png`); `tests/screens.sim` and
`tests/screens-stress.sim` compare the panel with `tests/fixtures/screens/`
(`expect screenshot NAME [TOL]` in `tools/electra_sim.py`), leaving out the
status line's MIDI activity labels and the memory gauge, which vary between
runs.

Looked at by eye: names, values (Lua formatters), faders, envelopes with their
four-knob detail view, groups, lists, the dimmed inactive control sets, the
page selection. Nothing garbled or missing. There is no screenshot of a unit
to compare them with; a unit's own screenshot (`7F 76`, fetched with `02 35`)
would settle the pixel details of the RA8876's rasteriser (PLAN.md §3.3).

## 4. Sanitizers (phase 8)

All regression scripts (`tests/run.sh`, ten) and `tests/alsa.sh`, three ways, 2026-11-21:

- ASan + UBSan without the zeroing allocator (`-DSANITIZE=ON -DZERO_MALLOC=OFF`), ASan filling
  every new allocation with 0xBE up to 4 MB (`max_malloc_fill_size=4194304`), so code that
  relies on fresh heap memory being zero would read garbage: all PASS, no report.
- ASan + UBSan with the zeroing allocator: all PASS, no report.
- `-ftrivial-auto-var-init=pattern` without the zeroing allocator, for code relying on
  uninitialised locals: all PASS.
- The real-world presets (below) walked under ASan: no report.

Valgrind's memcheck cannot run on this machine (glibc's `ld.so` is stripped and no debuginfo is
installed: "a function redirection which is mandatory ... cannot be set up"), and MSan needs
an instrumented C++ library, so uninitialised reads are covered by the fills only. No new
firmware bug was found in this round; the zeroing allocator now looks unneeded (it stays the
default, as a crutch that costs nothing).

## 5. Real-world presets

Community projects the owner put into `data/` (not in the repository; `tests/realworld.sh`
skips when they are absent):

| File | What it is |
| --- | --- |
| `Euclidean 1.2.eproj`, `Send LFO.eproj` | the web editor's projects: `schemaVersion` 3, `targetDevice` "mini", the controls as `tiles`, one placement per device (`layouts`: mini, mk2, keyboard), the Lua as the string `lua`, an empty `routerLua` |
| `Euclidean 1.2 mk2.epr` | an mk2 preset, version 3: 6 pages, 147 controls (faders, lists, pads, custom controls) |
| `Send LFO mk2.epr` | an mk2 preset, version 3, with no pages and no controls (the 21 tiles of the project are not in it) |

**What the mk1 firmware takes, and what the editor sends.** The firmware reads a preset JSON
(an .epr, version 2 or 3) and a separate Lua file; it does not read an .eproj. The owner
loaded "Euclidean 1.2" into the host build from app.electra.one (over Midi Through), and the
card shows what the editor sent (`/tmp/card/ctrlv2/`, slot 1):

- `p000.epr` is **byte for byte** `Euclidean 1.2 mk2.epr`: the editor sends the project's mk2
  layout as an mk2 preset, unchanged, to the mk1.
- `p000.lua` is the project's `lua` string with each character outside 7-bit ASCII replaced
  by "!" (five "§" in comments): the SysEx upload carries 7-bit bytes. Otherwise identical.

So no conversion of the controls is needed: with the mk2 preset at hand (the editor's download),
only the Lua has to come out of the project. `tools/eproj_extract.py` does that (`--ascii`
folds as the editor did; written to a card directly, UTF-8 is fine), and with `--epr` and
`--card` puts both into a slot. Converting the tiles themselves would be possible (for the
mk2 layout, slot = 6 + 72 * (page - 1) + 12 * row + column, bounds 20 + 167 * column,
28 + 90 * row, 146 x 56, control set row / 2 + 1, knob 6 * (row % 2) + column + 1), but it is
the editor's job and was not needed.

**Results** (`tests/realworld.sh`, with `--model mk1` and `--model mk2`; walked with
`tools/electra_walk.py --epr ... --lua ...`, also under ASan):

| Preset | Loads | Lua | Why |
| --- | --- | --- | --- |
| Euclidean 1.2 | yes, 6 pages, all controls drawn (lists, faders, pads, groups) | the main chunk stops at line 5171, then 8 errors from functions called later | `snapshots` (the Lua snapshots module, mk2) is nil; `transport.setTempo`, `ControlValue:getOverlay()` and `ControlValue:updateValue()` do not exist on the mk1. The large custom control of page 1 (painted by Lua) stays empty. |
| Send LFO | yes, no controls (the mk2 .epr has none) | `onReady` fails | `recallJson` (persisted Lua data, mk2) is nil; it never gets to `pipe.*` (data pipes, not in the mk1 firmware, LUA-API.md "Not implemented"). |

Both fail cleanly: Lua errors in the log, the firmware keeps running, no sanitizer report.
`--model mk2` changes nothing here: neither script asks for the model. These are mk2 parity
gaps of the mk1 firmware (PLAN.md §1), not bugs.

**Wanted next** (to cover what these two do not):

1. mk1-native presets from the editor (version 2), with Lua that uses only the mk1 API: the
   common case, which should run without errors.
2. Heavy SysEx: a synth editor with SysEx templates, checksums and patch requests
   (`"request"`, `"response"` rules with parsing), e.g. a Roland, Korg or Access preset.
3. Many devices on several ports and channels, with USB host and DIN routing.
4. Lua-heavy mk1 presets: `parameterMap.onChange`, `timer`, `transport` callbacks,
   `window`/`graphics`, formatters and functions on many controls.
5. Every control type: envelopes (ADSR, ADR, DX), XY pads, lists with overlays, 14-bit and
   NRPN, relative modes, 4-value vertical faders.
6. Presets near the RAM ceiling that are known to load, or known to be refused, on a unit (to
   settle the RAM model's factor).
7. Snapshots: a project with saved snapshots and banks.

## 6. The hi-res display (phase 9)

`--hires N` (PLAN.md §3.12): shadow canvases at N× fed from `RA8876::hostDrawHook` and a
per-glyph text hook, drawn with QPainter, plus `paintHiRes()` for the fader and the dial.

**The 1× picture does not change.** All eleven sims pass with `EXTRA_OPTIONS="--hires 2"` and
`"--hires 3"` (window mode included), `tests/hires.sim` matches the reference screenshots of
`screens.sim` with no tolerance while the hi-res display runs, and every walker screenshot of
the four compat presets is pixel-identical with and without `--hires` (97 of 97, at 2× after step 1 and at 3× after
step 2). One side effect: the heap figure of the RAM model
(`uptime`) is a few hundred bytes higher with `--hires` (130016 instead of 129760 on
stress-max at 3×). The model counts `malloc_usable_size`, and Qt's own allocations (not
counted) change glibc's layout, so the same firmware requests get slightly larger usable
sizes. The requests themselves are identical (compared with a trace of every counted
allocation).

**Cost.** The longest main-loop pass during page switches on stress-max (216 ADSRs, two of
three control sets dimmed): 25 ms without; 58 ms at 2× and 78 ms at 3× at first, 51 ms and 61 ms
with the fast path for the dim (a translucent fill when the tint is flat). The time goes to
drawing every operation twice; the timers keep their order, so nothing breaks, but MIDI waits
longer during a page switch with the hi-res display on.

**Against the web editor's SVG previews** (`tools/hires_compare.py`; `data/euclidean3.svg`,
Euclidean's page 3, at 2×):

- **The offset is 25 px, not 27.** The editor's 1024 × 565 canvas starts 25 px down our
  1024 × 600 screen, at the same x. Measured on features that don't depend on the fonts: the
  group outlines are at SVG y 13 and 177 and ours at 38 and 201; the fader track's bottom edge
  is at SVG 56 and ours at 81; the group outline's x is 14 in both. The track's top edge does
  not line up (ours is 9 px tall, the editor's 7), and that is where an estimate of 27 comes
  from. A search over the whole page (`--search`) agrees: 25 px, with a shift of -1 that comes
  from text. `--top` defaults to 25.
- **93.5% of the pixels are within 48** (the largest channel difference), with a mean
  difference of 10.8. Step 1 alone gives the same figure: the firmware's drawing rendered at N×
  is already the editor's look, and the `paintHiRes()` fader changes only the corners. What
  remains is the firmware's own metrics and state, which the hi-res display keeps on purpose:
  - the track is 9 px tall where the editor's is 7;
  - the firmware's medium face is Open Sans SemiCondensed at 550, laid out with its own
    advances, where the editor uses Open Sans 600 at the mk2's positions (LENGTH is about
    4 px narrower);
  - the two inactive control sets are dimmed (the editor dims none);
  - a pad is not drawn by the mk1. (MESSAGE and LOGIC, once read as mk2-only buttons, are
    Custom controls drawn by Lua; the editor's SVG shows only their placeholder,
    `docs/mk2-docs-gaps.md` §6.)

  Per control, the active set's faders and lists are within 12.8–20 (mean). The worst is the
  dimmed pad at 688,298, which the editor shows undimmed.

**What still comes from 1× pixels:** raw pixel writes and chroma-keyed or ROP copies from memory
without a shadow, block by block. Since 2026-11-22 the toolkit's icons and the list bitmaps
(colour expansions, plain copies) are scaled with Scale2x and then smoothly, their edges
anti-aliased; the smoothed corners of `fillSmoothRoundRect`/`drawSmoothRoundRect` are drawn
as one anti-aliased shape; Lua's `graphics.drawArc` as an arc; the small user face in Open
Sans like the medium and large ones. The SVG comparison is unchanged by it (Euclidean's page
1: 87.6% within 48, page 3: 92.7% at 2×, 93.0% at 3×): what differs there is state (the
dimmed control sets) and the faces' advances, not the drawing.

**Text.** Each glyph goes to the face it was cut from (makefont.py): Open Sans at the
firmware's pen positions and baseline, Liberation Sans for Arial and Helvetica, DejaVu Sans
Mono for Menlo. Only static Open Sans files are installed here (no SemiCondensed and no 550), so
it is SemiBold narrowed to 87.5% when drawn. Dimmed text is also slightly lighter at hi-res
than at 1×: the 1× opacity blend truncates in RGB565 (#4A1818 dims to #100400; at hi-res it
dims to #140606).

## 7. Firmware bugs found on the way

All in `docs/upstream-candidates.md`, with the series for upstream: B1-B9 and P1-P5, all fixed
but P2.
