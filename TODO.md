# TODO

Open items. Details live in the linked docs; this file is the list.

**Direction (2026-11-21):** the target is **mk2 behaviour, on Linux**. The community
presets are all mk2 by now.
- **mk1 fidelity is a non-goal:** mk2 semantics may replace mk1 ones without a flag.
- **No Teensy/ARM build:** not needed.
- **Upstream patches:** nice to have only.

## Rename to Anton (`docs/rename-plan.md`)

- [x] R0: the name check (trademark registers, the GitHub name), confirmed by the owner 2026-12-06.
- [x] R1-R3 (2026-12-06, branch `rename`, firmware `electra-host-rename`): files, identifiers,
      `anton_` C API (API 8), `libanton.so.1`, `AntonWidget`, `ANTON_*` envs, docs; `ANTON_HOST`
      in the fork; the splash shows "Anton" instead of the E1 mark; `tools/rename_gate.py`
      passes; the layout rules' new hash in the plan (§4).
- [x] At the merge: the branch `anton-host` in the hub (2026-12-06); `electra-host` deleted.
- [x] `firmware-mk1/` as a subtree with its full history (2026-12-06, merge `d2b553e`): no
      submodule, no hub workflow; `tools/worktree.sh` a plain worktree helper; upstream as the
      remote `electraone` (`git subtree pull --prefix=firmware-mk1 electraone master`).
- [x] R2b: open fonts for the host build: the 1× faces from Liberation Sans, DejaVu Sans Mono
      and Open Sans (`makefont.py --open` -> `FontsOpen.inc`, `-DOPEN_FONTS`, default ON), with
      the unit's cells, baselines and advances; the 1× references regenerated (glyph pixels
      only; the hi-res render, which places glyphs by the 1× layout, is identical).
- [x] R4 (zynthian-ui, 2026-12-06: libanton and AntonWidget from the anton-ctrl package, engine `zynthian_engine_anton` (code AT), `GridModel`, `zyngine/anton_layout.py`; the Qt internals follow on the theme session's branch).
- [ ] R5 (the directory `anton-ctrl`) later; R6 (publication) done: github.com/hjanetzek/anton-ctrl.

## mk2 Lua API (`docs/mk2-lua-gaps.md`)

- [x] Lookups as the mk2 reference has them: `controls.get`, `groups.get`, `devices.get`,
      `overlays.get` (and `Control()` … ) raise for what the preset lacks, as they did;
      `pages.get` now gives a stand-in page (id 0) for an undeclared page in range;
      `preset.getControl/getGroup/getPage/getDevice/getOverlay` answer nil (new). Send LFO's
      `onReady` was not blocked by `controls.get` but by an empty preset: it is a Mini
      project, its mk2 download has no controls. With `tools/eproj_convert.py` it runs with
      no Lua error.
- [x] Data pipes (`pipe.acquire/send/release/subscribe/unsubscribe`), real: inferred from
      Send LFO and Euclidean (`docs/mk2-lua-gaps.md`, "Data pipes"). Addressed by the
      sender's preset slot and a name; queued (64 per subscription), the functions run from
      the 1 ms scheduler task. A pinned preset runs in this process, a context of its own
      (`--pin SLOT`, per-preset contexts S2): Send LFO pinned in slot 2 modulates Euclidean
      on screen and follows the clock (`tests/realworld.sh`); `tests/pipes.sim`,
      `tests/pipes.sh`, `tests/contexts.sim`.
- [x] The mk2's lifecycle (`docs/pinning-performance-plan.md` P2, `docs/mk2-docs-gaps.md`
      A1/A2): presets left are suspended and resumed as they were (`onEnter` only, no
      `onExit` on a switch), at most `--max-suspended` (default 4), the least recently shown
      evicted with `onExit` (`tests/lifecycle.sim`). A3 (transport callbacks without
      `transport.enable()`) stays as it is, deliberately.
- [ ] The display's string and bitmap pools are reset only while one preset is in memory;
      with suspended and pinned presets they only grow until an eviction leaves one. Reset
      per context (owner-tagged entries) if a long session runs out.
- [x] **Performance mode** (`docs/pinning-performance-plan.md` P3-P5): P3 done - the
      performance file per slot (`ctrlv2/pNNN.prf`), `01 11` (checked, NACK when not a
      performance), `02 11`, `05 11` (ours), Transfer type `performance`, read again on a
      change and by `08 08` (`tests/performance-file.sim`, `tests/alsa.sh`). P4 done: the
      page with simple references, Toggle Performance (`togglePerformance`, the control
      port's `performance`), the orange bar (`tests/performance.sim`). P5 done: macros
      (setValue, modulate, dataPipe; `tests/performance-macro.sim`). Open: the swipe and
      the PERFORMANCE button (P6, done), Remote Knobs on the page, checking the macro
      arithmetic against a unit.
- [x] Swipes and the mk2's menus (`docs/pinning-performance-plan.md` P6): swipes down
      (left preset menu, centre performance, right main menu) and up (page selection), the
      main menu, the mk2's preset menu, PERFORMANCE in the page selection, key P in the
      window. Open: the mk2's bottom menu of page buttons (a swipe up opens the page
      selection instead); DEVICES, CAPTURES, ROUTER and SETTINGS windows (dimmed).
- [x] Pinned presets, the rest: the mk2's pinning UI (`docs/pinning-performance-plan.md`
      P1): PIN PRESET in the page selection and the preset menu, the icon in the preset
      selection, `isPinned` in `02 04`/`02 08`, an upload ending the pin, `togglePinPreset`
      (`tests/pinning.sim`). The MIDI, the clock and pipes came with S2 (in process).
- [x] **A clean preset switch for sequencers.** On a switch the firmware runs `onLeave`/
      `onExit`, then drops everything: `midi_resetPending()` discards what `midi.at` still
      holds, so a note-off queued for a sounding note (Euclidean schedules its gate ends that
      way) is lost and the synth hangs; `transport_reset()` disarms a running internal clock
      without sending `Stop`. Fix: on teardown send the pending note-offs at once (drop the
      rest), and send `Stop` to the clock outputs if the clock was running. Done, also on a
      Lua reload and a refused load (firmware `7906dc7`): `tests/clean-switch.sim`;
      realworld.sh switches Euclidean away mid-note (it also ends its notes in `onExit`
      itself, so there it passed before too).
- [x] Cartesian switched away mid-note can leave a note hanging (fixed by S2's safety net:
      a context's end sends note-offs for the notes its script left sounding; realworld.sh
      now switches Cartesian away mid-note too) (realworld.sh after the tap
      test, `--model mk1`: note 48 on channel 1, its off 30 ms after the switch). It ends notes
      with `schedule.after()`, which a switch drops, and its `onExit` `silence()` misses that
      one (muted sequencer, ratchet hit?). The preset's, not `midi.at`'s; look at it with the
      E runtime, or give a teardown a way to run pending note-off callbacks.
- [ ] ~~**MIDI and clock for pinned instances**~~ dropped 2026-11-23: the direction is a
      sequencer runtime, docs/architecture.md option E.
- [ ] **Per-preset contexts, with pipes on top (the direction since 2026-11-23):** S0, S1,
      S2 done (status in the doc); S4 open.
      `docs/per-preset-contexts.md` steps S0 (the context pointer in the Lua state's extra
      space; the globals `L`, `luaDelegate`, `luaPreset` gone), S1 (contexts as objects, one
      at a time), S2 (background contexts in one process: MIDI fan-out, pipes across
      contexts, `--pin`/`pinned.cpp`/the peer link removed), S4 (mk2-style pinning UI and
      SysEx). The sequencer runtime (option E) and the process-per-pinned-preset approach
      are dropped.
- [ ] (Covered by the per-preset contexts item above: S0 is this refactor.)
- [ ] Data pipes against a real mk2: a preset hearing its own pipes, the limits (16 pipes, 32
      subscriptions, 64 queued, 31-character names), what `send`/`release` answer.
- [ ] Overlay `setItem`, `removeItem`, `clear`.
- [x] Drop the leftover mk1-only gates: the shims never had any; `--model` now defaults to
      mk2 and `--model mk1` only changes what is reported (info reply, `controller.getModel`).
- [x] `tools/lua_api_check.py` knows the shims (luaMk2.cpp's modules, the stubs, the lazy
      globals) and checks constants in capitals; result in `docs/mk2-lua-gaps.md`. It found
      `ALL_INTERFACES`, `CLICK`, `DOUBLECLICK` (added) and the `EVENT_*` constants of control
      events (next item).
- [x] Control "events" in the preset format: touch begin/end (knob touch, additive), switch
      press/release (screen touch, taking it over), toggle mode, lua/message/command actions,
      the `EVENT_*` constants (`tests/events.sim`). Euclidean's and Cartesian's tap tempo work
      (`tests/realworld.sh`); `lua_api_check.py` finds nothing missing in either.
- [ ] Control events: the `EVENT_*` numbers are this firmware's guesses (the reference names
      them without values); commands other than switchPage, openDetail, loadSnapshot.
- [ ] The remaining mk2 API from the online reference (`docs.electra.one/developers/luaext.html`)
      that no preset has needed yet: `controls.create/remove`, `Control:update/toTable`,
      the device definitions API, `patch.match/apply/extract/render`, `parameterMap.map/
      transaction/setFunction`, `midi.setSysexHeaders`, Value focus (`getActiveValueId` …).
      Run `lua_api_check.py` over every new preset first.
- [ ] Clock and `midi.at` timing: 1 ms resolution plus the main-loop pass. Measure jitter,
      and consider a dedicated timing path if it matters musically.
- [ ] Check the undocumented assumptions in `docs/mk2-lua-gaps.md` (transport arming,
      snapshot numbering, the persist file shape) against real mk2 behaviour whenever a unit
      or documentation turns up.

## mk2 as the device (not only Lua)

- [x] `--model mk2` by default: the info reply carries `"model":"mk2","modelNum":2`.
- [ ] What else an mk2 reports (version, hardware revision, serial format): unknown without a
      unit or its documentation; the reply keeps the mk1 firmware's `versionText` v5.0.6,
      `hwRevision` 2.00 and serial, which the web editor accepts.
- [x] ~~mk2-only control types and buttons that the mk1 firmware doesn't draw (Euclidean's
      MESSAGE and LOGIC buttons in the editor's SVG).~~ Not a gap: MESSAGE (id 19) and LOGIC
      (id 270) are Custom controls drawn by Lua; the editor's SVG shows only a placeholder
      (`docs/mk2-docs-gaps.md` §6).
- [x] A device's `"interfaces"` (mk2 presets: Cartesian's SEQ OUT `["midiUsbDev"]`, not in
      the v4.0 preset format) parsed and honoured: its messages go out on those interfaces
      only (`docs/mk2-docs-gaps.md` A4; `tests/interfaces.sim`).
- [ ] mk2 SysEx parts the mk1 firmware NACKs (`firmware-mk1/SYSEX-API.md`, PLAN.md §1):
      captures, the Lua debugger, device overrides, persisted Lua data files,
      snapshot bank names, pinned presets, the parameter map dump, and the file API
      locations `slots/modules/presets/updates/assets`. Prioritise by what the web editor
      and electraone-cli use.
- [ ] Euclidean page 1: our bottom row (tempo, loop, humanize, …) is dimmed and the device's
      isn't (control set or page state?), `data/euclidean1.png` vs
      `tests/build/realworld`.
- [x] Mini presets (800×480, `targetDevice` "mini"): loaded as Mini presets (the Mini's pots,
      its 4 x 2 grid in the page view, the context buttons, knob pushes; docs/mini-plan.md,
      `tests/mini.sim`, `tests/anton_test.py` test_mini). Open: MENU and CONTEXT, a SysEx for
      the push, a Mini `.epr` from the editor (unscaled), `setSlot` in Mini numbers, a
      letterboxed rendering on Anton's own screen; zynthian's side (docs/mini-plan.md).

## Loading presets

- [x] `--load FILE [--slot N] [--lua FILE]` at start-up, repeatable (`.epr` with its `.lua`,
      or `.eproj`), checked before booting; the last one is the active slot
      (`tools/load_preset.py`, `tests/load.sim`).
- [x] Control-port `load FILE [SLOT]`: written, checked and switched to, with no MIDI upload.
- [x] `.eproj` → `.epr` converter (`tools/eproj_convert.py`): the mk2 layout placed as the
      editor does (0 differences for Euclidean and Cartesian), a Mini project scaled onto the
      mk2 screen.
- [x] The older project format (`schemaVersion` 2, no layouts: DrivenByMoss): tiles placed
      by their own `slotId` on the mk2 grid, with their stored controlSetId/inputs where their
      bounds agree with the slot (3 of 182 are stale), labels as groups; the mk2's `"relative"`
      message type read as the firmware's `relcc`. Loads with no Lua error; its knobs send
      relative CCs on channel 16 (`tests/realworld.sh`).
- [ ] DrivenByMoss with Bitwig: the DAW's side (names, values and labels over MIDI, SysEx
      and its `sgt()` Lua) is untested without the DAW.
- [x] Mini projects placed natively for hosts (docs/mini-plan.md): `targetDevice` "mini" kept,
      the Mini's pots (explicit ones kept, 1-4 upper row, 5-8 lower, 9-12 the context
      buttons), vspan, the older format's Mini projects (Mixed Controls' `tagetDevice`),
      `--layout auto|mk2|mini` (converters, `--load`, control port `load`,
      `anton_source_layout`); the page view in the Mini's 4 x 2 grid with its context buttons;
      the hardware knobs mapped (upper row knobs 1-4, lower 7-10, buttons 5, 6, 11, 12, which
      only switch).
- [x] Mini layouts of the shipped presets (Step Seq, Euclid Drums, Basic LFO, Dual LFO,
      Envelope, Steps, Random; presets/README.md "The Mini layouts"): 4 x 2 pages, knob pushes
      (a step on or off, a voice muted, a toggle), context buttons (Random, Clear, Mute,
      Trigger, Prev, Next), the Lua's ids per layout; their page views recorded
      (`tests/fixtures/presets-pages`, the mk2's unchanged), Mini screens.
- [x] A control's empty `"inputs": []` made `Preset::parseInputs` read bogus inputs from the
      `]` (9 inputs on pot 1 in a test): fixed (`emptyArray`), anton_test `test_empty_inputs`.
- [x] Step Seq's Transpose showed "%": `fmtSemitones` ("+7 st").
- [ ] Mini presets on Anton's own screen: still the scaled placement (the mk2 grid's fonts
      and spacing); MENU and CONTEXT have no counterpart; zynthian: a native 4 x 2 Grid per
      Mini source, its knobs and context buttons, tiling Mini pages on 8 x 8 controllers
      (docs/mini-plan.md "What zynthian needs").
- [x] An upload that is not whole JSON (`01 01` or a staged commit) is refused with a NACK
      and logged ("not valid JSON"); the slot keeps what it had (`tests/upload.sim`,
      `tests/alsa.sh` with electraone-cli).
- [ ] A preset that is JSON but not a preset the firmware can read is still stored and then
      fails to load ("preset could not be loaded"): check more than the syntax (version,
      the arrays) before storing?
- [x] After a control-port `load` the preset selection window showed the slot's old name:
      a loaded preset now sets its slot's name (B16; `gallery-window-presets`).

## Hi-res display (phase 9, `PLAN.md` §3.12)

- [x] Hi-res widgets: the smoothed corners and outlines of `LookAndFeel`
      (`fillSmoothRoundRect`, `drawSmoothRoundRect`: pads in every variant, the checkbox
      and its handle, value boxes, text boxes, list buttons, list bars and the tracks drawn
      with `FaderRun`) are drawn once, anti-aliased, at N× instead of their 1× trick of
      two or three blended round rectangles; the rest (bar buttons, the windows' tiles,
      bottom and status bar, groups, list items and details) was already drawn natively
      from the chip's shapes. Layout, state and touch
      stay the firmware's: nothing is laid out twice.
- [ ] Per-widget `paintHiRes()` beyond the fader where the editor's look differs in
      metrics, not only in drawing (pad box y 3/h 49 in the editor, group label weight
      700); the SVG comparison is unchanged (Euclidean 2: 87.6%, 3: 92.7–93.0%), its
      remainder being the dimmed control sets and the faces' advances.
- [x] Icons and bitmaps: colour expansions (list bitmaps, icons) and plain copies from
      memory without a shadow are scaled with Scale2x and then smoothly, edges
      anti-aliased; chroma-keyed and ROP copies stay pixel-exact.
- [x] Lua `graphics.*` custom controls at hi-res: Euclidean's and Cartesian's grids and
      buttons checked at 2× and 3× (fine); `drawArc` is now drawn as an arc.
- [x] The fader's detail view drew the small fader at N× (`FaderDetailControl` inherited the
      fader's `paintHiRes()`); found with the Qt window's grab (`tests/window.sim`).
- [ ] The huge face (Helvetica on the unit) is still Liberation Sans at N×, beside Open
      Sans names; the small face's labels are a little loose (Helvetica's advances).
- [x] Page switches with `--hires 3` took about 61 ms: now 4.0–4.2 ms (R1 render thread,
      R2 emulation fixes; 1× is 3.4–3.7 ms).
- [x] `wscreenshot` captures the 1× window: it grabs the Qt window as shown, hi-res
      included (Q2; the SDL window is gone).
- [x] `tests/hires.sim` skips on a build without Qt (`tests/run.sh`: SKIP, and exit 77
      when every script was skipped).
- [ ] The real Open Sans SemiCondensed face (only static faces are installed).

## Widget gallery (`tools/make_gallery.py`, `tests/gallery.sim`)

Found while checking the gallery's screenshots (1×, 2×, 3×); for the hi-res widget batch.
Fixed already: a pad's `"defaultValue": "on"` came up off, a list without an overlay
crashed the preset, a touch below a short list detail read past its items, a button press
that closed a window could reach the window beneath (`docs/upstream-candidates.md` B11–B14).

- [x] Fader `valueOnly` (unipolar and bipolar): the value alone, centred on the track's
      row (C2).
- [x] List `thin`: a thin track with the active item's share; `baseline`: a rule under the
      value (C2).
- [x] A fader's value inside the bar takes the largest face up to the control's whose
      digits fit the bar (huge → large) (C2).
- [x] A group label is cut to its box with a marker (B15).
- [x] A valueOnly `textBox` with no text shows its name where the lone dash was (C2). What
      the mk2 itself draws there is unknown.
- [ ] Not drawable or not covered: value focus (`getActiveValueId`/`setActiveValueId` are
      not implemented: the knob-touch highlight and an envelope's active handle stand in),
      list icons from the mk2's icon set
      (only base64 48×18 bitmaps exist on the mk1), the snapshot bank window. (MESSAGE and
      LOGIC are Custom controls, drawn by Lua.)
- [x] Hi-res: `graphics.drawArc` is drawn as an arc (`HiResGraphics::strokeArc`).
- [x] Hi-res: the SMALL user face is Open Sans too (at its normal width, to fill the
      firmware's advances); the system faces (status bar, menus) stay Arial Bold.
- [ ] A DX7 envelope with all rates at 127 is a single 1/5-wide block (rates count down:
      zero-length segments); correct, but it reads as broken.

## Decoupling rendering from processing (`docs/qt-frontend-plan.md` §6a)

- [x] **R1: hi-res replay on a render thread** (`host/hires/hires.cpp`). The firmware
      thread records each operation (with what it needs of the 1× memory copied at that
      moment) and a render thread replays them; publishing and `screenshot … hires` are
      commands in the same queue (the screenshot waits for its turn). Longest main-loop pass
      on a stress-max page switch: 25–29 ms at 1×, 24–27 ms at 2×, 27–28 ms at 3× (before:
      45–52 and 64–71 ms). The walker's 1× and hi-res screenshots are pixel-identical to
      before at 2× and 3× (340 + 340). `-DSANITIZE_THREAD=ON`: no report in our code (Qt and
      D-Bus suppressed, `tests/tsan.supp`); it found `quitRequested` unsynchronised
      (now atomic).
- [ ] R1 follow-ups: a `screenshot … hires` right after a page switch answers in 40–50 ms at
      2× and 90–100 ms at 3× (the render thread catching up plus writing the PNG); the
      render lag alone is not measured yet. A fast series of switches is drawn late, never
      skipped: if that matters, coalesce whole frames (a frame that starts by filling the
      whole canvas makes everything queued before it moot) rather than the resync from 1×,
      which only triggers at 400,000 queued commands.
- [x] **R2: profile a 1× page switch** (perf, `-DPROFILE=ON`, README "Profiling"). The
      firmware's own logic was a few per cent; the time was our RA8876 emulation: 34% the
      envelopes' fills and 22% full-screen BTE copies done pixel by pixel. The fills were our
      bug: the library adds the active window's position in `uint16_t`, so the firmware's
      -1 is the pixel left of the window; we added in `int` and got x = 66390, a triangle
      corner far to the right that `fillTriangle` walked to and that filled flat envelopes
      (all values 0, the stress presets) with their colour. Fixed: every coordinate as the
      chip gets it (`uint16_t` sum, 13-bit registers), Bresenham walked a row at a time
      (`bresenhamRuns`, the same pixels), BTE copies and fills row by row on the memory.
      Longest main-loop pass on a stress-max page switch: 25–29 ms → about 3 ms. R3 and R4
      are not needed for speed now.
- [ ] What is left in the profile is idle polling: `clock_gettime` from `millis()`/`micros()`
      in the idle loop and in `Stream::findUntil` (a call per character while a preset is
      parsed). CPU, not latency.
- [ ] **R3 (if R2 says so): a chip thread** for the 1× RA8876 emulation, with read
      barriers on `readRAM*`, `readRamBulk` and any BTE that reads memory the queue
      hasn't finished; status polling (`waitForStatus`) as the natural sync point, as on
      the real chip.
- [ ] **R4 (if R2 says so): an mk2-style display thread** for the firmware's own painting
      (`RepaintManager` → `paint()`, Lua paint callbacks) under a model and Lua lock, with
      frame skipping (mk2: skip if the lock isn't free within 20 ms). A firmware change to
      the core's threading.
- [x] **R5: MIDI not held back by a repaint.** A page switch is one cooperative task pass
      (`repaintGraphics`, about 3.5 ms on stress-max). Timer callbacks used to run only
      between passes, so MIDI in, routing, knob CCs, the USB output, and the mk2 transport
      clock and `midi.at` waited up to that long. Measured with `tests/timing.sh`
      (`tests/tools/seqtiming.c` stamps each ALSA event as it arrives; stress-max, 10 s
      each; switches by SysEx 09 0A on CTRL):

      | | before | after |
      | --- | --- | --- |
      | internal clock, 120 BPM to MIDI 1, max deviation from the grid: no switches | 0.77 ms | 0.17 ms |
      | the same, a page switch every 40 ms / 10 ms | 1.66 / 1.98 ms | 0.57 / 0.62 ms |
      | CC Port 1 → router → MIDI 1, p99 (max): no switches | 0.52 (0.54) ms | 0.49 (0.87) ms |
      | the same, a switch every 40 ms / 10 ms | 1.88 (2.72) / 2.27 (2.98) ms | 0.72 (0.93) / 0.76 (1.07) ms |
      | Euclidean 1.2 (data/, `midi.at` lookahead) notes on MIDI 1, max off the 126 ms grid: none / 40 / 10 ms | 3.7 / 1.2 / 2.7 ms | 0.38 / 0.43 / 0.80 ms |

      `tests/timing.sh` checks clock jitter ≤ 1 ms and CC p99 ≤ 1.5 ms during switches
      (ASan: 4 / 5 ms; TSan is too slow for any bound, no race reports).
  - [x] **R5a: interrupt-like timers.** `hostPreemptPoint()` (host/bsp/hostcore.cpp),
        called at the start of every host RA8876 operation (`RA8876::hook`, bulk memory
        writes), runs the due timers, checked at most every 50 µs; not the spinner (255,
        it paints). The firmware sees it as `System::displayBusy()`. The host's USB/DIN
        output is a 250 µs timer of its own (`hostAddTimer`, `midiPollOutput`; the USB
        device's partial packet still at most every 1 ms). The transport clock's pulses and
        `midi.at` moved to `timerMidiClock` (250 µs, `runMidiClock`): no Lua there; the
        clock counts the `onClock` callbacks it owes and `transport_run` (the 1 ms task)
        runs them in order with start/stop/continue; `midi.at` now keeps the bytes the send
        function would send (`MidiOutput::hold`, arguments checked at call time) and
        `midi_sendDue` sends them with `MidiOutput::sendNow` (never the outgoing queue; a
        full DIN line keeps the rest for the next tick). Audit: `readMidi` (router, L2,
        status-bar flags, LinkInbox) touches nothing a paint changes; SysEx is the
        exception (below); no callback enters Lua. Also found: a SysEx packet that
        completes no message ended the tick's USB reads, so the 3-packet page-switch
        command held back what followed it by 1–1.5 ms; up to 16 such packets a tick now
        (`MidiBase::pending`, `usb_midi_available`).
  - [x] **R5b: drop the "no MIDI reads during repaint" rule.** `System::repaintActive`
        protected the SysEx pool: it is in the display's memory, written through the
        display's registers (`VideoRam::writeRamData` switches the memory mode and cursor
        the drawing has set up), and a CTRL SysEx may also start an upload or write a
        file. Nothing else read it (the link app's refuse/defer paths in
        `SysexHandler`/`SysexHandlerCtrl` were the same rule). Now `readMidi` reads
        everything always; a SysEx chunk arriving while `System::displayBusy()` (a repaint
        pass, or the timers preempting a display operation) is kept in main memory
        (`SysexCallbacks.cpp`, 16 KB) and handed to the handlers on the next tick with the
        display free; reads pause while less than 4 KB is free, so nothing is lost. The
        handlers' refusal/deferral code is gone; `repaintActive` stays as part of
        `displayBusy()`.
  - [ ] Open: notes a script sends from a Lua callback (`transport.onClock`, a `timer`)
        still wait for the pass; only `midi.at` lookahead (as Euclidean does) is on time.
        The status-bar activity flags set by the interrupt during a status-bar paint can
        be cleared by it (a missed blink, as on the unit). The non-drawing part of a page
        switch (`MainWindow::displayPage`, building the page) has no preemption point; no
        gap over 0.7 ms between two timer runs was seen during switches on stress-max.

## High-resolution timing and modulation (for embedding in another application)

Goal: modulation presets (LFOs, envelopes, Send LFO-style scripts, data pipes) can produce
high-resolution output when this project is embedded in a host application. Fine in time
(well below 1 ms, high PPQN) and in value (beyond 7 bits), not limited by MIDI or by the
1 ms Lua tick. Today (after R5): a 250 µs clock timer, preemption every 50 µs, jitter
about 0.17 ms idle and 0.6 ms during page switches. So 96 PPQN is safe at 120 BPM, 192
works when idle, and beyond about 384 PPQN the timer itself is too coarse. Lua
callbacks run from the 1 ms task and wait for the end of a paint.

- [ ] **R6: a finer clock.** The clock timer at 100 µs (or finer) and preemption every
      25 µs. Measure CPU and jitter. Target: 384 PPQN within 10% of a tick at 120 BPM,
      also during page switches (`tests/timing.sh` with a PPQN parameter).
- [ ] **High-rate modulation without Lua in the hot path.** Step 1 done
      (docs/modulation.md); the next steps below.
  - [x] **Step 1, a native engine:** the `modulation` Lua module (an Anton extension,
        LUA-API.md "Anton extensions"): LFOs (sine, triangle, saw, ramp, square with width,
        random, smooth random, a table of up to 256 points), envelopes (AD/ADSR, by Lua or by
        notes) and step sequences (glide), rate in Hz or synced to the transport follower's
        position (phase-locked across tempo changes), sampled at 1 kHz from the MIDI clock's
        interrupt with the phase computed from the time. Targets: a pipe (every sample to the
        lanes), a preset parameter's MIDI out (as `parameterMap.modulate`, only on change, at
        most 200/s on the host, 100/s on the unit by default) and a Lua function at a low rate.
        Per context, torn down with it; not in the state (the script makes them at its load).
        The host's timer interrupts now preempt Lua (the count hook, the collector, the lexer),
        as on the unit. Measured (`tests/modulation_bench.py`): a Lua LFO 100 samples/s with
        gaps up to 92 ms during another preset's load (Send LFO 50/s, 101 ms); the engine
        1000/s on the lane, 200/s on the CC, gaps up to 8 ms during loads (CARTESIAN's C++
        parse and teardown).
        Lua-defined shapes: a table (`table=`, interpolated), no per-sample Lua.
  - [x] **Shipped modulation presets** (2026-12-13; presets/README.md): `presets/Automation`
        Basic LFO, Dual LFO, Envelope, Steps, Random, one page each with a live scope (a Lua
        widget), an optional MIDI CC output, "Needs Anton" on a unit; installed to
        `share/anton/presets`; made by `tools/make_presets.py` from `tools/presets/*.lua`. The
        engine declares a pipe target's range (anton_lanes `declared`, the lane's range from
        the start); an envelope's velocity amount; glide for the random shape.
        `tests/presets_test.py` (CI arch, `--jack`), `tests/presets.sim` (the screens).
        Open: a legato mode for the envelope (the engine retriggers on every note); the scope
        is dimmed on the unit's own screen outside control set 1 (rows 3-6), as any control
        there; whether zynthian's grid leaves the hidden `CC Out` controls out (they are
        `visible: false` and take no knob on the firmware's page).
  - [x] **Timestamped lanes** (API 13; anton.h, docs/zynthian-inprocess-plan.md §20):
        `anton_read_lane_samples`, every sample of every lane from one lock-free ring of
        8192 (host/core/lanering.h), each with its time on CLOCK_MONOTONIC (the engine's
        exact 1 ms grid stamps, a script's pipe.send time) and its JACK frame time when a
        client runs, the lane's id (`anton_lanes` "id"); overflow drops the oldest;
        anton_read_lanes unchanged. Python `read_lane_samples()`.
  - [x] **Lane rules, per-lane continuity, slim samples** (API 14; anton.h, §21):
        `anton_lane_rules` (the reader's lanes by id or by slot and name, decimation to
        `max_rate_hz` on an even grid, the sample nearest each point; applied at the read,
        the producer untouched), `lane_seq` and `ANTON_LANE_LOST` per sample (which lanes an
        overflow hit), `anton_read_lane_samples_slim` (48 bytes, no name). Python
        `read_lane_samples()` slim by default (about 0.55 us a sample, was 1.1),
        `lane_rules()`. Readers of their own (`anton_lane_reader_open`, up to 4: their own
        position, rules and overflow; Python `LaneReader`) for zynthian's Python manager and
        its later native renderer into jalv. jack_frames' basis documented (anton.h).
  - [x] **Lane lookahead** (API 20, WP1 of the LV2 modulation work;
        docs/lane-lookahead-plan.md "As built", anton.h "Lane lookahead"): samples published
        ahead of their time up to the largest open reader's horizon (each reader its own,
        filtered at the read), revision markers before a revision's samples, `rev` and
        AHEAD/LIVE per sample, `jack_frames` from the clients' cycle clock (a jump revises),
        `anton_lane_reader_try_read` (real-time safe). Tests: `tests/lane_lookahead_test.py`,
        `tests/lane_tryread_test.c`; `modulation_bench.py --lookahead`. Open: a real-time
        priority for the firmware thread (the owner's call); a MIDI clock that stops without
        Stop (synced lanes run on to the prediction's hold); the API number at the merge.
  - [ ] **zynmod (WP2, electra-engine):** the native renderer reading a lane reader of its own
        with `try_read` in its process callback, applying the markers' rule.
  - [ ] **Sample-accurate 14-bit MIDI out from the JACK callback:** a parameter target
        rendered into the source's JACK MIDI port in the process callback, at the frame of
        each sample's time (the engine's function of time evaluated there), 14 bit where the
        parameter has it; no MIDI out queue in between.
  - [ ] **zynthian applying with ramps:** its modulation manager interpolating between
        timestamped samples per target (LV2 control ports per block, OSC/CC at its cap)
        instead of stepping at its 100 Hz tick.
  - [ ] What still holds the firmware thread during a load (up to 8 ms here for CARTESIAN):
        the preset's JSON parse and the old preset's teardown in C++, with no preempt point.
- [ ] **Resolution on the way out.** MIDI caps it: 7-bit CC, 14-bit CC/NRPN, and DIN at
      31,250 baud, about 1,000 three-byte messages a second, shared. Rate-limit and
      coalesce per parameter for MIDI (latest value wins), while keeping the full rate and
      resolution internally. (Done for the engine's parameter targets: per target, only on
      change, latest wins, a full DIN line skipped; not for Lua's own sends.)
- [ ] **An integration API for the host application** (with the frame and event socket
      below, or in process as a library): modulation and parameter values as
      timestamped float or 14-bit+ streams at the full internal rate, plus the clock
      (position, tempo, PPQN), subscribed per parameter or pipe. MIDI stays one output
      among others. Define the transport (UNIX socket or shared memory, or in process as
      a library with callbacks) and the time base (host monotonic clock, sample-accurate
      for audio hosts?).
- [ ] Lua timing: `timer.setPeriod` below 10 ms (the mk1 range is 10..60000) and
      `transport.onClock` at higher PPQN, only as far as Lua can keep up. Measure the Lua
      callback cost and document the safe rates. (A modulation needs neither now: the
      engine samples at 1 kHz without Lua.)

## MIDI and the web editor

- [ ] `--virmidi` (an snd-virmidi rawmidi device, with real flow control), only if Chromium
      can't be made to list "Electra Controller" directly.
- [ ] `vmidi log` datagrams are cut at about 21 KB (large preset fetches over the virtual
      cables).
- [ ] DIN line timing (31,250 baud) on MIDI 1/2.
- [ ] MIDIDevice receive queue: 1024 packets, so a very long SysEx from a USB host device
      could overflow it.
- [ ] `App::indicateMidiActivity` mixes up USB host socket and port (status bar indicator).

## Fidelity and tests

- [x] The RAM model miscounted the USB MIDI packets (taken on one thread, given back on
      another): every packet the firmware sent stayed counted, every one received was taken
      off. A few kilobytes of reply (`02 41`, `02 52`) and the next preset was "too large";
      a big upload made room that was not there. The packets are the Teensy's static pool,
      now uncounted (`host/bsp/usb/usb_host.c`). Honest, the 400 KB preset of `alsa.sh`'s
      unpaced upload is refused as too large, which showed B19 under ASan.
- [ ] RAM model heap factor 3/4 is assumed. With mk2 as the target, decide whether to model
      the mk2's memory instead (or `--ram-model unlimited` by default).
- [ ] More presets from the wish list (`docs/fidelity-findings.md` §5), then mk2-specific
      ones: SysEx-heavy editors, many devices, every control type.
- [ ] Multi-touch (the FT5x16 stand-in reports one point): planned together with a Qt 6
      Quick front end replacing SDL, `docs/qt-frontend-plan.md` (steps Q0–Q6).
  - [x] **Q0, the spike:** `--ui qt` (SDL stays the default): a resizable Qt Quick window
        with the screen (1× as RGB16, or the hi-res canvas without a copy), uploaded only on
        a new frame; the mouse is finger 0, the aspect kept at any size; the one
        `QGuiApplication` made in `main()`; `winput`/`wscreenshot`/`wpixel`/`wstats` on the
        Qt window for tests (`QT_QPA_PLATFORM=offscreen`). Upload cost and CPU measured
        (plan §6, "Q0 result"): software backend ≤ 3 ms a frame and ≤ 18% CPU at 3×; idle
        4.4% (the 1× publish now copies rows and skips unchanged frames: an idle Qt window
        cost 14% before, the SDL window 39% → 23%).
  - [x] **Q1, parity with the SDL window:** the panel in QML (12 knobs with pointer, touch
        ring and selection dot; wheel, drag, Shift fine; the 6 buttons; the touch ring), the
        SDL window's key map (1-6, Q-Y/Z, arrows, F1-F6, F12, Ctrl+Q), `--scale`, resizable
        at any size and pixel ratio. The window wakes on a publish (no polling); a hi-res
        canvas with unchanged pixels is not published again; Qt's software scene graph is
        chosen when OpenGL is a software rasteriser (llvmpipe: 146% → 20% CPU at 3× on
        Xvfb). `winput` takes logical panel pixels (press/release/move [fine], click, wheel,
        key/keydown/keyup, resize), as the SDL window's.
  - [ ] Q1 by hand: the window on a desktop and on a hi-DPI screen; real-GPU numbers
        (`wstats`, `top`).
  - [x] **Q2, test parity:** every window test runs on the Qt window, Qt's offscreen
        platform: `# window` in a sim means it (`# qt` still read); `tests/window.sim` is the
        former SDL test on Qt (screen pixels, wheel, buttons by click and key, knob touch
        ring, arrows, fine wheel, a knob drag, the long touch's detail, F12's
        `window-N.png` with `ANTON_SCREENSHOT_DIR`, two resizes, `wstats`), with
        `tests/qtwindow-compact.sim`, `-rows`, `-dpr`; plain, ASan and TSan (suppressions)
        pass.
  - [x] **Q3, SDL dropped:** `host/linux/window.cpp/.h` removed (and `hiresFetch`, its
        copy of the hi-res frame), no SDL2 in CMake; the Qt window is the window (`--ui qt`
        accepted, `--ui sdl` refused with a message); without Qt 6 Quick the build is
        headless only and window mode exits with "built without Qt 6 Quick: no window"
        (window sims SKIP).
  - [x] **The compact panel** (`--panel compact`): 6 encoders, 6 row buttons beside the
        mk2 grid's screen rows, the 3 right buttons; the rows muxed by the host
        (`host/linux/panelmux.cpp`: a row's set by its left button, the half kept by the
        host, followed when the firmware changes the set or page itself, read in
        `host/bsp/hostcontrolset.cpp`). `--rows dim|marker|button` (the firmware's dimming
        off for marker and button: the host imposes `activeControlSetType` none; the dimming
        behind windows stays). `tests/qtwindow-compact.sim`, `tests/qtwindow-rows.sim`.
  - [ ] Compact panel by hand: the row buttons and encoders with the mouse, the keys
        (Shift+F1–F3), the marker and the lit button at several sizes and with `--hires 2`;
        a preset whose Lua changes the control set (`pages.setActiveControlSet`).
  - [x] Compact panel: a row button within 300 ms of a knob turn was the firmware's handle
        switch. Gone: a row button sets the firmware's row (§6b), it is no left button.
  - [ ] The row marker's frame is drawn over pop-up windows too (the host does not know
        when the firmware shows one).
- [ ] Tests for button long-hold and double-click.
- [ ] Under TSan (`build-tsan`, the whole suite) `window.sim` fails without a race report
      (slower: the knob is still touched when the button click comes, so it is read as a
      handle switch). `mk2api.sim` and `pipes.sim` pass since L1: TSan could not follow Lua's
      `_longjmp` on a raised error ("can't find longjmp buf", then a CHECK failure); a TSan
      build now raises Lua's errors with `__builtin_setjmp`/`__builtin_longjmp`
      (`HOST_TSAN_LUA`, `host/hostcompat.h`). The hi-res
      sims, `gallery.sim` and `screens-stress.sim` pass under TSan with `--hires 2`/`3`.
- [ ] The zeroing allocator now looks unnecessary (sanitizers are clean without it). Turn it
      off by default?

## CI (`.github/workflows/ci.yml`, README "CI")

- [x] GitHub Actions on every push and pull request (2026-12-06): arch (the full build and
      every test that runs without data/, JACK on `jackd -d dummy`, the widget module under
      PySide6), asan (the library test and the fuzz regressions), alpine (musl, headless).
      `anton_test.py` and `widget_test.py` run their fixture parts without data/ (one SKIP
      line for the rest).
- [x] nura-builds after the tests: `testing` -> anton-ctrl-testing, `main` -> the release and
      the branch `packaged` (`tools/nura-dispatch.sh`). Fires once nura-builds' workflows
      `anton-ctrl-testing.yml` / `anton-ctrl-release.yml` and the secret
      `ZYNTHIAN_NURA_DISPATCH_TOKEN` are there (without the secret the jobs pass with a notice).
- [x] Our own fixtures for what CI skips: a preset with a Lua widget grid like Euclidean's
      PATTERNS (widget_test's unknown op, theme and click; anton_test's purity, load block,
      log levels and the join), one with lanes and pages like Send LFO (anton_test's and
      engine_test's state round trips, two sources). Written by us, not copies of data/:
      `tests/fixtures/stepgrid` (STEP GRID) and `tests/fixtures/lanelfo` (LANE LFO), their
      layouts by `tools/make_ci_fixtures.py`; the checks run on them always and on the
      community presets too with data/ (README "CI").
- [x] The suites in a Nura VM (2026-12-14, `tools/vm-test.sh`, README "Testing in a VM (Arch by
      default, Nura for musl)"):
      zynthian-ui's base VM (postmarketOS/Alpine edge, musl, Qt 6.12, PySide6, jackd2 in
      /opt/jack), the tree built there or the published package installed, every suite on a
      private dummy jackd; local, not CI. Found: jackd2's clock is CLOCK_MONOTONIC_RAW, not
      CLOCK_MONOTONIC (the docs and modulation_test.py said otherwise; the library mapped right).
- [x] `tools/vm-test.sh` on Arch by default (2026-12-15; zynthian-ui's VM tools default to Arch
      since dev 08634d0c8): an overlay of arch-builds' zynthian base, the ports from its
      `vm.env`, `packaging/arch/PKGBUILD`'s depends and makedepends by pacman, jack2's libjack
      through `/opt/jack/env.sh`; `--pkg` (alias `--apk`) installs the arch-builds package
      (pacman, or a local `.pkg.tar.zst` by `pacman -U`) and finds its tests' commit by the
      `.r<time>` of its version; a ccache per distro (`build-vm/ccache-arch`, `-nura`).
      Quick set on the tree: every suite passed (755 s, 4 vCPUs, base arch-zynthian-20261215-4);
      `--pkg` (0.1.0.r20261215195227-1, the tests of 6d7fe79): its 7 library suites passed (555 s).
      Nura's path stops at its libxml2 failure (below). No Arch-only failures.
- [ ] The Nura VM (`--distro nura`, musl; second to Arch, checked before releases) stops at
      `apk add` of the build dependencies: Alpine edge's libxml2 soname transition (2026-12;
      libxml2 2.13 vs 2.15 conflict, py3-shiboken6 still on libxml2.so.2). Run it again once the
      transition is through for Nura's packages.
- [x] `tests/patterns.sim` in the Nura VM (2 vCPUs): in 3 of 5 full `tests/run.sh` runs (alone 6
      of 6 passed) the pattern's fourth sixteenth, on the clock's 18th pulse, was not played
      before the Stop 10 ms later (play=3,3 instead of 4,4), and the tied note of the next part
      neither (bytransport=0,0). Fixed 2026-12-14, three causes: (1) the test sent 18 clocks,
      pulses 0-17 since the first Clock is the downbeat, so the fourth step was never clocked:
      made ahead from pulse 17, due just as the Stop came, a race (now 19 clocks); (2) the engine:
      a Clock and the Stop taken in in one pass (a stall) left no interrupt between them, and a
      step made ahead whose pulse came earlier than reckoned counted as after the Stop: both
      dropped a step whose pulse came first. Now such a step plays (docs/patterns.md "A step
      before a Stop"): the follower has the engine catch up before the position moves
      (`pattern_beforeEpoch`), also before a Start, Continue or Song Position; reproduced by
      tests/patterns.sim's `send port1 F8 FC` (stoppass, spppass, contpass: 3 ons before);
      (3) bytransport: a pattern made a while into a pause of the (still rolling) clock between
      the test's parts has the steps of the 6 pulses the engine holds on skipped as late; the
      part starts the transport first now. On 2 pinned CPUs with 3 busy loops and two full
      suites in parallel: the old build and sim failed 2 of 10 (play=3,3; bytransport=0,0),
      the new 20 of 20 passed.
- [x] `tests/mk2api.sim:38` once in the VM: the `midi.at(now + 400)` note had arrived before
      `expect no port1 90 3C` was checked (a stall of 400 ms between the send and the check).
      Timing of the test under load, not of the scheduler: the note is held 1.5 s now (same
      checks, over a second of margin for a stall).
- [ ] `tools/vm-test.sh --pkg` runs the tests of the package's commit; the published package
      lags the tree (no `anton_read_lane_samples` in 0.1.0_git20261214172957), so the tree's
      library suites against a package need a package of the tree (`--pkg FILE`).
- [x] Fuzzing, TSan and repeated runs of the timing-sensitive suites in CI (2026-12-15):
      `.github/workflows/long.yml` (README "Long runs"), on the label `long-ci`, by hand and
      weekly (fuzzing); none of it locally by default.
- [ ] Not in CI: `alsa.sh`, `timing.sh`, `engine_test.py`'s ALSA part (no sequencer in a
      container: snd-seq-dummy on a VM runner?).

## Surface link (`docs/surface-link.md`)

A generic 6×6 page surface between controllers (in DrivenByMoss): a provider (the
DrivenByMoss Electra controller) publishes its pages, and any controller with a 6×6 grid
plus encoders (a Maschine JAM first) can attach and drive it. The link itself lives in
DrivenByMoss. The emulator side:

- [x] **Implement the agreed contract, `docs/surface-link.md` §6b:** the active row (1-6:
      control set and half) and a selected control as firmware state; SysEx `09 50`/`02 50`,
      `14 51`/`02 51`; events `7E 60 [r] [origin]`, `7E 61 [id] [origin]` with the
      control-set events; Lua `surface.*` and its callbacks; `"surface"` in the info reply.
      The compact panel's rows are the firmware's (a row button asks for its row, origin 0);
      the selection is framed by the firmware itself (headless screenshots and every front
      end show it). `tests/surface.sim`, `tests/surface-lua.sim`, `tests/qtwindow-compact.sim`,
      `tests/alsa.sh`.
- [x] **The active row settable from outside** (the firmware's row: §6b).
- [x] **The selected slot shown** (a frame drawn by the firmware, also at hi-res).
- [x] **Reporting back** (`7E 60`/`7E 61` with their origin, `surface.onRowChange`/`onSelect`).
- [x] §6b end to end with the DrivenByMoss provider and a surface: passed 2026-11-22 (JAM
      simulator → dbm_host_alsa → the emulator; `docs/surface-link.md` §6b).
- [x] **Parameter map dump `02 41`:** answered (`01 41` and JSON: every parameter, its MIDI
      value or null, the control values bound to it), written in pieces; `electraone
      parameter-map list` prints it (240 parameters, 49 KB for stress-mixed through ALSA).
      The mk2's own format is not documented and the cli does not parse it: this one
      follows the map's state file. `tests/parametermap*.sim`, `tests/alsa.sh`.
- [x] **A value-change event:** `7E 63` with JSON (controlId, valueId, value, midiValue,
      origin), subscribed with `14 79`'s second flags byte (bit 0), rate-limited to one
      event per value every 20 ms with the last change always sent. `tests/valueevents.sim`,
      `tests/alsa.sh` (`events listen` prints it as hex: the cli does not know the event).
- [ ] The cli knows neither the second flags byte nor `7E 63`: a flag and a decoder there
      (cli/ is not ours to change here).
- [ ] `02 41` writes its reply in one go: 0.8 ms for stress-mixed's 49 KB on the host
      (`tasks`: processSysex's longest run), but on a unit the USB link sets the pace
      (a few hundred ms for 49 KB). Send it in steps from a task if that matters there.
- [x] **The generic provider, `docs/surface-link.md` §6c:** the page view `02 52` → `01 52`
      (every control of the page as the firmware has it after Lua: cell and span on the
      mk2 grid, inputs, the active value, values with range, value, MIDI value, text and
      overlay items; the encoder map of the active set), `7E 62 [page]` when it changes
      (coalesced to 50 ms), `14 53` knob turns through the PotBroadcaster (steps of 1/64
      turn, fine 1/8 of that, touch-wrapped), `14 54` knob touch, `14 55` set a value
      (value, step, default), `14 56` the active value (handle), `"text"` in `7E 63`, Lua
      `control:getActiveValueId()`/`setActiveValueId()`. `tests/surface-view.sim`,
      `tests/surface-view-grid.sim`, `tests/surface-input.sim`, `tests/alsa.sh`.
- [ ] §6c with the DrivenByMoss generic provider (the DrivenByMoss side).
- [ ] Later (goal 2): the emulator itself as a provider: the current page's 36 slots
      exported through the control port or the event socket, so any preset can be played
      from a JAM.

## Zynthian integration (`docs/zynthian-integration.md`)

- [x] **Numbers in the C locale whatever the host's** (2026-12-19, branch `wip/c-locale`): under
      zynthian's `LC_NUMERIC=de_DE.UTF-8` (Qt's `setlocale(LC_ALL, "")`) `anton_stats` wrote
      `"load":0,123` (the engine's OUTPUTS options showed "Refused") and Lua `tostring(0.5)`
      `0,5`. Our floats through `to_chars`/`from_chars` (`host/core/hostnumber.h`), the Lua's
      in `luaconf.h`, every thread by `hostThread` in a C locale, the calls under
      `HostCLocaleScope`; `tests/locale_test.py`. Open: drop zynthian's workaround once a
      package has it.
- [ ] **Step details: a detail overlay and the long press** (`docs/native-sequencer-plan.md` §8):
  - [x] S1b-1 (2026-12-14, branch `s1b`; API 15 at the
        merge): detail pages (`"detail": true`, `pages.showDetail`/`closeDetail`/`getDetail`,
        `pages.onDetailChange`), the panel in Anton's window (`Windows/DetailPageWindow.h`),
        `LONG`/`ANTON_TOUCH_LONG` (also the AntonWidget item), the page view's `overlay`,
        `ANTON_VIEW_OVERLAY`, the knobs on the panel, `anton_detail_close`;
        `tests/fixtures/detail`, `tests/detail-page.sim`, `test_detail_pages`.
  - [x] S1b-2 (2026-12-15, branch `s1b2`; presets only): Step Seq's widget: a tap toggles a
        step, a long press opens the detail page Step (mk2 page 4, Mini page 7) with it
        selected; while it shows a tap selects, with Multi on adds or removes; Note, Velocity,
        Gate, Probability, Ratchet, Micro, Tie and Step set on every selected step ("mixed"
        where they differ), into the pattern at once; Multi, Close; every close clears the
        selection. The Mini: a push held 500 ms on a step's knob (a short one still toggles,
        now when let go); the Step knob and its push choose the steps. New per-step gate (0:
        the pattern's), tie and micro timing (hidden stores). `presets_test.py`
        `test_step_details`, `presets.sim` (`presets-step-seq-detail`,
        `presets-step-seq-mini-detail`).
  - [x] Step Seq's Steps pages (2026-12-15, branch `steppads`; presets only): a momentary
        pad a step for a hardware step sequencer (the mk2's first page Steps, controls
        171-186; the Mini's Steps 1-8 and 9-16, 471-486): a tap toggles, held 500 ms opens the
        detail with that step, a press while it shows selects (Multi: adds, removes); the
        step's state in the pad's colour (the page view's `"color"`); the mk2's panel moved
        to rows 4-6 under the pads (the widget's copy one row high). The other pages moved on
        (mk2 detail page 5, Mini 9; the Mini's Multi, Close 332, 333). `test_step_pads`,
        `presets.sim`; plan §8 "Status (Steps pages)".
        The Mini's context button 1 is Multi (taps pick steps, a hold opens the detail with
        them, Clear turns off the picked ones; Random a pad on Setup).
  - [x] View events for every page (2026-12-15, branch `viewpages`; API 16): `ANTON_VIEW_CHANGED` with the page for a colour,
        variant or (in the background) active-value change on any page, of every source, on
        screen too, from the ten-a-second poll (one hash a page, one pass; at most one event
        per page per poll); none for a load or restore (CONTROLS_CHANGED, now also for a
        reload of the same preset). zynthian's Grid lit Step Seq's pads from the Steps page
        while another page was current and missed the script's recolours. The poll for 16
        sources: Step Seq about 0.5 ms, CARTESIAN 3 ms (was 0.8 and 6: the structure hashed
        once a source now, not twice); the per-page hashes about 5 us a source.
        `anton_test.py` `test_view_pages`, `presets_test.py` `test_step_pads_pages`.
  - [x] Push-based view events (2026-12-15, branch `wip/viewpush`; API 17; docs/controller-host-plan.md §3): a hook in the setters
        (`controlViewHook`, Control.h: a control's colour, variant, name, visibility,
        bounds, control set, page; Lua's group setters; the active value) marks the page,
        the library looks at the marked source between two passes and pushes
        `ANTON_VIEW_CHANGED` (or CONTROLS_CHANGED) from the same hashes as the poll (no
        duplicate between them); at most one per page per `view_coalesce_ms` (default 5,
        trailing edge); the poll stays the catch-all. `anton_set_value` brings the map pass
        forward (`ParameterMap::passSoon`): a pad's value function at the next pass, not up
        to 25 ms later. Measured: a script's setColor to the reader 0.0-0.3 ms (background
        and on screen); Step Seq's pad press to CHANGED for the Steps page about 1 ms (both
        layouts; was 15-120); a script recolouring every ms for 1 s: 188-198 CHANGED a
        second, the last state reported. `anton_test.py` `test_view_push`,
        `presets_test.py` `test_step_pads_pages`.
  - [ ] zynthian: drop the 0.1 s page-view throttle for the push-based view events (or
        keep a few ms of coalescing): the library coalesces (5 ms) already.
  - [ ] zynthian: Step Seq's pads on its pad controller (presets/README.md "Step Seq's pads
        for a host": `anton_set_value` 1 down, 0 up; the light from the control's colour,
        re-read on `ANTON_VIEW_CHANGED` and the source's value events).
  - [ ] Later: a playhead on Step Seq's pads, if a host wants one without the page view
        re-read a step (e.g. a lane or value of its own for the step playing).
  - [ ] S1b-3 (zynthian-ui, electra-engine): the overlay drawn over the Grid page from
        `overlay` and the detail page's view, the encoders on it, `ANTON_TOUCH_LONG` from its
        own long press on a widget cell, the back button through `anton_detail_close`. Step
        Seq's detail page holds a copy of the widget (a widget cell in the panel: its taps
        forwarded as on the page); a Mini source's held push needs nothing new (switch down,
        hold, up).
  - [ ] Later: a detail page as a Lua call too (`page:setDetail`), a panel title or close
        button drawn by the firmware, a Mini push held mapped to `LONG` (Step Seq times its
        own with `schedule.after`); Step Seq's relative edits (velocity, micro timing moved
        by the same amount on every selected step).

- [ ] **S2: the native sequencer on the transport's grid** (`docs/native-sequencer-plan.md` §3,
      docs/patterns.md "Timing"):
  - [x] The core (2026-12-16, branch `wip/s2-timing`): steps timed in transport frames. One
        transport input, a position at a frame (`host/bsp/hosttransport.h`: the JACK clients
        feed it, the follower's clock made from it; BBT dejittered within its tick), the
        engine's patterns made ahead from it (the anchor, a generation per start, stop,
        relocation), each note placed by its beat in the cycle that renders it (a tempo
        change rescheduled, a note on for a position left dropped, jackd2's starting cycle
        used). Latency 42.77 / 10.78 / 5.44 ms (1024 / 256 / 128 frames) to 0.00 ms, every
        note within 0.013 ms. `pattern_test.py` (latency asserted, tempo change, relocation,
        stop and continue, the roll's first beat), `tests/hosttransport.sim` (the control
        port's simulated backend). anton_stats `jack.placed`, `placedLate`, `placeDropped`
        (API 18).
  - [x] MIDI clock as the transport (2026-12-16, `ANTON_TRANSPORT_MIDI`, an external
        master): the clock's arrivals through a source's JACK input carry their frame
        (`hostMidiInTaggedAt`), the transport locks onto them (`lockedUs`), the steps are made
        ahead from the predicted pulses and stamped two periods earlier (the input's period and
        the output's, `patternOutputPeriodUs`). 43.02 ms behind the clock at 1024 frames to
        0.00; the downbeat after a Start still two periods late (made when the Start arrives).
        `pattern_test.py` `test_midi_clock` (jacktest `--clock`).
  - [ ] MIDI clock: the input's transport messages handed to the firmware at once (with their
        frame) instead of a period later, so the downbeat after a Start comes a period sooner;
        a stop's or a jump's note ons made ahead dropped in the callback (as the JACK
        transport's generation does), not played up to the lookahead and two periods past it.
  - [ ] Pipewire: the latency and spread on the desktop's pipewire-jack (zynthian's devices);
        its repeated first cycle of a roll; whether it has a starting cycle (without one a
        roll's first steps come up to a period late).
  - [x] The LV2 backend (docs/lv2-plugin-plan.md P1, 2026-12-16, branch `wip/lv2-p1`, API
        next): `include/anton_hostio.h` (`time:Position` into `hostTransportCycle`, the output
        drained by `hostTransportPlace`), the JACK client's cycle moved into the
        backend-independent `host/linux/midicycle.cpp`; anton.lv2 on the host's grid in jalv
        and Carla (below).
  - [ ] The modulation engine's timed lanes and `midi.at` on the same anchor.

- [ ] **Anton as an LV2 plugin** (`docs/lv2-plugin-plan.md`):
  - [x] P1 (2026-12-16, branch `wip/lv2-p1`): libanton's host-I/O backend
        (`include/anton_hostio.h`, API 18: MIDI in and out at frames, the transport from a
        position, one shared cycle and delay-locked loop for the process's ports, real-time
        safe); `plugins/lv2` (anton.lv2: atom MIDI in with `time:Position`, MIDI out, latency 0;
        LV2 state `#state`, `#preset`, `#jack_out`; banks and presets from presets/ by
        `tools/make_lv2_presets.py`; one runtime per process made at the first activate or
        restore, a slot per instance); `build/lv2_harness`, `tests/hostio_test.py`,
        `tests/lv2plugin_test.py [--jack]` (jalv, Carla). Every note on after the roll's first
        beat on its frame at 128, 256, 1000 and 1024 frames (jalv, Carla) and varying blocks.
  - [x] The API numbered 18 (anton-zynthian reviewed `include/anton_hostio.h`, 2026-12-16).
  - [x] The bundle complete (2026-12-17, branch `wip/lv2-pkg`, found by plugin-widgets in
        zynthian): the banks with their labels in `manifest.ttl` (zynthian showed
        `urn:anton:bank:sequencer`); zynthian's widget and its `anton_shm.py`, `anton_grid.py`
        in the bundle, its statements in the manifest; the bundle's own `libanton.so.1`, RPATH
        `$ORIGIN` (an older anton-ctrl package's API 17 libanton was loaded);
        `tests/lv2bundle_test.py`; the host tests in CTest (`ctest --test-dir build`).
  - [x] Packaging (2026-12-17, branch `wip/lv2-pkg`): `lv2` and python in the Arch PKGBUILD's
        and the APKBUILD's makedepends, `-DLV2=ON`, target `anton_lv2`: the packages carry
        `usr/lib/lv2/anton.lv2`.
  - [ ] The packages built by the builders (device-testing: arch-builds, nura-builds) and the
        bundle tried from the package on a device; zynthian's LV2 list (Z).
  - [ ] The roll's first steps a period late in LV2 hosts (no "starting" state in
        `time:Position`). A start on a bar could be on the grid if the engine made the first
        steps ahead while the transport stands there (an "armed" start, as JACK's starting
        cycle does for one cycle): an engine change (the plan's §9).
  - [ ] jalv given a preset URI on its command line restores nothing (1.10: only the plugin's
        default state); zynthian's "preset URI" command works.
  - [x] P2's writer (2026-12-16, branch `wip/lv2-p2`): the shm UI state
        (`docs/lv2-shm-protocol.md`, protocol 1) in the plugin: one publisher thread per
        process (`plugins/lv2/shm_publisher.cpp`), each instance's two files
        (`plugins/lv2/shm_writer.cpp`), the command ring, the `shm_slot` port;
        `tests/lv2shm_test.py [--jack]` (the harness's `--serve`, jalv, Carla),
        `tests/shm_reader_test.py --writer real`, `tests/anton_widget_test.py` RealPlugin
        (`ANTON_WIDGET_REAL`).
  - [x] Carla's state strings come without a terminating NUL: the plugin took none of its
        project's presets (both instances played Step Seq, P1's Carla runs too); fixed with P2.
  - [x] P2's page views (2026-12-17, branch `wip/lv2-shm11`; `docs/lv2-plugin-plan.md` §11):
        `PAGE_GENS`, the watch set, `PAGE_VIEWS` and a view worker thread making every page
        view; `tests/lv2shm_pages_test.py` (its own reader, `tests/shm_pages_reader.py`), TSan
        clean.
  - [x] One shm protocol (2026-12-17, the owner's decision): protocol 1 with what was 1.1
        mandatory, header minor 0, `features` reserved (0), no 1.0 compatibility paths
        (`docs/lv2-shm-protocol.md` Appendix A.1); the writer branch `wip/shm-one`, the reader
        plugin-widgets' `one-protocol-reader`.
  - [~] Not planned (the owner, 2026-12-18; testing is in VMs): the shm protocol's §9.3 on the
        Duet (a load's burst and the value refresh load with a preset whose values move while it
        plays; the shipped ones don't: the host figures are in the plan's §11).
  - [ ] A refused-commands counter in the shm state (plugin-widgets' wish; deferred): needs
        asynchronous command results from the library (queued calls, timeout 0, report no
        `ANTON_EREFUSED`; docs/lv2-shm-protocol.md §10.6).
  - [ ] P2's widget (plugin-widgets) in zynthian on a device: the Sequencer presets played and
        edited from it in a chain (the plan's "done when").
  - [ ] jalv 1.10's console never shows the plugin's output ports (`monitors` keeps the
        default, `-p` prints nothing for them): `shm_slot` is checked in the harness only.
        zynthian reads the glob first (jalv hosts one instance).
  - [x] P3's outputs (2026-12-18, branch `wip/lv2-p3`; `docs/lv2-plugin-plan.md` §12): four
        CV outputs `lane_1` .. `lane_4` rendered per frame in `run()` from the instance's own
        lane reader (`try_read`, the markers' rule, the host-I/O cycle's clock, linear
        interpolation), output control ports `lane_N_value`, the modulation target
        `{output = N}` (lanes 1-2 bipolar, 3-4 unipolar), the shm section `LANES` (8), the
        Automation presets feeding outputs; `tests/lv2cv_test.py` (TSan clean); API 20:
        `anton_lane_info`, anton_lanes `label`, the host-I/O cycle's `start_us` and
        `us_per_frame`.
  - [ ] P3's MIDI out: a parameter target's 14-bit CC/NRPN at frame offsets in `run()` (the
        notes' path), not in this step (TODO "Sample-accurate 14-bit MIDI out" below for the
        JACK client).
  - [ ] P3 in zynthian (Z): an LFO preset's CV output into a plugin's CV input in a chain
        (routed), and sampled by zynmod; the plan's "done when".
  - [ ] plugin-widgets' reader (`zynlibs/anton/anton_shm.py`): `LANES` (§3.7 of the protocol)
        for the sources list, when the modulation UI wants it.
  - [ ] The host-I/O clock's loop learns the server's rate slowly (its rate gain per cycle): at
        1024 frames the CV's phase in frames (and MIDI not timed by the transport) was off by
        up to ~0.5 ms during the first ~4 s in jalv (`docs/lv2-plugin-plan.md` §12). A gain
        per second rather than per cycle, or a faster start.
  - [ ] More than four plugin instances in one process with outputs (the library's four opened
        lane readers; a fifth instance's outputs stay 0): one reader per process handing
        records to the instances, if a host ever needs it.
  - [ ] P4: cell ports, `patch:Set`.

- [ ] **MIDI ports that mean something in zynthian** (`docs/port-map-plan.md`):
  - [x] P1 (2026-12-08, API 10): `anton_source_ports` - per source each output (`midi1`,
        `midi2`, `usbdev1`, `usbdev2`, `usbhost1`, `usbhost2`, `ctrl`) to the chain's
        `midi_out`, its own JACK port or nowhere (counted), labels (10 characters); the doubling
        check (`ANTON_EREFUSED` without `"merge": true`); the default from the preset's devices'
        port on `jack_out`'s interface family; USB HOST JACK ports `usbhost1`, `usbhost2`; M3's
        port names kept (aliases `CLIENT:<id>` where the server keeps them).
  - [x] P2 (2026-12-08): the labels in overlays of the unit's port vocabulary (Acid Machine's
        PORT list), the USB host ports window and the status bar, Lua's `midi.portName`,
        `midi.portRoute`; the standalone's `ports SLOT [JSON]`.
  - [ ] P3 (electra-engine): the "Outputs" options page per processor, stored with the
        processor, sent after each load/restore; connections from `jackPort` for "port".
  - [ ] P4 (electra-engine, after the owner's yes): the master chain (DrivenByMoss over the
        USB gadget).
  - [ ] Key Zones' zones need the mk2's router (`routerLua`, `router.*`), which the firmware
        lacks: its notes are not split here at all (only its own Lua's sends work).
  - [ ] USB HOST inputs as JACK ports (only outputs so far), if a preset wants input from a
        "USB HOST" port in zynthian.

- [ ] L0: static presets from LV2 metadata (`tools/lv2/lv2_to_anton.py`, being written; see
      `docs/lv2-to-anton.md`).
- [ ] L1: a zynthian ctrldev driver (`zyngine/ctrldev/zynthian_ctrldev_electra_one.py` in the
      zynthian-ui fork): presets generated from zynthian's controller model for any engine,
      relative CC turns → `zctrl.nudge`, values and zynthian's texts back via `14 55`/`14 0E`,
      page ↔ controller screen sync, active-chain following, CUIA buttons.
- [x] **Fuzz the libanton entry points** (state JSON, page-view/value input, SysEx) under
      ASan/UBSan before release: the replacement for crash isolation, since zynthian runs the
      library only (no process fallback; `docs/zynthian-inprocess-plan.md` §8 answer 2).
      Done 2026-12-03 (branch `fuzz`, `docs/fuzzing.md`, plan §18): libFuzzer harnesses
      (`-DFUZZ=ON`, clang) for the staging, the firmware's preset parser and Lua load, a
      source's MIDI input, the SysEx API, the C API and both display-list replayers; 20 bugs
      fixed, each with a regression input (`tests/fuzz_replay.sh`). Left:
  - [x] The Lua watchdog in the library (2026-12-03, API 7): `anton_options.lua_watchdog_ms`,
        **on by default at 250 ms** of Lua per main-loop pass (-1 off), agreed with
        electra-engine: the call running over gets a Lua error, a warning names the slot and
        the function (`lua watchdog: slot 41: onLoop at ctrlv2/p041.lua:9 ...`), `anton_stats`
        `luaWatchdog` {limitMs, cuts, bySlot}; the source and the others go on
        (`test_lua_watchdog`, fixture `tests/fixtures/watchdog`). The standalone keeps it off.
  - [ ] Resource limits: a script's memory (`string.rep`, tables) is the process's (RAM model
        `unlimited`); a Lua allocator with a cap per state would bound it. Pattern matching
        and long C calls are not cut short by the watchdog.
  - [ ] Lua 5.4.3's known bugs (lua.org/bugs.html; some crash on crafted scripts): update the
        firmware's Lua to 5.4.6+ or take the patches. The `load` harness's random scripts did
        not find one.
  - [ ] Not fuzzed: the JACK process callback and its event rings (`jackmidi.cpp` before
        `midiFromOutsideTagged`), JACK transport input, the Qt Quick item's event handling
        (`AntonWidget.cpp` beyond the replayer), concurrency (TSan of the harnesses).
  - [ ] Run the harnesses before each release (the long runs in CI by hand, an hour per
        target: docs/fuzzing.md "Long runs"; the corpora in the Actions cache); `load` was still finding firmware bugs until its last
        fix, and `sysexapi` timed out twice on a state it could not replay alone (the harness
        prints the firmware thread's stack on the next one).
  - [ ] The drawing code's other float-to-integer conversions (the fuzzer found two in
        `LookAndFeel`; the ARM saturates, x86 wraps and clips).
- [ ] **The Electra One runtime in-process (libanton, decided 2026-12-02):** `docs/zynthian-inprocess-plan.md`
      steps L1-L4 (a shared library with a C API, several sources as contexts, the two
      transport requests from M4, Lua widgets painted into zynthian's grid cells; L4 on
      zynthian's side). Replaces hardening the UDP/bridge interface (M4 request 3).
  - [x] L1 (§10): `build/libanton.so` (no Qt, no malloc wrap, only `anton_*` exported, the
        log in a ring), the C API for one source (`include/anton.h`), JACK as M3, the
        standalone on the same core (`host/core/runtime.cpp`), `zynlibs/anton/anton.py`
        and `tests/anton_test.py` (plain, ASan + UBSan, TSan).
  - [x] electra-engine's review of the L1 API before L2.
  - [x] L2 (§11): up to 16 sources as pinned contexts (the screen parked on an empty slot), a
        JACK client per source with MIDI out by owner tag and MIDI in tagged to its context,
        value and view events per slot, per-source state that leaves the others running, one
        transport follower with the join (Song Position + Continue for a context whose
        onReady runs while rolling) and the stalled-tick interpolation; the python3 children
        spawned without stray descriptors, their end and stderr in the log.
  - [x] L2 leftovers (§17, API 6): SysEx in per source (assembled across JACK events, handed
        whole to its context's handlers, in order with its other messages); held notes per
        context (`schedule.whenNotes`); the load block measured (`anton_stats`
        `firmware.longestStallMs`, `lastLoadBlockMs`: 2-10 ms for the presets in `data/` on x86;
        parsing already yields to the MIDI interrupt, `onReady` already runs in a later pass);
        the stalled-tick phase from a master's `JackBBTFrameOffset`.
  - [ ] L2 leftovers still open: the load block on a Pi (measure on the targets; not shortened:
        parsing off the firmware thread is not safe without restructuring `parseInto`, the
        main chunk cannot be split); without `bbt_offset` (stock zynseq) the phase at a roll's
        start still assumes a constant tempo since frame 0 (`bar_start_tick` cannot help: it
        counts ticks to the bar, not its frame, and pipewire passes it on only while stopped).
  - [x] L3 (§12): Lua widgets recorded as display lists in the core
        (`docs/display-list.md`; `anton_request_paint`, `anton_widget_watch` with dirty
        tracking and a rate cap, `anton_widget_frame`, FRAME_READY per slot, the op cap's 1x
        bitmap), `anton_touch_control`/`anton_pot_control` to the callbacks; the `AntonWidget` QML
        module (Qt 6.12, public API, `-DWIDGET`) and the Python replayer; `tests/widget_test.py`
        against the emulator's hi-res frames.
  - [ ] L3 leftovers (§12 "Open"): the soname/plugin check on a ZynthianOS image (done here
        with system Qt 6.12.1 and a PyPI PySide6-Essentials 6.12.0 wheel in a venv; **deferred to
        the very end** by the owner: test on Nura targets and the QEMU VMs meanwhile); a widget's
        own touch gestures (the library makes none: CLICK/DOUBLECLICK come from the caller or the
        item). Text beyond ASCII done (§17): the unit draws each such byte as a space (no ink,
        a space's advance), the replayers and the recorder agree, checked against the emulator;
        UTF-8 not drawn on purpose (docs/display-list.md).
  - [x] L4 feedback (§13, API 4): the join one pulse early and a sixteenth off (the roll's
        first Clock after Start was the next pulse, not the bar's; Euclidean ignores Song
        Position, so joins wait for the next bar); the firmware's own SysEx on a source's Port
        1/2 in dropped (reboot and update mode stopped the runtime); `anton_alive` and `ANTON_EDEAD`
        from the drained rings; `anton_destroy` closes a dead runtime's JACK clients; the musl
        link of `build/anton` (default-visibility malloc wrappers, checked in Alpine 3.22);
        named threads; the firmware's LOG_ERROR chatter sorted into debug/warning/error,
        Lua's print as `ANTON_LOG_LUA` (debug); the page view's `hasPotCallback`/
        `hasTouchCallback`; the knob step scale documented, `ANTON_POT_TURN`(`_FINE`) for knob
        steps scaled as the unit's knob.
  - [x] Groups in the page view (§14): `"groups"` (id, label, colour, variant, visibility,
        bounds, cell, span) from the live group objects, in 02 52 and `anton_page_view` alike;
        group changes in the structure hash (CONTROLS_CHANGED) and 7E 62 for the screen's
        current page; `setSlot`/the spans in the background contexts (were no-ops there).
        zynthian can drop its reading of the preset file's groups.
  - [ ] L4 feedback leftovers: the join waits up to a bar (2.4 s at 100 BPM) and lines up a
        Song-Position-ignoring preset only with sources that started at a bar, for patterns of
        whole bars (a source that started mid-song by Continue, or a 12-step pattern, cannot
        be lined up from outside); the log sorting is by words in the firmware's text (a new
        firmware message may land at the wrong level); the standalone and the library's tests
        run on musl with JACK, Qt and PySide6 in the Nura VM now (`tools/vm-test.sh`, 2026-12-14;
        Arch by default since 2026-12-15, `--distro nura` for musl).
        `anton_turn_pot` off screen: done (§17, `ANTON_POT_KNOB_STEPS`, opt-in so the engine's
        one-step-a-detent turns keep working). Found then: on screen a list's knob steps from
        the index its component shows, refreshed by the repaint pass (`ListControl::stepIndex`,
        the unit's too): fast turns can start from a stale index.
  - [x] Paint purity (§15, API 5): calls with side effects from a paint callback (values,
        the model, MIDI, persistence, timers, transport, schedule, pages, pipes, window, other
        controls' repaints) noticed on the screen and in the recorder alike; `anton_options.
        paint_purity` and `--paint-purity off|warn|refuse` (warn: a warning per control and API,
        then a count every 10 s; refuse: the call skipped, nil); `anton_stats` `widgets.impure`,
        the control port's `purity`; `tools/purity_survey.py`. The nine presets with paint
        callbacks in `data/` make none.
  - [ ] Paint purity leftovers: `group:set*` done (§17); a paint that keeps
        state between paints (Tea for One's opt-in incremental repaint, unused there: it draws
        only the cells that changed since the last paint, which a display list cannot replay)
        is not detectable this way.
  - [x] `tools/load_preset.py` and `tools/state_tool.py restore` in C++ for the library (no
        python3 child processes inside zynthian's process; §16, 2026-12-03):
        `host/linux/presetfiles.cpp`, `eproj.cpp`, `pyjson.cpp` (Python's json semantics),
        byte for byte the tools' files for every preset in `data/` and the fixtures, the
        state round trips, JSON's corners and 300 random states (`tests/presetfiles_test.py`,
        `build/presetfiles`); the library and build/anton use them; `runTool`/`posix_spawn`
        gone; `anton_options.tools_dir` ignored; Euclidean's `anton_source_load` 76 -> 31 ms.
        Left: `str.upper()` of older projects' names only for Latin, Greek and Cyrillic;
        nesting beyond 256 refused (Python 3.12+ goes deeper).
  - [x] Fuzz the library's SysEx and JSON entry points before the backend becomes the default
        (§2): §18, `docs/fuzzing.md` (2026-12-03, branch `fuzz`).
- [ ] **An Electra One-style UI in zynthian (path C, decided 2026-12-02; now the Grid layout and the Slate theme):** `docs/zynthian-page-model.md`
      steps M1-M6; zynthian-ui side (model, Qt screen, modulation bindings, the engine for
      Electra One presets) by the plugin-widgets session; here M3 (JACK/client naming, headless instances,
      a lane tap over UDP, `state get`/`set`) and the shared layout rules. Supersedes the
      firmware steps Z1/Z5 below.
  - [x] M3 (2026-12-02, branch `m3`): `--midi jack` with `--client-name` (ports `midi_out`,
        `Port 1 in` first), JACK transport into the transport shims (`--transport
        jack|midi|internal`), `--instance DIR` and `--port 0`, the stdout ready line, `state
        get`/`state set` (file variants), the lane tap (`lanes subscribe`), row packing in
        `tools/lv2/anton_layout.py` (`--packing rows`); `tests/engine_test.py`,
        `tests/jack_test.py`; docs/zynthian-page-model.md §12. Open: the first beat or two of
        a roll come a period early on pipewire (it repeats frame 0); the firmware's snapshots
        are not in the state; `load FILE` takes no spaces.
  - [x] Test presets for zynthian's Grid tests with recorded page views (2026-12-14, branch
        `gridtest`; `tests/fixtures/grid/README.md`): Grid Test (mk2: empty rows 3 and 5 as
        Acid Machine's setup page, empty rows at the ends, an empty page, spans, a tall widget,
        groups, pads, a list, formatters, a hidden control, a lane) and Grid Test Mini (4 x 2,
        context buttons, switch callbacks); `tools/record_page_views.py`,
        `tools/make_grid_presets.py`, `tests/grid_fixtures_test.py` (CI). Open on zynthian's
        side: copying them into its tests; with the empty-row fix an empty page still shows
        the slot's screen 0 (page 1); native 4 x 2 pages for the Mini recording.
- [ ] **Chains as groups** (`docs/zynthian-integration.md` §2.4, decided 2026-11-24): mk2 mode
      vs DAW mode (zynthian first); a group = the whole chain (MIDI processors, engine, audio
      FX, mixer strip) plus Electra One sequencer and modulation presets (pinned by default),
      learnable onto any chain parameter; the chain model lives in zynthian. Steps Z1-Z5 in
      §2.4.4: Z1 firmware DAW mode, Z2 driver (processors), Z3 mixer + sources, Z4 learn and
      zynthian modulation bindings, Z5 group-wide macros.
- [ ] L2: the sequencer loop: automation playback shown in Anton, recording Anton's
      moves (zynseq's record path to check), zynseq clock to the Electra One sequencer presets.
- [ ] L3: the emulator on the zynthian device, optionally shown in zynthian's Qt UI via the frame
      socket.
- [ ] Decide the shared addressing (NRPN bindings in zynthian vs CC allocation), §4.

## LV2 plugin widget (`docs/lv2-plugin-plan.md` P2, `plugins/lv2/widget`)

- [ ] zynthian's encoders on a Lua widget's pots (`hasPotCallback`; `anton_pot_control`,
      command 10 with arg2 = pot, arg3 = event). Missing: uniwidgets can't put a
      `zw.DisplayList`'s pots into encoder groups (only bound nodes form groups), so the
      widget sends touches but no pot turns. Deferred: no shipped preset uses widget pot
      callbacks.

## Later (`PLAN.md` §3.11)

- [ ] A frame and event socket for another front end (QML, PySide6, a tablet). Qt is
      available on the targets.
      It also carries the high-resolution modulation and clock streams (see "High-resolution
      timing and modulation").
