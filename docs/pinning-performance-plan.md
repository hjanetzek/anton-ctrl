# Plan: the PIN PRESET button and the performance page

Status: 2026-11-23, a plan; P0 done (the doc fixes, the value event moved to `7E 63`), P1 done
(pinning on screen: `tests/pinning.sim`; no `files` in `02 08`, no `7E 05` after a pin change),
P2 done (suspended contexts: `tests/lifecycle.sim`; choices in §5 answered as bracketed, except
question 3: sounding notes released and a running clock **stopped** at suspension - Stop to its
outputs, no callback - and continued at resume, `Continue`; followers would otherwise hang on a
clock whose pulses stopped; the default cap of suspended presets is 4, `--max-suspended`).
P3 done (the file: `ctrlv2/pNNN.prf` rather than `performance.json` in a slot folder, as
this model keeps flat files per slot; `05 11` removes it, ours; `tests/performance-file.sim`).
P4 done, with these decisions [I]: a simple reference is **not a clone**: the page builds a
component of its own for the preset's control itself (one control, one value, its function run
once, its MIDI sent once), placed in the reference's cell and kept there (bounds, visibility and
pot assignments Lua gives the original apply to its model and come back with its page); a
control referenced twice is shown at its first reference; only a control's first knob is
assigned on the page; name and colour follow the original (question 8); while the page is shown
`currentPageId` stays the preset page it came from - `pages.getActive()`, `02 52`, `7E 06` and
`pages.onChange` speak of that page, the toggle sends no `7E 06` (question 9); switching page or
preset leaves it. Toggle Performance: the `togglePerformance` command, the control port's
`performance` (`tests/performance.sim`).
P5 done, with these decisions [I] (`tests/performance-macro.sim`): a multi-reference is a white
fader 0-127 with its name, one cell, on its knob and by touch (`Components/MacroControl`;
questions 5 and 6); its value is kept while the preset is in memory, starting at 0.
**setValue** sets the value to `min + macro/127 * (max - min)` of its own range, as a knob does
(stored, MIDI, function, `7E 63`). **modulate** sends, without storing (the parameter map's
`modulateValue`, made signed and rounded), the stored MIDI value plus `depth/100 * macro/127`
of the message's MIDI range, clamped; at 0 the stored value goes out again. **dataPipe** is
modulate with the pipe's last sample as a further factor (Send LFO's -1..1 can make it
negative), `depth` 100 unless the file gives one, nothing sent while the macro is at 0; the
pipe is a listener in the firmware (`pipe_listen`), the file's 0-based bank and slot taken as
the registry's 1-based ones plus one; a sample is applied at once while the preset is the
foreground, whichever page is shown, and only kept while it is in the background (question
10). A base value changed meanwhile goes out unmodulated until the macro or the pipe next
moves (question 7).
P6 done (`tests/swipe.sim`, `tests/swipe-window.sim`, `tests/presetmenu.sim`): swipes found when
a touch ends (`detectSwipe`: 120 px up or down, at most half as far sideways, 800 ms, no long
hold [I]); down left the preset menu, centre Toggle Performance, right the main menu (new, the
UG p31 layout; DEVICES, CAPTURES, ROUTER, SETTINGS dimmed), a swipe down closing what is open;
up the page selection in place of the mk2's bottom menu [I]; PERFORMANCE in the page selection;
the mk2's preset menu (SEND CONTROLS, SET DEFAULTS - values with a `defaultValue` only, SET ALL
DEFAULTS, RANDOMIZE, RESTART ours in the fifth cell, PIN PRESET; user functions blue; the patch
request in the main menu); the Qt window's key P toggles the performance page. It refines step S4 of
`docs/per-preset-contexts.md` (S0-S2 done) and adds the performance page. Sources: the official
v4.0 documentation in `data/` (page references as in `docs/mk2-docs-gaps.md`: **UG** user
guide, **SX** `API-SysEx.pdf`, **FT** `API-FileTransfer.pdf`, **LX** `API-LuaExtension.pdf`,
**PERF** `JSON-PerformanceFormat.pdf`). Marks: **[V]** stated in the docs or seen in our code;
**[I]** inferred.

## 1. What the docs say

### 1.1 Pinning

| Question | Answer | Source |
| --- | --- | --- |
| How does a user pin? | The **PIN PRESET** button, in two places: the page selection window (an action row above the page buttons, rightmost cell, next to PERFORMANCE) and the preset menu (rightmost cell of its action row). It toggles: tapping again unpins | UG p33-34 (screenshot), p71 (screenshot), p73 [V] |
| A gesture or hardware button? | No gesture. No command for buttons or MIDI Control is named; the UG names only Toggle Performance, Toggle Alt Mode, Open Preset Menu | UG p62, p66, p70, p74 [V]; a pin command: none documented |
| SysEx? | Read-only: `isPinned` per preset in `02 04` and in `02 08` | SX p19-21 [V]. No pin message in SX, FT or LX [V]. `04 08` is Load Preloaded preset (SX p36) |
| Lua? | Nothing | LX [V] |
| How many? | Not stated | - |
| What does a pinned preset do? | Keeps running in the background: responds to MIDI, runs Lua timers and callbacks, generates data pipe output | UG p32, p73 [V] |
| And an unpinned one that was loaded before? | Stays in memory but **suspended**: no MIDI, timers, callbacks or data pipes, until switched back to; switching back does not re-initialise it | UG p32, p72; LX p6 [V] |
| When does a pin end? | Unpinned with the button, or the slot gets a new preset uploaded | UG p73 [V] |
| How is it shown? | PIN PRESET blue with a light grey outline while the current preset is pinned; a small icon (three bars) at the top left of the preset's button in the preset selection | UG p32, p34, p73 (screenshots) [V] |
| Does a pin survive a reboot? | Not stated | - |

### 1.2 The performance page

| Question | Answer | Source |
| --- | --- | --- |
| What is it? | "an optional, extra page" of one preset that gathers references to that preset's controls, "without altering the original preset" | UG p68; PERF p1 [V] |
| Several presets combined? | **No.** "A Performance must always be associated with a preset"; it references "the preset's controls through their control and value Ids". Another preset contributes only as a data pipe source of a `dataPipe` value reference | PERF p1, p7-8 [V]. (Upstream's Electra Link has a "master performance" across presets, `src/Link/LinkRecords.h:426-441`; that is a second-panel view, not this page) |
| Where is it stored? | `performance.json` in the preset slot | SX p15, p29; FT p3 [V] |
| Format | `version` 1; `references`: each placed by `controlSetId` (1..3) and `potId` (1..12) - three rows of twelve - and either `controlId` (simple reference) or `valueRefs` (multi-reference, up to 16, `name` required, 14 chars); `groups` (`name`, `bounds`, `color`, `variant` default/highlighted, no `id`/`pageId`) | PERF p1-9 [V] |
| Simple reference | A linked copy mirroring type, variant, colour, current value, name, MIDI messages and Lua functions; value changes either side show on both | UG p68-69 [V] |
| Fixed layout | Position, size and visibility of a reference do not follow Lua changes to the original | UG p69 [V] |
| Multi-reference | "a new control" driving several values, each with a mode: `setValue` (maps the value's range onto the reference's 0..127), `modulate` (+`depth`: a positive offset on the unchanged base value, like Elektron macros), `dataPipe` (+`pipe {name, bankNumber 0..5, slot 0..11}`: the offset is the reference's value times the pipe's signal) | UG p69; PERF p4-8 [V] |
| How is it entered and left? | Swipe down from the centre of the screen; or a button assigned **Toggle Performance**; or PERFORMANCE in the page selection (shown when the preset has one). Leaving: the same swipe or button; back to the last preset page | UG p33-34, p70 [V] |
| How is it shown? | The bottom bar orange, page title "Performance" | UG p70 [V] |
| How is it edited? | Not in the web editor yet: write the JSON by hand and upload it over SysEx | UG p68 [V] |
| SysEx | `02 11 [bank slot]` → `01 11 json`; `01 11 json` uploads into the selected slot; FT commit type `performance`; `08 08` reload re-initialises it; `02 08` lists the slot's files | SX p15-17, p20-21, p29-30, p40; FT p7 [V] |
| Lua | Nothing | LX [V] |
| Remote Knobs | Its 6×6 grid takes the same Remote Knobs mapping as preset pages | UG p54, p68 [V] |

## 2. How this maps onto the per-preset contexts

What S2 gives (`docs/per-preset-contexts.md`, "Status by step"):
- `PresetContexts` with a foreground and pinned background contexts, at most 8
  (`Presets::MaxContexts`, `Model/Presets.h:65`), `Presets::pin/unpin` (`Presets.cpp:506-575`),
  the control port's `pin`, `unpin`, `contexts`, `lua SLOT …`.
- MIDI in fanned out to every context, pipes across contexts in one registry, per-context
  timer, schedule, transport, map pass; `BackgroundDelegate` for contexts off screen.
- Switching to a pinned slot resumes it (`onEnter` only); switching away from an unpinned
  preset ends it (`onLeave`, `onExit`, teardown).

Where the docs differ from S2 and the S4 plan:

| S2 / S4 as planned | The docs | Change |
| --- | --- | --- |
| An unpinned preset ends when left | It stays loaded, suspended (UG p32, p72; LX p6), and `onExit` is not called on a switch (LX p64) | A third context state, **suspended** (step P2) |
| S4: "running-presets list (UI window)" | No such window: the preset selection's pin icons are the list (UG p32) | Drop the window; the control port's `contexts` stays the tool for tests |
| S4: "`04 08` with a `pinned` document" | `04 08` is Load Preloaded preset (SX p36); pinning has no SysEx | Drop it. Read side: `isPinned`. Write side for hosts and tests: `08 13` with a pin command (ours, step P1) |
| `isPinned` in the slot info | also in `02 04`, which today lacks `current`, `hasLua`, `isPinned` (`Presets.cpp:67-90`) | both (P1) |
| (nothing) | An upload into a pinned slot clears the pin (UG p73) | P1 |

The performance page is per context: each context's `Preset` gets an optional `Performance`
(model), and the page is drawn only for the foreground. Background contexts need no view of
it, but a `dataPipe` reference in a background context's performance has no effect while the
page is not shown [I: the docs do not say whether macros act off screen; a macro only moves when
its knob or Remote Knob moves, and a data pipe modulation needs the reference's value, which
is kept by the context either way].

## 3. What each layer needs

### 3.1 Firmware (`firmware-mk1/apps/controller`)

**Pinning**
- `Windows/PageSelection.cpp`: an action row with PERFORMANCE (cell 5, orange, only when the
  foreground has a performance) and PIN PRESET (cell 6, blue with outline when pinned).
  `Windows/PresetFunctions.cpp`: PIN PRESET in its action row.
- `Windows/PresetSelection.cpp`: `PresetButton` (`Components/PresetButton.cpp`, which already
  paints a three-bar mark at the top left through `setFlag`, unused today) for the twelve
  slots, flagged for pinned slots.
- `Model/Presets.cpp`: `isPinned(slot)`; `02 04` with `current`, `hasLua`, `isPinned`; `02 08`
  with `isPinned` and `files`; the pin cleared when the slot's preset file is replaced
  (`01 01`, staged commit, `05 01`/`05 08`: `Controller::handleStagedFilesApplied`,
  `handleCtrlFileRemoved`, `ControllerApp.cpp:158-208`).
- `Api/Commands.inc`: `togglePinPreset` (our name; `COMMANDS.md`), so buttons, `midiControl`,
  `08 13` and `commands.run` reach it.
- Suspension (P2): `PresetContext` gets `state` = foreground | pinned | suspended. Suspended
  contexts are skipped by the MIDI dispatchers (`installMidiDispatch`), `runScheduled`,
  the timer tasks, `pipe_run` for their subscriptions and sends, the map pass. Resume:
  `onEnter`, no reload. End (`onExit`): reload, removal, upload, eviction. Eviction: the
  least recently shown suspended context when a new one would exceed the cap.

**Performance**
- `Model/Performance.{h,cpp}`: parse `performance.json` (references, value references, groups),
  validate against the preset (unknown control or value ids: logged and skipped), keep it in
  the context.
- Storage: one file per slot beside the preset, in our flat naming (e.g. `ctrlv2/pNNN.prf`
  next to `pNNN` preset and Lua; `System::context` gets a `formatPerformanceFilename`).
- `Api/SysexApi.cpp`: `02 11 [bank slot]`, `01 11` (to the selected slot); `src/Midi/
  FileTransfer.cpp`: type `performance` for `slots`; `02 34 slots` lists it; `08 08`
  re-reads it.
- `Windows/PerformanceView.{h,cpp}`: a page view built from the performance, not from
  `pages[]` (the preset's pages stay 1..12). For a simple reference, a **clone** `Control`
  owned by the performance: same type, variant, colour, name, values and messages, placed at the
  reference's cell; its values register in the context's parameter map as further
  destinations of the same entries, so both copies follow every change with no new sync code.
  Clones must not run the value `function` a second time (the map calls the function of every
  destination with Lua, `ParameterMap.cpp:726`): a "reference" flag on the clone's values. A
  Custom control's clone dispatches paint, touch and pot callbacks under the original id
  (`ContextState::callbacks`).
- Multi-references: a macro control per reference (a fader, 0..127, the reference's name
  [I: its look is not documented]) whose changes drive the targets:
  - `setValue`: the target's `ControlValue::setValue` through the path `14 55` uses (MIDI out,
    functions, formatters);
  - `modulate`: `ParameterMap` modulation (`parameterMap.modulate`'s C side): sent, not
    stored, re-applied when the base value changes, removed when the macro returns to 0;
  - `dataPipe`: a native subscription in the pipe registry (`luaPipe.cpp`: a C sink beside
    the Lua ones), the sample times the macro's value applied as modulation on each sample.
    PERF counts bank and slot from 0; our registry from 1.
- Navigation: `togglePerformance` in `Commands.inc`; `MainWindow` remembers the last preset
  page and returns to it; `Components/BottomBar.cpp` orange with "Performance" as the page
  name; control sets work on the performance page as on a page.
- Gestures (P6): a downward swipe on the page view classified by its x third (UG p30: the
  status bar's dotted marks show the zones): centre toggles the performance page, left opens
  the preset menu, right the main menu (absent: open the preset selection until there is one
  [I]); an upward swipe the bottom menu.

**Lua:** nothing documented for either feature. Our extensions stay optional and come last
(e.g. `preset.isPinned()`).

### 3.2 Host (`host/`)

- Control port: `contexts` prints `suspended` too; `pin`/`unpin` unchanged. No new command
  is needed for the performance page: tests use `08 13 togglePerformance` over `vmidi`, the
  `button` commands with a configured button, or a `winput` drag for the swipe.
- `--pin SLOT` unchanged.
- `tools/mkcard.sh` and `--load`: accept a performance file beside a preset
  (`--perf FILE`, or `NAME.performance.json` next to `NAME.epr`) so fixtures can be loaded
  without SysEx.

### 3.3 Qt front end (`host/qt`)

The mk2 has no pin or performance button on the panel (UG p1-2: six buttons, all assignable);
both are on-screen buttons the firmware draws. A mouse drag on the screen already reaches the
firmware as touch down, moves and up, which is all a swipe needs. Optional: a keyboard shortcut
that sends `togglePerformance` (README's input table), clearly marked as an emulator
convenience.

### 3.4 Tests

| Test | Covers |
| --- | --- |
| `tests/pinning.sim` | tap PIN PRESET in the page selection and the preset menu (by coordinates), the icon in the preset selection (screenshot), `02 04`/`02 08` `isPinned`, `08 13 togglePinPreset`, an upload into the pinned slot clearing the pin |
| `tests/contexts.sim` (extended) | suspension: a left preset keeps its Lua globals and page, gets no MIDI, timer ticks or pipe deliveries while suspended, `onEnter` on return, no `onExit` on a switch; eviction at the cap calls `onExit` |
| `tests/clean-switch.sim` (adjusted) | held notes on suspension (the safety net stays: sounding notes are released when a context is suspended [I]) |
| `tests/performance-file.sim` | `01 11`/`02 11` round trip, staged commit of type `performance`, `02 08` `files`, `08 08` reload, a reference to a missing control skipped |
| `tests/performance.sim` (fixture `tests/fixtures/performance/`) | toggling by command and button, bottom bar orange (pixel), return to the last page, a knob turn on a reference changes the original (`02 41`, `7E 63`), incoming MIDI shows on both, Lua `setBounds`/`setVisible` on the original leave the reference in place, the value function runs once |
| `tests/performance-macro.sim` | `setValue` mapping onto the target range, `modulate` sends a modulated value without changing `02 41`'s stored value and re-applies on a base change, `dataPipe` from a pinned sender (the `tests/fixtures/pipes` sender) produces CC output |
| `tests/realworld.sh` | Euclidean switched away and back keeps its pattern and running state (suspension) |

## 4. Steps

Effort in agent-hours including the suites, as in `docs/per-preset-contexts.md` §9 [I]. Each
step lands on its own; P3-P5 are in order, the rest independent.

| Step | Change | Done when | Effort |
| --- | --- | --- | --- |
| **P0** docs | `SYSEX-API.md`: drop "`04 08` with a `pinned` document", fix the capture codes; `per-preset-contexts.md` S4 replaced by a pointer here; `TODO.md`: the MESSAGE/LOGIC item closed (they are Custom controls, `docs/mk2-docs-gaps.md` §6) | the three files say what the v4.0 docs say | 0.5 |
| **P1** pin from the screen | PIN PRESET in the page selection and preset menu; pinned icon in the preset selection; `isPinned`, `current`, `hasLua` in `02 04`, `isPinned` and `files` in `02 08`; upload clears the pin; `togglePinPreset` command; `7E 05` after a pin change [I] | `tests/pinning.sim` passes; the other suites unchanged | 6-9 |
| **P2** suspended contexts | the suspended state; dispatch, ticks, pipes and timers skip it; resume without reload; `onExit` only on reload, removal, upload, eviction; cap and LRU eviction (cap raised, e.g. 16 [I]); `LUA-API.md` lifecycle rewritten; `contexts` shows it | extended `contexts.sim` and `realworld.sh` pass; ASan clean | 8-12 |
| **P3** performance file | `Model/Performance`, per-slot file, `02 11`/`01 11`, FT type `performance`, `08 08`, `--perf` on the host | `tests/performance-file.sim` passes | 5-7 |
| **P4** performance page, simple references | `PerformanceView` with clone controls and groups, `togglePerformance`, PERFORMANCE button, orange bottom bar, return to the last page, single function call, Custom control clones; `02 52` describes the performance page while shown (ours, flagged `"performance":true` [I]) | `tests/performance.sim` passes with screenshots | 12-16 |
| **P5** multi-references | macro controls; `setValue`, `modulate`, `dataPipe` with a native pipe sink | `tests/performance-macro.sim` passes | 8-12 |
| **P6** gestures and the preset menu | swipes down (left/centre/right) and up; the preset menu's mk2 actions (SEND CONTROLS, SET DEFAULTS, SET ALL DEFAULTS, RANDOMIZE, PIN PRESET; keeping REQUEST and RESTART somewhere reachable) | a `# window` sim drags each swipe; screenshots of the preset menu | 5-7 |
| P7 (later) | pins kept across a reboot (if wanted), Remote Knobs on the performance page, Lua extensions | as specified then | - |

Totals [I]: **P0-P6 ≈ 45-64 h**; the pin button alone (P0-P1) ≈ 7-10 h; the performance page
usable with simple references (P3-P4) ≈ 17-23 h.

## 5. Open questions

The docs leave these open; the choice made in the plan is in brackets.

1. **How many presets can be pinned**, and how many suspended ones the mk2 keeps (memory)?
   [a cap with LRU eviction of suspended contexts; pinned ones are never evicted]
2. **Does a pin survive a reboot?** [no, until someone checks a unit; P7]
3. **What happens to held notes and a running internal clock on suspension?** The docs say only
   that timers and callbacks pause. [release sounding notes, keep the clock's state, send no
   Stop]
4. **Does `01 01` delete the slot's `performance.json`, `devices.json`, `data.json`?** Only
   the pin is said to be cleared. [keep them; references to missing controls are skipped]
5. **Size of a reference on the performance page** (an envelope or XY pad spans 2×2 on its
   page). [one cell, `slotToBounds`]
6. **Look and range of a multi-reference** ("a new control"). [a fader, 0..127, white]
7. **`modulate` and `dataPipe` arithmetic:** the unit of `depth` (LX: 0..100 for
   `parameterMap.modulate`), whether `dataPipe` takes a `depth` (PERF: no; SX example: a
   `depth` on a `setValue`), the pipe signal's range (Send LFO sends -1..1), what is held when
   the sender stops. [`parameterMap.modulate(value/127 × signal, depth or 100)`; the last
   modulation is kept until the macro moves]
8. **Do mirrored name and colour follow Lua changes to the original?** UG lists them among the
   mirrored properties and exempts only position, size and visibility. [follow]
9. **Page events while the performance page is shown:** `7E 06` (page 0..11), Lua
   `pages.getActive()`, `events.onPageChange`. [no `7E 06`; `getActive` answers the last preset
   page]
10. **Do macros act while their preset is in the background?** [only the values they already
    set stay; data pipe modulation runs only for the foreground's performance]
11. **The mk2's name for a pin command** in `hardware.buttons`/`midiControl` (if any). [ours:
    `togglePinPreset`; renamed if a configuration from a unit shows another]
12. **Pinning the preset on screen when the cap is reached.** [refused with a message in the
    bottom bar and the log]
