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

## 4. Firmware bugs found on the way

All in `docs/upstream-candidates.md`: B1-B9 (B4, the snapshot directory on a
fresh card, fixed in this phase as `809f5ec`; B9, the USB host output, as
`ae1ca37`).
