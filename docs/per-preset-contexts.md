# Per-preset contexts: design and effort

Status (2026-11-23): **S0, S1 and S2 done** (firmware `8112e68`, `1ea77d6`, `feb3ac3`;
"Status by step" at the end); S3, S4 open. Below, the analysis as written before building. The goal: data pipes between presets in **one
process**, with several presets in memory as on the mk2 ("each preset slot has its own Lua
state"; a pinned preset "keeps its own parameter map and Lua state"), replacing the second
process per pinned preset (`--pin`, being dropped). This is option B of `docs/architecture.md`
§3, refining its steps S0–S4. Related: `docs/mk2-lua-gaps.md` "Data pipes", `TODO.md`.

Marks: **[V]** seen in the code (file:line, firmware paths relative to `firmware-mk1/`, host
paths relative to the repository); **[C]** counted by the compiler or a script (method given);
**[E]** estimated; **[I]** inferred from mk2 documentation, not verifiable here.

How the counts were made:
- **Uses of the global `L` [C]:** in a scratch copy the global was renamed (`luabridge.cpp:30`,
  the three `extern lua_State *L;` in `src/Lua/luaIntegrationBase.h:38`,
  `src/Lua/luaExtensionBase.h:52`, `src/System/TaskCollectGarbage.cpp:31`) and the whole host
  build compiled with `ninja -k 0`. Every "'L' was not declared" is a function that uses the
  global (g++ reports an undeclared name once per function): **91 functions in 26 files**. A
  script counting the `L` tokens from that line to the end of each function gives **≈368 uses**.
- **Globals and statics [C]:** `nm --defined-only` on the objects of that build (data symbols,
  `B/b/D/d`).
- **Bindings [C]:** every `int f(lua_State *L) { … }` in `src/Lua/*.cpp` and
  `apps/controller/src/Lua/*.cpp` (**349**), and which of them name a per-preset global in
  their body (**126**; helpers called from a binding are not followed, so the real number is
  somewhat higher, ≈150 [E]).
- `luaDelegate`, `parameterMap`, `luaPreset`: grep, comments excluded, `apps/link` (another app,
  not built) excluded.

---

## 1. Inventory: global state that is per preset

### 1.1 Summary table

| # | State | Where [V] | Uses | Must become |
| --- | --- | --- | --- | --- |
| 1 | Lua state `L` | `src/Lua/luabridge.cpp:30` `lua_State *L = System::L;` (a separate global, initialised from `System::L` before `System::L` is ever set; `System::L`, `src/System/System.cpp:74`, is otherwise unused). Created in `Presets::runPresetLuaScript` (`apps/controller/src/Model/Presets.cpp:404`, `L = initLua()`), closed by `closeLua()` (`src/Lua/luaExtensionBase.cpp:143`) | 91 functions / ≈368 uses outside bindings [C] (§1.2); bindings use their parameter `L` | per context (`ctx.L`); the global goes |
| 2 | `luaDelegate` (`MainDelegate*` = `MainWindow`) | defined `apps/controller/src/Lua/luaExtension.cpp:147`, set `apps/controller/src/ControllerApp.cpp:18` | 59 calls [C]: 50 in bindings, 4 in `Model/ControlEvents.cpp`, 5 in `host/bsp/hostcontrolset.cpp` (§1.3) | per context: a model-side delegate per context, with a view attached only to the foreground (§4.3) |
| 3 | `parameterMap` | `apps/controller/src/Model/ParameterMap.cpp:38`, `extern` in `ParameterMap.h:560` | ≈95 lines outside its own file [C]: 29 in bindings, ≈66 in model/MIDI/UI (§1.4) | per context (member of the context); UI code uses the foreground's |
| 4 | `luaPreset` (`Preset*`) | `luaExtension.cpp:145`, set `Presets.cpp:401` | 54 lines [C]: ≈32 in bindings, 17 in `Model/ControlValue.cpp`, 1 `ValueText.cpp`, 1 `Presets.cpp` | per context (`ctx.preset`); `ControlValue` needs its owner (§4.2) |
| 5 | `luaPresets` | `luaExtension.cpp:146` | 0 uses (defined only) [C] | delete |
| 6 | The model: `Controller::model` → `Model::presets` → `Presets::preset` (one `Preset`), `Model::currentPreset` is a reference to it | `ControllerApp.h:73`, `Model/Model.h:14,20,22`, `Model/Presets.h:51` | held by reference in `MainWindow` (`Windows/MainWindow.h:384-385`, 55 uses of `preset.`/`model.` in `MainWindow.cpp`), `Midi` (`Midi/Midi.h:167`, `Midi(model.currentPreset)`, `ControllerApp.h:20`), `MidiLearn` (`Midi/MidiLearn.h:22`), `valueEvents.setPreset` (`ControllerApp.cpp:59`) | `Presets` keeps the slot list and navigation (shared); the loaded `Preset` moves into the context; the references become rebindable pointers |
| 7 | Display memory: `Hardware::memory.stringPool` (`VramStore`), `bitmapPool` (`BitmapPool`) | `src/Hardware/Memory.h:36-45`; both reset on every preset end, `Presets.cpp:299-300` | handles in `Control` (name), `ControlValue` (label), `Group`, `ListDataItem` (≈20 sites) | shared, but reset only when no context but the new one is alive (§4.4) |
| 8 | Control callbacks registry (paint/touch/pot/potTouch/switch) and the cached `Control` userdata | `Lua/luaCallbacks.cpp:33` `callbacks` (by control id), `:39` `functionsRef` (a table in the registry of `L`), `:40` `uses`; cache in `luaControl.cpp:31-68` | 5 hooks in `luaHooks.cpp:232-317`, `pushControlInstance` from 5 files | per context (functions live in that state's registry; the C index must too) |
| 9 | Control events (from the preset file) | `Model/ControlEvents.cpp:36` `std::map<uint16_t, Entry> entries`; `callLua` uses global `L` (`:50-53`) | foreground UI input | per context |
| 10 | `pipe` | `Lua/luaPipe.cpp:85-94`: `pipes[16]`, `subscriptions[32]` (each holding a `functionRef` into the registry of the state that subscribed), `ownBank/ownSlot`, `delivering` | 7 bindings, `pipe_run`, `pipe_reset`, `pipe_setOwner` | one registry shared by all contexts, each pipe/subscription tagged with its context (§6) |
| 11 | `schedule` / `whenNotes` | `Lua/luaSchedule.cpp:32` `scheduler`, `:33` `noteTriggers`, `:34` `heldNotes`, `:37` `dispatchNotes` | 7 bindings, `schedule_run`, `schedule_onMidiMessage` (uses global `L`, `:648-682`), `schedule_reset` | `scheduler`, `noteTriggers` per context; `heldNotes` (keys down on the inputs) shared |
| 12 | `midi.at` held sends | `src/Lua/luaMidi.cpp:46-47` (`holding`, `holdUntil`: transient per call), `:61-62` `held[256]`, `heldCount`; `MidiOutput::hold` hook | `midi_sendDue`, `midi_resetPending` (`:188`, flushes **all** held note-offs) | one queue (it is the merged output), each entry tagged with its context; `resetPending(ctx)` |
| 13 | Transport | `src/Lua/luaTransport.cpp:87` `internalClock` (tempo, outputs, owed callbacks), `:94` `source`, `:98` `pulseTimes` (getBpm); `transport.enable` writes the six `MidiInputCallback` clock pointers (`:190-205`) | 16 bindings, `transport_run(L)`, `transport_tick()` (timer, `TaskRunScheduled.cpp:44`), `transport_reset()` | per context (each script arms its own clock today, `transport_reset` sends `Stop`); a shared clock is a later choice (§5.4) |
| 14 | `timer` | one scheduler task `SystemTasks::taskRunTimer` (`src/System/SystemTasks.cpp:45`, enable/interval `:145-167`); `runTimer()` → `timer_runCallback(L)` (`TaskRunTimer.cpp:27`); `static uint32_t lastTick` (`luaTimer.cpp:119`) | 7 of 8 timer bindings; `Presets::reset` disables it (`Presets.cpp:268`) | per context: period, enabled, `lastTick`; one 1 ms pass runs the due ones |
| 15 | MIDI callbacks `midi.onX` | 22 static function pointers `MidiInputCallback::on…Callback` [C]; set by `assignLuaCallbacks()` (`Midi/MidiCallbacks.cpp`, 17 `luaLE_functionExists` probes) after the main chunk, cleared by `resetMidiCallbacks()` (`:105`); the Lua functions themselves are looked up by name in `_G` on every call (`luaLE_getModuleFunction`, `luaIntegrationBase.cpp:228`) | dispatch `TaskReadMidi.cpp:279` `runOptionalCallbacks` | the Lua side is per state already; the C pointers become per-context flags and a dispatcher that walks the contexts |
| 16 | Lifecycle flag | `Lua/luaPreset.cpp:27` `static bool entered` | `onEnter/onLeave` | per context |
| 17 | `SysexBlock`s owned by scripts | `src/Lua/luaSysexBlock.cpp:48` `ownedBlocks`; `closeLua()` calls `sysexBlock_releaseAll()` (`luaExtensionBase.cpp:150`) | — | per context (closing one state must not free another's blocks) |
| 18 | `persist`/`recall` file | per state already: `mk2_bindDataFile(L, …)` stores `electra.dataFile` in the registry (`Lua/luaMk2.cpp:1135-1149`, called `Presets.cpp:408`), **but** `dataFilename()` reads it through the global `L` (`luaMk2.cpp:785-797`) | 4 bindings | pass the binding's `L` (a one-line fix; today a background script's `persist()` would write the foreground's file) |
| 19 | Snapshots | `MainWindow::snapshots` (`MainWindow.h:386`), initialised per project id at a switch (`MainWindow.cpp:971`); `snapshots.*` bindings go through `luaDelegate` (`luaMk2.cpp`, 6 calls); `Snapshots.cpp:216,230`, `Snapshot.cpp:80` load/save the global `parameterMap`; `snapshots_onLoad` uses global `L` (`luaMk2.cpp:580-600`) | UI window + 6 bindings | per context (project id, map); the snapshot window acts on the foreground |
| 20 | Event subscriptions, control port | `MainWindow.h:456-457` `controlPort`, `subscribedEvents` (`events.subscribe`, `events.setPort` via delegate) | 2 bindings | per context (so a preset's subscription survives going to the background and back); only the foreground's events fire |
| 21 | Info text, current page, control set, row, selection | `MainWindow` members (delegate getters/setters) | `info`, `pages`, `surface` bindings (≈15) | page/info stored per context (shown when it comes forward); row/selection foreground only |
| 22 | Value-change events (7E 63) | `Model/ValueEvents.cpp:20` `valueEvents`, `setPreset(&model.currentPreset)`; fed by the map's `onChange` (`ControllerApp.cpp:60-84`) | — | foreground only |
| 23 | The map's change hook and its processing task | `parameterMap.onChange` lambda captures `this->midi`, calls `parameterMap_onChange` if `L` (`ControllerApp.cpp:60-84`); `ParameterMap::enable` binds `InstanceCallback<void(void)>::callbackFunction` (a **static**, `ParameterMap.cpp:646`) to its own `repaintParameterMap`; `enable/disable` are called by `PageView` (`Windows/PageView.cpp:66,82`) | — | per context lambda and task; decoupled from the page view (§4.1) |
| 24 | Patch requests | `Midi.cpp` `patchRequests` (global queue, by device id) | `runUserTask` (`ControllerApp.cpp:244-257`) | tag with the context |
| 25 | `CustomValueIds`, `ComponentTable` | `Model/CustomValueIds.cpp:45,47`, `ComponentTable.cpp:33`: keyed by `Control*` (multi-instance safe) **but** `Preset::reset` clears both wholesale (`Preset.cpp:84-85`) | — | clear by owner (or move into `Preset`) |
| 26 | `lua_windowRepaintEnabled` | `src/Lua/luaWindow.cpp:32`, toggled around the main chunk (`luaExtensionBase.cpp:205,210`) | `window.*` | foreground only; a background main chunk must not toggle it |
| 27 | `luaCommandManager` | `ControllerApp.cpp:24` | `commands.run` (1 binding) | shared, but a background context may run only preset-level commands (§4.3) |
| 28 | Shared and fine as they are | `MidiOutput` (static `outgoingQueue`, `hold`), `MidiRouter`, `Hardware::*`, `System::repaintManager/windowManager/tasks`, `Preset::controlNotFound` etc. (sentinels), `Control::nameBuffer`/`ControlValue::labelBuffer` (scratch, one thread), the lazy-global tables (`luaLazyGlobals.cpp:46-47`, configuration), `paintingCustomControl` (`luaGraphics.cpp:35`, paint is foreground only), `CommandManager::handlers` | — | shared [V] |

### 1.2 Functions using the global `L` (compiler list, 91) [C]

Grouped by what they are; each must get its context explicitly (§3):

| File | Functions | Kind |
| --- | --- | --- |
| `apps/controller/src/Midi/MidiCallbacks.cpp` (18) | `onMidiClock` … `onMidiMessage`, `midi_onTwoBytesWithChannel`, `midi_onThreeBytesWithChannel`, `onMidiSysex` | MIDI in → Lua |
| `apps/controller/src/Lua/luaHooks.cpp` (14) | `runFormatter`, `runFunction`, `runTemplateFunction`, `pushCallback`, `call`, `runKnobCallback`, `runTouchCallback`, `pushUserFunction`, `popUserFunction`, `getUserFunctionName`, `runUserFunction` | values, templates, Custom control callbacks, user functions |
| `apps/controller/src/Lua/luaPreset.cpp` (8) | `runLifecycleFunction`, `preset_onLoad`, `preset_onReady`, `preset_onExit` | lifecycle |
| `src/Lua/luaTransport.cpp` (6) | `transport_onMidiClock/Start/Stop/Continue/SongSelect/SongPosition` | MIDI clock → Lua |
| `src/Lua/luaExtensionBase.cpp` (4) | `closeLua`, `loadLuaModule`, `runLuaFunction`, `runLuaString` | state life, main chunk, SysEx Lua |
| `apps/controller/src/Windows/MainWindow.cpp` (4) | `switchPage` (203), `sendPotTouchEvent` (1450), `flushSurfaceEvents` (1562, 1574) | UI events → Lua (foreground) |
| `apps/controller/src/Model/Presets.cpp` (4) | `reset` (262, 276), `runPresetLuaScript` (390, 394) | teardown and load |
| `apps/controller/src/Lua/luaMk2.cpp` (4) | `snapshots_onLoad` (582, 585), `dataFilename` (787, 790) | snapshots, persist |
| `apps/controller/src/Lua/luaEvents.cpp` (3) | `events_onPageChange`, `events_onPotTouch`, `events_onUsbHostChange` (the last has no caller [V]) | UI events |
| `apps/controller/src/Lua/luaSchedule.cpp` (3) | `schedule_onMidiMessage` | whenNotes |
| `apps/controller/src/Midi/Midi.cpp` (3) | `runLuaFunction` (305), `processResponse` (658), `requestAllPatches` (744) | SysEx templates, patch |
| `ControllerApp.cpp` (2) | `initialise` (79, the map's onChange), `runScheduled` (236) | ticks |
| `luaPatch.cpp` (2), `Model/ControlEvents.cpp` (2), `Model/ControlValue.cpp` (2) | `runOnResponse`, `runOnRequest`; `callLua`; `callFormatter`, `callFunction` | patch; control events; value Lua |
| 1 each | `luaIntegrationBase.cpp` (`luaLE_functionExists` 206, `luaLE_getModuleFunction` 230), `luaParameterMap.cpp:245` `parameterMap_onChange`, `luaPage.cpp:318` `pages_onChange`, `luaSurface.cpp:66`, `luaIntegration.cpp:26` `luaLE_pushDevice`, `luaExtension.cpp:141` `loadLuaLibs`, `ValueText.cpp:26`, `ParameterMap.cpp:710` (onReady), `TaskRunTimer.cpp:27`, `TaskProcessSysex.cpp:297` (SysEx execute), `TaskCollectGarbage.cpp:35` | |

Bindings that receive `L` but call a helper using the global (e.g. `luaLE_getModuleFunction(module, fn)` without a state, `luaLE_functionExists`) pick the wrong state silently once there are two; the compile trick finds those helpers too.

### 1.3 `luaDelegate` by binding file [C]

| File | Calls | Methods |
| --- | --- | --- |
| `Lua/luaControl.cpp` | 10 | `setControlVisible/Name/Colour/Variant/Pot/Bounds/Slot`(×2), `setActiveValue`, `getActiveValueId` |
| `Lua/luaMk2.cpp` | 9 | `getCurrentProjectId`(×2), `load/save/remove(×2)/swapSnapshot(s)`, `setControlValueLabel`(×2) |
| `Lua/luaPage.cpp` | 8 | `switchPage`, `switchControlSet`, `getCurrentPageId`, `getCurrentControlSetId`, `getControlSetForPage`, `setPageName`, `pageViewChanged`, `refreshControlSetIndicator` |
| `Lua/luaGroup.cpp` | 8 | `setGroupLabel/Colour/Visible/Bounds/Slot/HorizontalSpan/VerticalSpan/Variant` |
| `Lua/luaValue.cpp` | 6 | `setControlValueLabel`(×2), `setControlValueMin/Max/Range/Overlay` |
| `Lua/luaSurface.cpp` | 4 | `setRow`, `getRow`, `selectControl`, `getSelectedControl` |
| `Lua/luaInfo.cpp`, `luaEvents.cpp` | 2 + 2 | `set/getInfoText`; `setControlPort`, `setSubscribedEvents` |
| `Lua/luaPatch.cpp` | 1 | `requestAllPatches` |
| `Model/ControlEvents.cpp` | 4 | `switchPage`, `openDetail`, `getCurrentProjectId`, `loadSnapshot` (UI-driven) |
| `host/bsp/hostcontrolset.cpp` | 5 | row, page, control set, selection (the surface's mirror, foreground) |

`MainDelegate` has 115 virtual methods (`Delegates/MainDelegate.h`); the bindings use **≈45 distinct ones**. Each of them in `MainWindow` is "find the control in `preset`, change the model, then refresh the view", e.g. `MainWindow::setControlValueMin` (`MainWindow.cpp:630-642`): `preset.getControl`, `controlViewChanged` (7E 62), `controlValue.setMin`, `refreshControl`.

### 1.4 `parameterMap` outside its own file [C]

- Bindings (29): `luaParameterMap.cpp` 16, `luaMessage.cpp` 8, `luaValue.cpp` 2, `luaMk2.cpp` 2, `luaExtension.cpp` 1.
- Model and MIDI (≈42): `Midi/Midi.cpp` 17 (all MIDI-in `setValue`s, template variables), `Model/Presets.cpp` 14 (load, reset), `Model/Control.cpp` 5, `Snapshots.cpp` 2 + `Snapshot.cpp` 1, `ValueEvents.cpp` 1, `ControlValue.cpp` 1, `ControllerApp.cpp` 2.
- UI (≈24): `MainWindowSurface.cpp` 5, `PadControl.cpp` 5, `ParameterMapWindow.h` 4, `ControlComponent.cpp` 4, `PageView.cpp` 2, `MainWindow.cpp` 2, `ListControl.cpp` 1, `ListButtonControl.cpp` 1, `SysexApi.cpp` 1 (`02 41`, `sendMap`).

Methods used: `setValue` 27, `getValue` 12, then ≈30 others once to four times.

### 1.5 MIDI routing and device ownership today [V]

`TaskReadMidi.cpp:246-262`: every incoming message goes (1) to `DeviceManager` →
`Controller::handleIncomingMidiMessage` (`ControllerApp.cpp:110-129`: MIDI control API, MIDI
learn, else `midi.process`), (2) to `runOptionalCallbacks` (`TaskReadMidi.cpp:279`: the Lua
`midi.onX`/`transport.onX` through the static pointers; `transport_noteClock` for `getBpm`),
(3) to `onAnyMessageCallback` = `schedule_onMidiMessage` (held notes, `whenNotes`).
`Midi::process` (`Midi.cpp:328-375`) finds the device by port and channel
(`Preset::devicesByPortChannel`, `Preset.h:278`) in the one preset, and writes the map with
`Origin::midi`. Non-channel messages (start/stop/tune/SPP/SysEx) go to device `0xff` or to the
SysEx response matcher. MIDI out: every path ends in `MidiOutput` (static queue, timer-driven
since R5), so output is merged by construction.

### 1.6 The UI side that reads the model [V]

`MainWindow` (`preset` reference, 55 uses), `PageView` (built per page from the preset, enables
the map's processing task), the components (hold `Control*`, `ComponentTable`), the detail
windows, `ParameterMapWindow` (registered with the map), `PresetSelection`, `SnapshotsView`,
the bottom bar (info text), the surface state (`MainWindowSurface.cpp`). All of it is
foreground-only; it is rebuilt when the foreground changes (§7).

---

## 2. How bindings find their context

### 2.1 Options

| | `lua_getextraspace` | registry key | thread-local "current context" |
| --- | --- | --- | --- |
| Lookup | one load: `*(PresetContext **)lua_getextraspace(L)` | `lua_rawgetp(L, LUA_REGISTRYINDEX, &key)`, a hash lookup and a push/pop per call | one load |
| Available | `LUA_EXTRASPACE` is `sizeof(void *)` (`lib/lua/luaconf.h:747`), the macro `lib/lua/lua.h:360` [V] | always | always |
| Coroutines | `lua_newthread` copies the main thread's extra space (`lib/lua/lstate.c:306-308`) [V]: a binding called from a coroutine finds the right context | shared registry: works | works |
| Script tampering | not reachable from Lua | `debug.getregistry()` reaches it (`debug` is a lazy global, `luaExtensionBase.cpp:113`) | not reachable |
| Wrong-context risk | none: the state is the key | none | high: must be set and restored around every C→Lua entry (≈20 entry kinds, §3) and across re-entry (`helpers_delay`, `luaHelpers.cpp:76-87`, runs the main loop while a binding is on the stack, so another context's callbacks run inside it). A missed site silently acts on the wrong preset, today's bug class |
| C code with no `L` (model, MIDI dispatch) | does not help | does not help | helps, but hides the dependency |

### 2.2 Recommendation

- **Bindings: `lua_getextraspace`.** `initLua(PresetContext *)` writes the pointer once.
  `PresetContext &ctx(lua_State *L)` is an inline one-liner.
- **C → Lua: the context is an explicit parameter** (`runFormatter(ctx, …)`,
  `preset_onLoad(ctx)`, `timer_runCallback(ctx)`). The dispatchers (MIDI in, ticks, map
  processing) iterate the contexts; UI code passes `contexts.foreground()`.
- **Model code that reaches Lua** (`ControlValue::callFormatter/callFunction`) gets the context
  from its owner: the `ParameterMap` (one per context) passes it down in
  `repaintLookupEntry`, and the UI passes the foreground (§4.2).
- A thread-local `currentContext` only as a **debug assertion** in `ctx(L)` (does the state's
  context equal the one the dispatcher entered?), not as the lookup.

### 2.3 A converted binding

`luaValue.cpp:94-110`, before [V]:

```cpp
int value_setMin(lua_State *L)
{
    lua_settop(L, 2);
    ControlValue *value = getControlValue(L, 1);
    int valueMin = luaL_checkinteger(L, 2);
    if (value) {
        Control *control = value->getControl();
        if (control) {
            luaDelegate->setControlValueMin(
                control->getId(), value->getHandle(), valueMin);
        }
    } else {
        return (luaL_error(L, "failed: not a valid value"));
    }
    return (0);
}
```

After (S0 shape; `ctx.delegate` is the context's model-side delegate, §4.3):

```cpp
int value_setMin(lua_State *L)
{
    lua_settop(L, 2);
    ControlValue *value = getControlValue(L, 1);
    int valueMin = luaL_checkinteger(L, 2);
    if (value) {
        Control *control = value->getControl();
        if (control) {
            ctx(L).delegate->setControlValueMin(
                control->getId(), value->getHandle(), valueMin);
        }
    } else {
        return (luaL_error(L, "failed: not a valid value"));
    }
    return (0);
}
```

Likewise `luaParameterMap.cpp:57` `parameterMap.setValue(…)` → `ctx(L).map.setValue(…)`, and
`luaControl.cpp:93` `luaPreset->getControl(controlId)` → `ctx(L).preset.getControl(controlId)`.
The context itself:

```cpp
struct PresetContext {
    uint8_t bank, slot;               // the slot it was loaded from
    lua_State *L = nullptr;
    Preset preset;                    // pools inside (Preset.h:284-285)
    ParameterMap map;
    ContextDelegate delegate;         // model ops; view != nullptr only in the foreground
    Midi midi;                        // sends with this preset's devices
    ControlCallbackRegistry callbacks;// was luaCallbacks.cpp:33-40
    ControlEventTable controlEvents;  // was ControlEvents.cpp:36
    ScheduledFunctions schedule; NoteTriggers noteTriggers;
    TimerState timer;                 // period, enabled, nextDue, lastTick
    TransportState transport;         // internal clock, source, owed callbacks, getBpm
    uint32_t midiHandlers;            // which midi.onX exist (was the static pointers)
    std::set<SysexBlock *> sysexBlocks;
    bool entered = false, pinned = false;
    uint8_t pageId, controlSetId; char infoText[…]; uint8_t subscribedEvents, controlPort;
};
inline PresetContext &ctx(lua_State *L)
{
    return (**static_cast<PresetContext **>(lua_getextraspace(L)));
}
```

### 2.4 Size of the conversion [C/E]

| Item | Count |
| --- | --- |
| Bindings that touch a per-preset global directly | 126 of 349 [C] (by kind: delegate 47, `parameterMap` 20, `luaPreset` 18, transport state 12, `System::tasks` timer 10, `midi.at` held 10, pipes 3, schedule 3, callbacks 3, `MidiInputCallback` 3, repaint 3, commands 1); ≈150 with helpers [E] |
| Mechanical replacements in bindings | ≈110 sites (50 delegate + 29 map + ≈32 `luaPreset`) [C] |
| Non-binding functions using the global `L` | 91 [C], each gains a context parameter or takes it from its object |
| `parameterMap` uses outside bindings | ≈66 [C] (MIDI and model → the context's map; UI → the foreground's) |
| Module-state moves | 10 files (`luaPipe`, `luaSchedule`, `luaTransport`, `luaTimer`, `luaMidi` held, `luaCallbacks`, `ControlEvents`, `luaPreset`, `luaSysexBlock`, `MidiCallbacks`) |

A check that keeps it honest: after S0, the global `L`, `luaDelegate` and `luaPreset` are
removed, so any forgotten use fails to compile (the same trick used for the counts above).

---

## 3. Callbacks into Lua from C

| # | Call | Entry [V] | Context to use | How it gets it |
| --- | --- | --- | --- | --- |
| 1 | main chunk | `executeElectraLua` → `loadLuaModule` (`luaExtensionBase.cpp:153,203`), from `Presets::runPresetLuaScript` (`Presets.cpp:403-422`) | the one being created | the loader creates the context, then runs its chunk |
| 2 | `preset.onLoad` | `Presets.cpp:418` | owning | the loader |
| 3 | `preset.onReady`, first `onEnter` | `ParameterMap::repaintParameterMap` (`ParameterMap.cpp:710-714`), the first map pass after the load | owning | the map knows its context; must run without a page view (today the task is enabled by `PageView`, §4.1) |
| 4 | `onLeave`, `onExit` | `Presets::reset` (`Presets.cpp:262-265`), `runPresetLuaScript` (`:390-392`) | the one leaving / ending | the foreground switcher / the destroyer (§7) |
| 5 | `midi.onX` (17) | `runOptionalCallbacks` (`TaskReadMidi.cpp:279`) → `MidiCallbacks.cpp:132-267` | **every** context that has the handler | the dispatcher walks the contexts, checks `ctx.midiHandlers` |
| 6 | `transport.onClock/Start/Stop/Continue/SongSelect/SongPosition` from MIDI | `luaTransport.cpp:230-266`, through the pointers that `transport.enable` sets (`:190-205`) | every context with the transport enabled and a matching `setClockSource` | dispatcher; `fromSource` per context |
| 7 | internal clock callbacks | `transport_run(L)` from `runScheduled` (`ControllerApp.cpp:239`, `luaTransport.cpp:415-433`) | owner of that clock | the context's `TransportState` |
| 8 | `timer.onTick` | `runTimer` → `timer_runCallback(L)` (`TaskRunTimer.cpp:27`, `luaTimer.cpp:115-141`) | each context whose timer is due | the timer pass walks the contexts |
| 9 | `schedule.after/every` | `schedule_run(L, now)` (`ControllerApp.cpp:236`) | owning | per-context scheduler |
| 10 | `schedule.whenNotes` | `schedule_onMidiMessage` (`luaSchedule.cpp:630-685`, `onAnyMessageCallback`, `ControllerApp.cpp:28`) | every context with triggers; held notes shared | dispatcher |
| 11 | pipe subscriptions | `pipe_run(L)` (`ControllerApp.cpp:241`, `luaPipe.cpp:352-408`) | **the subscriber's** | the subscription records its context (§6) |
| 12 | `parameterMap.onChange` | map lambda (`ControllerApp.cpp:79-80`) → `parameterMap_onChange` (`luaParameterMap.cpp:243`) | the map's owner | one lambda per context |
| 13 | value functions (`function` in a value) | `ControlValue::callFunction` (`ControlValue.cpp:415-422`) → `runFunction` (`luaHooks.cpp:75`), from `ParameterMap::repaintLookupEntry` (`ParameterMap.cpp:734-738`) | the map's owner | passed down by the map |
| 14 | formatters | `ControlValue::callFormatter` (`ControlValue.cpp:388-400`) from the map pass, and `runValueFormatter` (`ValueText.cpp:26`) from components' paint | map pass: owner; paint: foreground | parameter; the UI passes the foreground |
| 15 | SysEx template functions | `Midi::runLuaFunction` (`Midi.cpp:284-305`) → `runTemplateFunction` (`luaHooks.cpp:100`) | the context whose `Midi` sends | the `Midi` instance belongs to a context |
| 16 | `patch.onRequest/onResponse` | `Midi::requestAllPatches` (`Midi.cpp:736-744`), `processResponse` (`:637-658`) → `luaPatch.cpp:39,59` | requester; responses: every context whose device and header match | per-context `Midi`; patch request queue tagged |
| 17 | Custom control paint/touch/pot/potTouch/switch | `luaHooks.cpp:232-317`, from components | foreground (only it has components) | the component's context = foreground; the display-thread idea of R4 would lock that context |
| 18 | control events (preset file) | `ControlEvents::callLua` (`ControlEvents.cpp:~40-75`) | foreground | UI input |
| 19 | `preset.userFunctions` | `luaHooks.cpp:368-428` | foreground | UI menu |
| 20 | `events.onPageChange/onPotTouch`, `pages.onChange`, `surface.onRowChange/onSelect` | `MainWindow.cpp:203-205,1450,1562,1574`; `luaEvents.cpp:51,71`, `luaPage.cpp:318`, `luaSurface.cpp:66` | foreground | MainWindow passes the foreground |
| 21 | `snapshots.onLoad` | `MainWindow.cpp:1042` → `luaMk2.cpp:580` | whose snapshot was loaded (UI: foreground; a script's `snapshots.load`: its own) | the caller |
| 22 | SysEx "execute Lua" (`08 0D`) | `TaskProcessSysex.cpp:291-300` → `runLuaString` | foreground | an extension could address a slot; not needed |
| 23 | garbage collection | `TaskCollectGarbage.cpp:35` | every context | walk |

Note on re-entry: `delivering` (`luaPipe.cpp:92`) and the schedule's equivalent protect one
state from re-entry through `helpers_delay`; with several contexts these guards must be per
context, otherwise a background preset waiting in `delay()` would block every other context's
pipe delivery.

---

## 4. The model and the parameter map per context

### 4.1 Can they be instantiated several times?

| Class | Instance state [V] | Single-instance assumptions [V] |
| --- | --- | --- |
| `Preset` | pools `Pool<ControlValue, 2048>`, `Pool<Input, 512>` are members (`Preset.h:284-285`); `Span`s point into them; `devicesByPortChannel` member; containers are members | `Preset::reset` clears the global `ComponentTable` and `CustomValueIds` (`Preset.cpp:84-85`); `controlNotFound` etc. are shared sentinels (fine); `Control::nameBuffer`, `ControlValue::labelBuffer` shared scratch (fine on one thread) |
| `ParameterMap` | `index` (vector), `pool` (deque), `windows`, `projectId`, `onChange`, its `Task` — all members (`ParameterMap.h:546-557`) | the global instance (`ParameterMap.cpp:38`); `enable()` writes the **static** `InstanceCallback<void(void)>::callbackFunction` (`:646`): a second map's `enable` steals the first's task callback; `enable/disable` toggle `System::tasks` repaint and are driven by `PageView` (`PageView.cpp:66,82`) |
| `Presets` | slot names (`presetSlot[72]`), current/pending bank and slot, the one `Preset` | `reset()` and `loadPreset()` act on the global map, Lua, timer, MIDI callbacks, pools (`Presets.cpp:249-305`) |
| `Midi` | `const Preset &model` (`Midi.h:167`) | uses the global map (17×) and `patchRequests` |
| `ControlValue` | `Control *control` back-pointer (`ControlValue.h:238`) | reaches Lua names through `luaPreset->luaFunctions` (17×, `ControlValue.cpp:291-422`), not through its own preset |
| `Control` | no pointer to its `Preset` [V] | — |

So `Preset` and `ParameterMap` can be made multi-instance with small changes; the work is in
the code around them.

### 4.2 Changes per class

- **`ParameterMap`**: remove the global; the context owns it. Replace the `InstanceCallback`
  binding by one 25 ms "map pass" task that walks the contexts (or `_TASK_LTS_POINTER`,
  `lib/TaskScheduler/src/TaskScheduler.h:215`, to give a task a context). `enable/disable`
  stop toggling the repaint task; the page view only adds/removes itself as a `window`. The
  `onReady`/`onEnter` trigger stays in the map pass, which now runs for background contexts too.
- **`ControlValue`**: `callFormatter(ctx, …)`/`callFunction(ctx, …)` look up
  `ctx.preset.luaFunctions`. Alternative: a `Preset *` in `Control` (432 controls max, cheap)
  so that a value finds its preset, and the preset a `PresetContext *` back-pointer. The
  back-pointer is the more robust choice (no caller can pass the wrong one) [E].
- **`Presets`**: split into the shared part (slot list, names, bank, pending switch) and a
  `PresetContext` factory (`load(bank, slot)` creates a context, `destroy(ctx)` does today's
  `reset()` for that context only).
- **`Preset::reset`**: erase its own entries from `ComponentTable`/`CustomValueIds` (keyed by
  `Control*` already) instead of `clear()`.
- **`MainWindow`**: `Preset &preset` (`MainWindow.h:385`) becomes a pointer rebound on a
  foreground change; `Midi`, `MidiLearn`, `valueEvents` likewise.

### 4.3 A background context without UI

It has no components, no page view, no windows. What the bindings need instead:

- **A model-side delegate per context** (`ContextDelegate`): the ≈45 methods the bindings use,
  each doing the model part of today's `MainWindow` method (`control.setVisible`,
  `controlValue.setMin`, …), then `if (view) view->…` for the view part (`refreshControl`,
  `controlViewChanged`, component visibility and pots). `MainWindow` implements the view hooks
  and is attached only to the foreground's delegate. This is better than a parallel
  "headless" implementation of 45 methods: the model logic exists once, and a background
  change shows correctly when the context comes forward (architecture.md's open question:
  "act on the model only" is what B needs).
- **No-ops in the background**: `window.repaint/stop/resume`, `pages.display` (records the
  page to show when brought forward), `surface.*` (row and selection are the foreground's),
  `info.setText` (stored, shown when brought forward), `controls`' `repaint`, Custom control
  paint (never called: no components), `events.*` callbacks (never called).
- **Refused in the background**: `commands.run` of UI commands (switch page/preset, open
  windows) [E: the mk2 behaviour is unknown]; preset-level commands (defaults) act on its own map.
- **Snapshots** from a background script act on its own map and project id.

### 4.4 Display memory

`VramStore` is a bump allocator in emulated SDRAM page 1 (`Memory.h:36`, capacity
`SDRAM_PAGE_SIZE` = 0x258000, 2.4 MB, `src/Graphics/FrameBuffer.h:57`) [V]; `BitmapPool`
allocates in page 2. Both are reset at every preset end (`Presets.cpp:299-300`). With several
contexts a reset would kill the names, labels and bitmaps of the contexts still alive. Policy:
reset only when the context being created will be the only one alive; otherwise let them grow
(a preset's strings are tens of KB [E], so 2.4 MB holds dozens of loads), log `getUsed()`, and
compact by a full reload of all live contexts if it ever fills (never expected on the host).

---

## 5. MIDI in and out with several contexts

### 5.1 Fan-out of MIDI in

`TaskReadMidi.cpp:246-262` stays the one entry; what changes is below it:

1. `Controller::handleIncomingMidiMessage`: MIDI control API and MIDI learn stay
   foreground-only; `midi.process` becomes `for ctx in contexts: ctx.midi.process(…)`: each
   context finds its device by port and channel in its own preset and writes its own map
   (`Origin::midi`, so nothing is sent back out). Non-channel messages (start/stop/SPP/tune to
   device `0xff`, SysEx responses) also go to every context.
2. `runOptionalCallbacks`: for each context with the handler, call it in `ctx.L`.
   `transport_noteClock` per context (each has its own source filter).
3. `schedule_onMidiMessage`: update the shared held notes once, then each context's triggers.

Order: foreground first, then background contexts in slot order: deterministic, so tests can
rely on it [E: a choice]. Cost: one device lookup and at most one map write per context per
message: negligible.

### 5.2 Merge of MIDI out

Already one path: every send goes through `MidiOutput` (static `outgoingQueue`, `hold` hook;
nm [C]), drained by the timer-driven output. Contexts run on one thread, so the order is the
order of the calls. `midi.at` keeps one sorted queue (`luaMidi.cpp:61`) with an owner tag per
entry; `midi_resetPending(ctx)` flushes the note-offs of that context only. The internal clock
sends from `transport_tick` per context.

### 5.3 Two contexts on the same device/port/channel

Both receive the message and both maps change (each preset sees "its" synth), which is the
natural reading of "a pinned preset keeps its own parameter map" [I]. Both can send to that
synth; the output is merged in call order. That is the same as two hardware controllers on
one synth: no loop (a received value is never re-sent), but conflicting writes are possible
(a background LFO modulating CC 74 while the foreground's knob for CC 74 shows the incoming
value). Nothing to arbitrate in the firmware; document it. MIDI learn and the MIDI control
API stay foreground-only.

### 5.4 Clock

Today each preset has its own internal clock (`luaTransport.cpp:87`), armed by its script, and
`transport_reset` stops it. Per context keeps today's semantics with no new decisions (two
sequencers can run at different tempos). A single shared transport (all contexts' callbacks
from one clock, as option C/E want) is a later step and a behaviour change; not needed for pipes.

---

## 6. Pipes in-process

Today (`luaPipe.cpp`) [V]: one pool of 16 pipes and 32 subscriptions, owner = the running
preset's bank/slot (`pipe_setOwner`, `Presets.cpp:410`); `send` queues to every matching
subscription (`publish`, `:170-183`) and calls `hostPipeOut` (`:238-240`, the host's watch
and peer link, `host/linux/control.cpp:150-200`); `pipe_run(L)` delivers from the 1 ms task
into the one state; `pipe_reset(L)` drops everything.

In-process:

- **One registry for all contexts.** A pipe gets `PresetContext *owner` (its key is
  `(owner.bank, owner.slot, name)`); a subscription gets `PresetContext *subscriber` plus
  `(bank, slot, name)` it listens to. `publish(bank, slot, name, v)` finds the subscriptions
  by key, regardless of which context they belong to. Limits: per context (16 pipes, 32
  subscriptions) so one preset cannot starve another [E: a choice].
- **Delivery on the firmware thread** into the subscriber's state:
  `lua_rawgeti(sub.subscriber->L, LUA_REGISTRYINDEX, sub.functionRef)`. The `delivering`
  guard becomes per context. Budget and fairness stay as they are (256 calls a pass, rotating
  start).
- **Context end**: drop its pipes (subscribers simply stop hearing, as on the mk2: no "sender
  went away" signal) and its subscriptions (unref in its own state). Today `pipe_reset(L)`
  releases every subscription with the passed state; with two contexts that would unref
  functions in the wrong registry.
- **Latest value vs queue.** Keep the queue (64 per subscription): it is a superset of
  latest-value for the store-only callbacks the real presets use (`docs/architecture.md`
  §1.5), and `tests/pipes.sim` covers it. Latest-value (one slot + sequence number per pipe,
  delivered on change) is a later, small switch if mk2 parity is shown to matter.
- **A preset on screen hearing a pinned one, and back**: both directions just work, also
  between two background contexts (no relay, no hop count; the "relaying" gap of
  mk2-lua-gaps.md disappears). The same slot can no longer run twice (one context per slot).

What can go:
- `host/linux/pinned.cpp` + `pinned.h` (170 lines) [V]; `--pin` in `host/linux/main.cpp`
  (`:72-75,88-90,134-136,290-293,342-349,443`) becomes "pin SLOT in-process at boot"; `--pipe-peer`
  (`:70,283`) and the `pipe peer` command, `pipePeers` and the peer socket in `control.cpp`
  (`:122-200,249-258`, ≈60 lines).
- Keep: `pipe list` (extended with the owner context per line), `pipe send/sample` (host
  injection, used by `tests/pipes.sim`), `pipe watch` (observing from tests), `hostPipeOut`
  for the watch. `pipe_fromOutside` stays for injection.
- Tests: `tests/pipes.sh` and the "pipes" part of `tests/realworld.sh` start the sender pinned
  in-process (`pin 2` over the control port or `--pin 2`) instead of a second instance.

---

## 7. Foreground switching

### 7.1 What a switch becomes

`MainWindow::switchPreset(bank, slot)` (`MainWindow.cpp:943-978`) today: close windows, delete
the page view, `presets.loadPresetById` (which tears down Lua, map, preset, pools first), set
up snapshots, show page 1. With contexts:

1. Close windows, delete the page view (as now: they hold references into the preset).
2. Old foreground: `onLeave` (if `entered`), detach the view. If it is pinned it keeps running;
   otherwise `onExit` and destroy (today's teardown, for that context only: held note-offs out,
   its clock `Stop`, its pipes and subscriptions dropped, `lua_close`, map, preset).
3. New foreground: if the slot has a live context, attach the view and rebind `MainWindow`,
   `Midi`/`MidiLearn` for the UI, `valueEvents`, snapshots; `onEnter`; rebuild the page view on
   the context's current page (not page 1: it kept its state). No main chunk, no `onLoad`, its
   Lua globals intact. Otherwise create the context (main chunk, `onLoad`, initial values,
   `onReady`, `onEnter`, as today).
4. Repaint from the model.

### 7.2 Lifecycle

| Event | Today (`LUA-API.md:195-207`) [V] | With contexts |
| --- | --- | --- |
| load | main chunk, `onLoad`, initial values, `onReady`, `onEnter` | same |
| switch away, not pinned | `onLeave`, `onExit` | same |
| switch away, pinned | (n/a) | `onLeave` only; keeps running |
| switch back to a pinned one | (a fresh load) | `onEnter` only |
| unpin while in the background | (n/a) | `onExit`, destroyed |
| its Lua replaced by an upload | `onExit`, new main chunk, `onLoad`, `onReady`, `onEnter` | same, within that context (also a background one) |
| its preset file replaced/removed | reload / switch | rebuild that context (`handleStagedFilesApplied`, `handleCtrlFileRemoved`, `ControllerApp.cpp:158-208`, must look up the slot's context, not only the current slot) |

`LUA-API.md` says the firmware calls the lifecycle "as the mk2 calls them for a preset that is
not kept in memory" [V], which implies the mk2 distinguishes kept presets; the kept-preset
sequence above (onLeave/onEnter only) is inferred [I].

### 7.3 Which presets stay loaded

Pinned ones only, plus the foreground: mk2 parity ("a pinned preset keeps its own parameter
map and Lua state") [I], predictable, and no LRU heuristics. A configurable maximum (e.g. 8)
with a clear error at `pin` time. Pinning: `--pin SLOT` and a control-port command first; the
mk2's UI and `isPinned` in the slot info (`Presets.cpp:212`, hard-coded `false`) in S4, now
`docs/pinning-performance-plan.md` P1. (A `04 08` with a `pinned` document was planned here; the
official `04 08` is Load Preloaded preset, and pinning has no SysEx.)

---

## 8. Risks

### 8.1 Silent wrong-context bugs found in the code [V]

| Risk | Where | Effect if missed |
| --- | --- | --- |
| Control instance cache keyed by control id, one global table | `luaControl.cpp:31-68`, `luaCallbacks.cpp:33` | context B's `controls.get(7)` finds A's entry, decides it is "stale" and `luaL_unref`s A's ref **in B's registry**: registry corruption in both |
| Pipe/schedule teardown with the passed state | `pipe_reset(L)` `luaPipe.cpp:410-420`, `schedule_reset(L)` `Presets.cpp:280` | unref of other contexts' functions in the wrong registry |
| `clearControlCallbacks(L)`, `resetMidiCallbacks()`, `System::tasks.disableTimer()`, `sysexBlock_releaseAll()`, `midi_resetPending()`, `transport_reset()` in `Presets::reset` | `Presets.cpp:268-283`, `luaExtensionBase.cpp:150` | ending one preset stops the others' timers, MIDI callbacks, clock, held notes, frees their SysexBlocks |
| `ComponentTable::clear()`, `CustomValueIds::clear()` | `Preset.cpp:84-85` | a background preset's custom value ids vanish (its script tells knobs apart by them) |
| `InstanceCallback` static | `ParameterMap.cpp:646` | the second map's task runs the first map's pass; one context never gets `onReady` |
| Map processing tied to the page view | `PageView.cpp:66,82` | a background context's value functions and `onReady` never run (Send LFO's `setRate` etc. come from the map's Lua processing) |
| `ControlValue` through `luaPreset` | `ControlValue.cpp:291-422` | a background value runs the foreground's formatter name in the foreground's state |
| `dataFilename()` through global `L` | `luaMk2.cpp:785-797` | a background `persist()` writes the foreground's file |
| `luaLE_functionExists`/`luaLE_getModuleFunction` with no state | `luaIntegrationBase.cpp:200-233` | callbacks probed/called in the wrong state |
| static local `lastTick` | `luaTimer.cpp:119` | `onTick(ticks)` counts wrong when two contexts tick |
| one string/bitmap pool reset | `Presets.cpp:299-300` | background names and labels become garbage |
| `entered` static | `luaPreset.cpp:27` | `onLeave` skipped or doubled |
| per-call `holding/holdUntil` | `luaMidi.cpp:46-47` | fine on one thread; must not leak across a `delay()` re-entry (it is set and cleared around one send today) |
| static rate limiters (`pipe_run` `lastReport`, `luaSchedule` `reportError`, `ScheduledFunctions::run`) | nm [C] | shared log rate limit only: harmless |

### 8.2 Things that must stay foreground-only

`02 41` (`SysexApi.cpp:69`, `sendMap`), `02 52` page view and `7E 62` view events
(`MainWindow`), §6b row/selection (`MainWindowSurface.cpp`, `host/bsp/hostcontrolset.cpp`
via `luaDelegate`), §6c generic provider, `7E 63` value-change events (`valueEvents`), SysEx
"execute Lua" (`TaskProcessSysex.cpp:297`), MIDI learn, MIDI control API, the snapshot window,
uploads "into the current slot". Each of these now names `contexts.foreground()` explicitly.

### 8.3 Lua-side assumptions

- Userdata (`Control`, `ControlValue`, `Device`, …) hold raw pointers into the context's
  `Preset` (`luaLE_pushObject`): valid while the context lives; the existing order (close the
  state before freeing the preset, `Presets.cpp:286-294`) must be kept per context.
- C closures with upvalues (`luaMidi.cpp:122`, `luaMk2.cpp:985,998`,
  `luaParameterMap.cpp:184`) capture values, not C globals [V]: no issue.
- Scripts that assume they are the only preset (e.g. sending on all interfaces at load, an
  internal clock to "all" outputs) keep doing so; two such presets both send. Not a firmware bug.

### 8.4 Test coverage

| Suite | Catches |
| --- | --- |
| all 30 `tests/*.sim` (`tests/run.sh`) | S0/S1 are pure refactors: must pass unchanged |
| `pipes.sim` | pipe semantics within one preset, host injection, switch drops everything |
| `pipes.sh`, `realworld.sh` "pipes" (Send LFO → Euclidean) | the acceptance test for in-process pinning once converted from `--pin` processes |
| `clean-switch.sim`, `realworld.sh` (Euclidean, Cartesian switched mid-note) | per-context teardown: note-offs out, clock `Stop` |
| `mk2api.sim` | lifecycle, persist/recall, snapshots |
| `parametermap*.sim`, `valueevents.sim`, `sysex.sim` | map, `02 41`, `7E 63` on the foreground |
| `surface*.sim` | §6b/§6c on the foreground |
| `gallery.sim`, `screens*.sim`, `pages.sim`, `window.sim` | the UI rebuilt from a context's model is pixel-identical |
| `timing.sh` | transport timing with background contexts ticking |
| ASan/TSan builds (`build-asan`, `build-tsan`) | registry/lifetime mistakes from §8.1 |
| **new** `contexts.sim` (two fixture presets, one pinned) | MIDI in reaches both maps; background timer and schedule run while the foreground repaints; back to the pinned slot gives `onEnter` only and keeps its globals; away gives `onLeave` only; unpin gives `onExit`; the same control id in both (paint callback and `controls.get(7)` cache isolation); `persist` files per slot; a pipe each way and between two background contexts; a background `controls`/`setVisible` change shows after bringing it forward |

---

## 9. Step plan

Effort in agent-hours, including running the suites [E]. Each step lands on its own.

| Step | Change | Done when | Effort |
| --- | --- | --- | --- |
| **S0** context pointer, one context | `PresetContext` holding the existing pieces (pointers to today's `Preset`, `parameterMap`, `MainWindow` as delegate); `initLua(ctx)` writes the extra space; the ≈110 binding sites use `ctx(L)`; the 91 functions get their context as a parameter (callers pass the one context); the globals `L`, `luaDelegate`, `luaPreset`, `luaPresets` deleted; `dataFilename` fixed | builds without the globals; all suites pass unchanged | 6–8 |
| **S1** contexts as objects, one at a time | module state moved into the context (§1.1 rows 8–17, 20–21); `ParameterMap` and `Preset` owned by the context, the global map gone (≈66 non-binding uses), `InstanceCallback` replaced, map pass decoupled from `PageView`; `Presets` split; `MainWindow`/`Midi`/`MidiLearn`/`valueEvents` rebindable; owner-scoped `ComponentTable`/`CustomValueIds`/SysexBlock cleanup; `ControlValue` via its context | a preset switch destroys one context and creates another; suites pass unchanged; ASan clean | 14–18 |
| **S2** background contexts on the firmware thread (in-process pinning) | context manager (foreground + pinned list, max N); `--pin SLOT` and control-port `pin/unpin` in-process; the model/view split of the ≈45 delegate methods; fan-out of ticks (schedule, transport, pipes, timer, map pass, GC) and MIDI in (map, `midi.onX`, transport, whenNotes, SysEx/patch responses); foreground switch keeping pinned contexts with the lifecycle of §7.2; pool reset policy; pipe registry across contexts; `pinned.cpp` and the peer link removed; `pipes.sh`/`realworld.sh` converted; `contexts.sim` | Send LFO pinned modulates Euclidean in one process (`realworld.sh`); Euclidean pinned keeps playing while another preset is shown and edited; `contexts.sim` passes | 22–28 |
| S3 (optional) sequencer thread | background contexts on a thread of their own, MIDI by queues | two sequencers in sync while the foreground repaints | 16–24; overlaps with option E's thread, recommended only if E is not done |
| **S4** pinning as on the mk2 | replaced by `docs/pinning-performance-plan.md` P1-P2 (the PIN PRESET button, `isPinned` in `02 04`/`02 08`, suspended contexts). The official `04 08` is Load Preloaded preset, so no pin message there; pinning over SysEx is read-only (`isPinned`), hosts and tests use `08 13` with a command of ours | see the plan | see the plan |

Totals [E]: **S0–S2 ≈ 42–54 h**; with S4 ≈ 48–64 h; with S3 as well ≈ 64–88 h.

**The smallest useful version** (in-process pipes between the foreground and ONE background
preset): S0 + S1 + a cut-down S2:
- one pinned slot, pinned at boot (`--pin SLOT`, in-process) or by one control-port command;
- background: model, map pass, Lua, timer, schedule, transport, pipes, persist, MIDI in fan-out
  (Send LFO's SYNC needs the clock) and MIDI out (its CC output);
- the model/view split only for the delegate methods the fixtures, Send LFO and Euclidean
  call; the rest log "not in the background" and do nothing;
- switching onto the pinned slot brings its context forward (`onEnter`); the rest of §7 as
  specified, no S4 UI, snapshots of background presets not supported.

Effort ≈ **25–36 h** [E]. Done when: `realworld.sh` "pipes" passes with one process, `pipes.sh`
converted, `contexts.sim` (the subset above) passes, all other suites unchanged.

---

## 10. Comparison with option E

| | Per-preset contexts (B, S0–S2) | Sequencer runtime (E, E0–E3) |
| --- | --- | --- |
| Unmodified presets in the background | yes: any preset, Send LFO included, with its own controls, map, timer, persist | no: only ported sequencers; Send LFO and other non-sequencer presets would need porting too |
| mk2 parity (pinned presets, pipes by bank/slot, own map and Lua state) | yes, the mk2 model [I] | no: a different model, an emulator extension |
| Pipes | in-process between any presets | within the runtime; to presets only through a bridge |
| Timing | firmware thread, as today (R5 bounds; the foreground's repaints and Lua still delay background callbacks) | own thread, independent of repaints and of the foreground's Lua, one shared transport by construction |
| Firmware change | broad (≈126 bindings, 91 C entry points, model and UI rebinding) but mechanical; no Lua API changes | small in the firmware; the runtime is new code with a narrow API |
| Per-preset work | none | porting each sequencer by hand (Euclidean, Cartesian ≈230 KB of Lua each), licence checks |
| Same slot shown and running | one context, no double run | UI part and sequencer part, linked by parameters |
| Effort | 25–36 h smallest, 42–54 h S0–S2 [E] | E0–E3 per architecture.md (not estimated here) plus per-preset ports |

**Coexistence: yes.** B's pipe registry (§6) is keyed by `(bank, slot, name)`; an E sequencer
can publish under the slot of its UI part and subscribe like any context. The runtime lives on
another thread, so the bridge is two single-producer/single-consumer queues of
`(bank, slot, name, float, time)`: firmware → runtime (samples for runtime subscriptions,
appearing in B's registry as subscriptions with a "remote" sink) and runtime → firmware
(samples injected with `publish`, like today's `pipe_fromOutside`). A ported Euclidean in the
runtime could then hear Send LFO pinned in a B context. If both are built, S3 is redundant:
E's thread is where timing-critical work goes, and B's background contexts stay on the
firmware thread.

---

## Status by step

### S0 (done, firmware `8112e68`)

- `src/Lua/luaContext.h`: `PresetContext` (`L`, `preset`, `delegate`, `entered`) and `ctx(L)`
  from the extra space, written by `initLua(context)` before any binding runs;
  `foregroundContext()` the one context.
- The globals `L`, `luaDelegate`, `luaPreset`, `luaPresets` are deleted (a forgotten use does
  not compile). Bindings: `ctx(L).delegate`, `ctx(L).preset`. C → Lua entries take the state or
  the context; dispatchers name the foreground's.
- **Deviation:** the back-pointer chosen in §4.2: a `Control` knows its `Preset`
  (`Control::getPreset`, set by `Controls::add`), a `Preset` its context (`Preset::context`), so
  a value's formatter/function and a Custom control's callbacks run in their own preset's state
  with no caller passing a context. `ParameterMap::context` likewise.
- `luaLE_getModuleFunction` without a state is gone. Its callers relied on it leaving the module
  table on the stack (the L overload removes it); they now use `luaLE_pushModuleFunction`, which
  keeps the old stack effect.
- Evidence: 30 sims, realworld (14), pipes.sh, alsa, plain and ASan (alsa once failed a staged
  upload by a cli timeout under load, passed on the rerun); from a clean checkout too.

### S1 (done, firmware `1ea77d6`)

- `Model/PresetContexts.{h,cpp}`: `create(bank, slot)` (a new `Preset`, `ParameterMap`,
  `ContextState`), `destroy`, `foreground()`, `setForeground()` with `onCreate` (each map's
  sandbox and change hook, `ControllerApp`) and `onForeground` (rebinds `MainWindow::preset`,
  `Midi`, `MidiLearn`, `valueEvents`). `Presets::loadPreset` tears the old context down
  (`reset()`), then `renewContext()` makes a new one, brings it forward and frees the old.
- The global `parameterMap` is gone: bindings `ctx(L).map`, `Midi` its preset's, `Control`
  and `ControlValue` `mapOf(control)`, components the control's, the screen, `02 41`, `02 52`,
  the surface and snapshots `foregroundMap()`.
- Per context now: Lua state, preset, map, timer (its own scheduler task, found through a
  table: no `_TASK_LTS_POINTER`; `lastTick`), transport (`luaTransportState.h`: clock, source,
  pulses; the clock interrupt walks the armed contexts), `midi.at` hold and held messages
  (tagged with the context; `midi_resetPending(context)` sends its note-offs and drops its
  rest only; `getPending` counts its own), SysexBlocks, schedule and note triggers, control
  callbacks and the `Control` cache (`ContextState::callbacks`), control events (keyed by
  preset and id), pipes and subscriptions (one registry, tagged: per-context limits 16/32,
  delivery into the subscriber's state, a per-context re-entry guard, `pipe_reset(context)`
  its own only), lifecycle `entered`.
- Traps fixed: the `InstanceCallback` static of the map task (one 25 ms task runs the pass of
  every enabled map), the map's windows (one shared list; components are repainted only for
  the foreground's map), `ComponentTable`/`CustomValueIds` cleared by owner (`CustomValueIds`
  has an arena per preset), the display pools reset only when no other context is alive.
- Deviations: `pipe_setOwner` is gone (a pipe's slot is its context's `bank`/`slot`); a new
  context's timer starts at the default 500 ms period (it used to inherit the previous
  preset's). Not yet (S2): the map pass is still enabled/disabled by `PageView`, MIDI input
  and its Lua callbacks (`MidiInputCallback` pointers), `schedule_onMidiMessage`,
  `transport_noteClock`, the 1 ms ticks and GC go to the foreground only, the delegate is
  `MainWindow` for every context.
- Evidence: 30 sims, realworld (14), alsa, pipes.sh, plain and ASan; TSan clean on
  clean-switch, model, events, surface-view (pipes.sim stops at TSan's known limit, Lua's
  `longjmp` on a raised error, as mk2api.sim does: TODO.md).

### S2 (done, firmware `feb3ac3`)

- Background contexts: `PresetContexts::create` gives a new context a `BackgroundDelegate`
  (`Delegates/BackgroundDelegate.{h,cpp}`, the 104 `MainDelegate` methods: screen-only ones do
  nothing, the model ones change its own preset - control name, colour, visibility, bounds,
  value labels, ranges, groups, page, info text, port, subscribed events). `setForeground`
  hands the window's page, control set, info text, port and events to the old context's
  background delegate and swaps the delegates; `MainWindow::switchPreset` restores a resumed
  preset's page, set and info text.
- Pinning: `Presets::pin(presetId)`/`unpin` (the hooks `PresetContexts::pin`/`unpin`, set by
  `ControllerApp` after the boot's preset is loaded). Host: `--pin SLOT` (queued, applied at
  the first poll after the hooks exist), the control port's `pin SLOT`, `unpin SLOT`,
  `contexts` and `lua SLOT TEXT` (a pinned preset has no other way in for tests).
  `Presets::MaxContexts` = 8.
- Lifecycle (§7.2): switching to a pinned slot resumes it (`onLeave` of the one leaving,
  which ends unless pinned; `onEnter`; no reload); switching away from a pinned preset loads
  the new one into a fresh context and keeps the pinned one (`onLeave`, its map left
  enabled); `unpin` ends it (`onExit`, the clean-switch teardown) unless it is on screen.
- MIDI in: the `MidiInputCallback` pointers are installed once (`installMidiDispatch`) to
  dispatchers that walk the contexts, foreground first, calling each one's `midi.onX` (a
  bitmask per context of what its script defines); `schedule_onMidiMessage` (note triggers)
  likewise; every map hears it. Transport: `transport_onMidi(context, ...)` per context;
  the callbacks run without `transport.enable()` (mk2 behaviour: `enable`/`disable` only
  recorded), the internal clock's too.
- MIDI out: from any context through the same ports; a value change's message goes out
  inside `Midi::PresetScope` (the owner's preset's devices). Value events (`7E 63`) only for
  the foreground's controls.
- Ticks: `runScheduled` runs schedule and transport for every context, `pipe_run` once (one
  registry); GC over every state.
- Note-tracking safety net (`luaMidi.cpp`): every Lua send passes the hold hook, which keeps
  per context the notes on (interface, port, channel, note); a context's teardown sends
  note-offs for the ones left (`midi_releaseSounding`), after `midi_resetPending`.
  `tests/clean-switch.sim`: a note whose off was scheduled with `schedule.after` is ended at
  the switch.
- Removed: `host/linux/pinned.{cpp,h}`, `--boot-slot`, `--pipe-peer`, the `pipe peer`
  command and the peer link.
- Deviations: the mk1's preset-size check (62000 bytes free) is skipped when another preset
  is in memory (the RAM model has no figure for several; mk2 behaviour is the target). The
  pool reset policy of S1 stands (reset only when no other context is alive). `lua SLOT
  TEXT` is new (not in the plan). The surface and `02 52` mirror the foreground only; a
  background preset's changes reach the screen when it comes forward.
- Tests: `tests/contexts.sim` (AYE on screen, BEE pinned: BEE's timer and internal clock run
  in the background and are heard over pipes, CC in reaches both maps and scripts, one `7E 63`
  only, AYE's pipe reaches BEE, BEE's rename and info text stay out of `02 52`/`02 41`/`7E
  62`, switch to BEE (onEnter only, its renamed control and page shown, counts kept), back
  (onLeave), external clock without `transport.enable()`, unpin (onExit), pin at run time);
  `tests/pipes.sh` and the realworld "pipes" block in one process (Send LFO pinned
  modulates Euclidean and follows a 125 BPM clock).
- Evidence: see the commit; 31 sims, realworld, alsa, pipes.sh, plain and ASan; TSan clean on
  contexts, clean-switch, model, events, surface-view, sysex, valueevents, surface-input,
  usbhost and pipes.sh.

### After S2 (`docs/pinning-performance-plan.md`)

- P1: pinning on screen (PIN PRESET, the pinned icon, `isPinned` in `02 04`/`02 08`, an
  upload ending a pin, `togglePinPreset`).
- P2: the lifecycle of §7.2 replaced by the mk2's: a preset left that is not pinned is
  **suspended**, not ended (`PresetContext::suspended`), and resumed with `onEnter` only;
  `onExit` when it ends (reload, removal, upload, eviction beyond `maxSuspended`, default 4,
  `--max-suspended`); `unpin` suspends a preset in the background. `MaxContexts` 16. Every
  running context's map hears MIDI in now (S2 fed only the foreground's map; the background
  ones got only their scripts' `midi.onX`), each with its own NRPN/14-bit CC detectors
  (`ContextState`). Risk kept: the display's string and bitmap pools are reset only when one
  preset is in memory, which with suspended presets is rarely; eviction bounds how many.
