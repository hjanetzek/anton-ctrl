# Hardware controllers on Anton: implementation plan

Status: plan (2026-12-15); Phase A done (branch `wip/viewpush`, §3). Goal (the owner): drive pad and encoder controllers (first the
Maschine JAM) from Anton directly, for development (fast feedback without zynthian or a device)
and for standalone use; and get controller feedback well under the ~100-250 ms it takes today.

Background:
- the view events (include/anton.h, API 16: `ANTON_VIEW_CHANGED` for every page);
- Step Seq's step pads (presets/README.md, "Step Seq's pads for a host");
- docs/surface-link.md (§7: "the emulator as a provider");
- drivenbymoss-rust `doc/HOST_PAGE_PLAN.md` (the host-page source, model 1.2, the JAM layout,
  `dbm_host_alsa.py --host-pages`), `doc/CONTROLLER_SIMULATORS.md` (the JAM simulator),
  `doc/BACKEND_PROTOCOL.md`, `doc/HOST_BRIDGE_GUIDE.md`;
- zynthian-ui `zyngine/ctrldev/dbm_zynthian/host_page.py` (zynthian's host-page provider),
  `zyngui/zynthian_control_grid_data.py` (the grid packing).

## 1. Where the latency comes from today

```
firmware script (setColor, a value)            ~0 ms
 -> libanton: value ring (3-10 ms) / view poll (10/s, any page since API 16: <=100 ms)
 -> zynthian engine (Python): re-reads the page view (throttled 0.1 s)
 -> zctrls -> host_page.py's report pass
 -> DBM core (tick ~30 ms) -> controller MIDI -> LEDs
```

Measured by electra-engine on API 15: the value event 3-10 ms after a press, the new colour in
`anton_page_view` 40-90 ms after, CHANGED 100-190 ms after. Two 100 ms stages (the library's
poll, zynthian's throttle) plus Python passes and the core's tick.

## 2. Options

| | What | Gain | Cost |
|---|---|---|---|
| A | push-based view events in libanton (dirty bits from the firmware's setters) | ~1-5 ms instead of <=100 ms, for zynthian too | small, firmware + library |
| B | an Anton host for DrivenByMoss in Python (`tools/anton_dbm.py`): libanton + the DBM Python binding (+ AntonWidget) | a controller on Anton without zynthian; the same library events as zynthian | medium |
| C | libdrivenbymoss linked into `build/anton` (C++) | the lowest latency (no rings), one binary for standalone use | large; duplicates B's mapping |
| - | zynthian's ctrldev modules under a shim | - | not recommended: they need zynthian's chain manager, zynsigman and grid module |

Order: A, then B, then C only if standalone use asks for it (B settles the mapping first).

## 3. Phase A: push-based view events (API 17)

**Status: done** (2026-12-15, branch `wip/viewpush`; "API next" in anton.h, numbered at the
merge). As built, differences from the plan below:
- The hook (`controlViewHook`, firmware Control.h; null on a unit) is called by the
  control setters with the control's preset (its context gives the slot) and page; a
  group has no preset pointer, so Lua's group setters call it (`luaGroup.cpp`), and the
  active value from Lua's `setActiveValueId` and `anton_set_active_value`/`step`
  (hostsurface.cpp). The host's side (hostsurface.cpp `hostSetViewMark`) maps the
  preset to its slot; the library `fetch_or`s a page bit, a structure bit, a "forced"
  bit (an active value on screen, which the hashes leave to the window).
- The "tick" is the library's between-passes hook on the firmware thread (1 kHz and
  more, right after the pass the setter ran in); there is no separate engine thread.
  The marks are swapped out (`exchange`) and the marked source's page views compared
  with the poll's stored hashes (one function for both, `viewSlot`): the hook reports
  only what really changed, the poll later finds nothing new (no duplicate), and the
  ordering is the poll's (CONTROLS_CHANGED, OVERLAY, PAGE_SWITCHED, then CHANGED).
- Coalescing per page (and per source for CONTROLS_CHANGED), `view_coalesce_ms`
  (anton_options, default 5; -1 none), trailing edge: a change inside the window is held
  (its hash kept, its mark set again) and reported at its end.
- Not in the plan, needed for the pad: `anton_set_value` ran its value function at the
  firmware's map pass (every 25 ms); it now brings the pass forward
  (`ParameterMap::passSoon`), so the pad's recolour runs at the next pass.
- On screen the current page's CHANGED may come twice (the hook's and the window's
  7E 62, up to 50 ms later): suppressing the window's would need the on-screen active
  values in the hashes; one re-read is harmless.

Measured (plain build): a script's `setColor` to the host's `anton_read_view` 0.0-0.3 ms
(background and on screen, any page); Step Seq's pad, `anton_set_value` to CHANGED for the
Steps page about 1 ms, both layouts (API 16: 15-120 ms); a script recolouring a page every
millisecond for 1 s: 188-198 CHANGED a second for it, the last state reported 0.5-3 ms after
the last recolour; a control-set switch (no hook) still from the poll, at most 100 ms.
Tests: `anton_test.py` `test_view_push`, `presets_test.py` `test_step_pads_pages`.

**The change.**
- `Control::setColour`, `setVariant`, `setVisible`, `setName`, the bounds and the input
  setters, and the group setters (firmware-mk1/apps/controller/src/Model) mark their preset
  context's page dirty: one bit per page (1-12, the detail page included) and a "structure" bit.
- This is a host-side hook: a function pointer the host installs (null on a unit), so the
  firmware stays as it is apart from the calls.
- The library's tick (1 kHz, the engine thread) swaps the bits out and pushes
  `ANTON_VIEW_CHANGED(page)`, or `CONTROLS_CHANGED` for the structure bit, coalesced per tick.
- Active value changes (`anton_set_active_value`, a script's) mark their page too.

**What stays.**
- The 10/s hash poll stays as the catch-all, for anything without a hook (SysEx paths, the
  window). It sends nothing when the hook already reported the same state.
- Ordering stays: PAGE_SWITCHED before CHANGED for a page, OVERLAY as now.

**Contract.** anton.h: CHANGED for a view change of any page within ~2 ms of the change
(the next tick), the poll as the fallback; API 17. zynthian drops its 0.1 s page-view throttle
for API >= 17 (or keeps a few ms of coalescing).

**Cost and risk.**
- **Threading:** the setters run in the firmware's pass, and the tick reads the bits; use atomics
  (`fetch_or` / `exchange`), no locks.
- **Floods:** a script that recolours every tick gives one CHANGED per page per ms. Coalesce to
  at most one per page every few ms (configurable; default 5 ms).

**Tests.**
- `anton_test.py`: CHANGED for a recolour on a non-current page within 10 ms (plain); the poll's
  fallback still catches a change made without a hook (e.g. by SysEx); no events when idle.
- `presets_test.py`: Step Seq's pad latency (press to CHANGED) under 20 ms.
- A flood check: a script recolouring at 1 kHz gives at most 200 CHANGED/s per page.

## 4. Phase B: `tools/anton_dbm.py`, an Anton host for DrivenByMoss

**The idea.** DrivenByMoss already has everything on the controller side:
- the host-page source (`HostSource`, `Msg` block 0x0C, `Cmd` block 0x8C);
- model 1.2 (up to 8x8, control sets, sections, `Shown`);
- the JAM's layout for host pages;
- the Python binding and reference host (`dbm_host`, `SimHostPages`);
- desktop simulators of the JAM and others (`support/controller_simulator`), so no hardware is
  needed.

Anton needs to be a host-page provider, as zynthian's `host_page.py` is, fed from libanton
instead of zctrls.

**Structure** (one Python process):
- **libanton:** `zynlibs/anton/anton.py`. A runtime, one or more sources loaded (`--load`), JACK
  MIDI out as `build/anton` has it.
- **The DBM core:** the Python binding (`bindings/python/drivenbymoss`). One App with the
  controller(s) by name (`--controller jam`), its ALSA ports by PID-unique names (as
  HOST_PAGE_PLAN.md §8). The core does the controller's MIDI.
- **The provider** (`anton_dbm/host_page.py`, modelled on dbm_host's `SimHostPages` and
  zynthian's `host_page.py`):
  - **pages:** `anton_pages` (detail pages out of the list);
  - **cells:** `anton_page_view`: type, name, colour, value text, list items, a pad's mode;
  - **the host owns the selection** (HOST_PAGE_PLAN §D): the source's current page, control set
    and selected control, from the page view (`row`, `selectedControlId`) and PAGE_SWITCHED;
  - **a detail page:** shown as the page while the overlay is open (OVERLAY), BACK closes it
    (`anton_detail_close`).
  - **Events:** values from the value ring (`collect_fast`), view events from the view ring (a
    full pass for that page), CONTROLS_CHANGED as a full rebuild.
  - **Commands:**
    - `turn`: `anton_turn_pot` on the knob, or `anton_step_value` for a cell without one;
    - `press`: `anton_set_value(id, 1)` / `0` for pads, so the down and up the step pads time
      come straight through; `anton_switch_control` for a push;
    - `select_page` / `row` / `set`: the source's page and control set (`anton_page_select`,
      the set);
    - `reset`: the default value.
- **The screen** (optional, `--window`): AntonWidget (PySide6) on the same runtime, so the
  Anton screen and the controller show the same source; without it, headless.

**The grid packing** (the decision in §7):
- **mk2:** pages are 6x6; on the JAM they're 6 of 8 columns, the layout HOST_PAGE_PLAN §5 has.
- **Mini:** pages are 4x2. To use the 8x8, pack them: e.g. 4 Mini pages a host page (2 x 2 Mini
  pages = 8 columns x 4 rows), or 8 (the owner's "8 pages of a Mini step sequencer at once").
  That's what zynthian-ui's Grid does for zynthian's pages (`grid_pages`).

**Tests** (in CI, no hardware):
- a Python test that runs the provider against the DBM core in process with a simulated JAM
  (the core's MIDI out captured, input injected), Step Seq loaded:
  - a pad press toggles the step and the pad LED's colour changes within one core tick plus
    phase A's latency;
  - a hold opens the detail (the page shows the detail's cells), BACK closes it;
  - encoders turn the selected row;
  - the Mini's packing shows 8 step pads a row.
- CI needs the DBM library: build drivenbymoss-rust in a job of its own (cargo, cached), or use
  a released .so (nura-builds / arch-builds package `drivenbymoss` if there is one). An
  optional job until that's settled.

**Latency budget** (B on top of A): setter -> CHANGED ~2 ms; the provider reads the page view
(~0.2 ms) and reports; the core's tick (configurable; HOST_TICK flag) -> MIDI. Target: under
20 ms press-to-LED.

## 5. Phase C: libdrivenbymoss in `build/anton` (only if wanted)

- The C++ backend (`host/dbm/`, optional in CMake: `-DANTON_DBM=ON`, found by pkg-config): the
  same provider as B, reading the firmware's objects directly (no rings); the core ticked by
  Anton's loop (`DBM_FLAG_HOST_TICK`).
- Standalone: `build/anton --controller jam --load preset.eproj`, Anton's screen plus a JAM
  on a desktop or a small box.
- Only after B: B's mapping, tests and decisions port 1:1; B's tests run against C as well (the
  same scenarios over the control port).

## 6. Licences

- anton-ctrl is GPL-3; drivenbymoss-rust is LGPL-3 (from DrivenByMoss). Using it from a GPL-3
  program, as a library (B: the Python binding loads the .so; C: linked), is fine.
- The step-pad presets and the provider are the owner's own work: GPL-3.

## 7. Decisions for the owner

1. **The grid packing:** move the packing (Anton pages, and Mini pages packed into an 8x8 grid)
   out of zynthian-ui into a shared module (e.g. in anton-ctrl's `zynlibs/anton`, which zynthian
   already copies), so zynthian's Grid and `anton_dbm.py` pack the same way? Or a separate copy
   in anton_dbm first? Recommended: shared, as Anton's own layer (Anton page views -> grid
   cells), with zynthian's chain grid keeping its own.
2. **Phase A next?** Recommended: yes, right after the release of API 16; it's small and zynthian
   profits at once.
3. **Where B lives:** in anton-ctrl (`tools/anton_dbm/`), using the DBM Python binding as an
   external dependency? Or in drivenbymoss-rust as a second reference host (`dbm_host` for
   Anton)? Recommended: anton-ctrl, since it is Anton's provider; DBM stays generic.
4. **The first controller:** the JAM (the owner's), then a Launchpad (an 8x8 without encoders:
   the step pads alone).

## 8. Open questions

- The DBM core's own tick (~30 ms) bounds LED latency in B. Can the host trigger a flush on
  demand (an "update now" after a report)? To check in drivenbymoss-rust's `app.rs`.
- How the JAM shows a detail page: the page as it is (cells), or a dedicated layout (8 knobs on
  the strips)? Model 1.2's control sets probably suffice.
- Mini packing with several sources (8 Mini pages from different sources, zynthian's case) vs
  one source's pages: B starts with one source.

## 9. Phases and order

| Phase | Content | Who | Depends on |
|---|---|---|---|
| A | push-based view events, API 17 (done, `wip/viewpush`) | anton-ctrl agent | API 16 released |
| A' | zynthian drops its throttle for API >= 17 | electra-engine | A |
| B1 | provider + DBM core in process, the JAM simulator, mk2 pages | anton-ctrl agent | decision 1, 3 |
| B2 | Mini packing, the detail page, Step Seq's pads | anton-ctrl agent | B1 |
| B3 | CI job with the DBM library | anton-ctrl / anton-zynthian | B1 |
| C | C++ backend in build/anton | later | B2, the owner's call |
