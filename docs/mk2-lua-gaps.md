# mk2 Lua API missing from the mk1 firmware

Community presets are written for the mk2 (and Mini) firmware, 5.x. The public mk1 firmware
(v5.0.6) has most of that Lua API under the mk2's names, but not all of it. This file lists
what is missing, what the mk2 does there, and what the nearest mk1 call is. It is the
worklist for mk2 shims behind `--model mk2` (PLAN.md §3.10).

Status: started 2026-11-21; shims through step 5 done the same day (table below). **verified** = read in the firmware source or seen failing at
run time; **documented** = in the mk2 reference; **assumed** = inferred from how scripts use
it, not documented anywhere we could read.

## Status of the shims

Firmware commits are on `electra-host`, as the "mk2 compatibility" group between the upstream
fixes and the host-only commits (`4d0fe21..ad59c87`). They only add names unless noted; the
branch before this grouping is tagged `electra-host-before-mk2-group`. Errors are the run-time Lua errors after boot with `--model mk2`
(`tests/realworld.sh`).

| Step | Item | Status | Commit |
| --- | --- | --- | --- |
| 0 | `MAXVARS` 249 | done | `dacbf49` |
| 1 | `timer.setPeriod` rounds fractions | done (unconditional: only calls that used to fail change) | `8aec92f` |
| 1 | `ControlValue:updateValue`, `getOverlay`, `getOverride`; `Control:setOverride`, `getOverride`, `cancelOverride` | done | `8aec92f` |
| 2 | Overlay object methods: getId, getNumItems, isEmpty, getItems, getItem, getItemByValue, getIndexByValue, getValueByIndex, getLabel, addItem, toTable (not yet: setItem, removeItem, clear) | done | `bc70110` |
| 3 | `transport` clock master (setTempo, getTempo, getBpm, enable/disableClock, isClockEnabled, start/stop/continueClock, set/clearClockSource, setClockOutputs); `midi.at`, `midi.getPending` | done (assumptions below) | `f671a2b` |
| 4 | `snapshots` module: save, load, remove, move, isUsed, getBankCount, getSlotCount, the `snapshots.onLoad(bank, slot)` callback | done (assumed: 1-based, 12 × 36, the current project, move replaces the destination, synchronous) | `9aed355` |
| 5 | `persist`, `recall`, `persistJson`, `recallJson` (one file per slot, `ctrlv2/pNNN.json`); `json.encode`/`decode`; `pipe`, `dmx`, `osc`, `midici` stubs | done | `ad59c87` |
| 5 | found on the way: `Control:getType()`, the touch constants `DOWN` 1, `MOVE` 2, `UP` 3, `timer.onTick(ticks)` | done | `ad59c87` |
| host | control port: 64 KB datagrams, an error when longer | done | outer repo |
| pipes | real data pipes: `pipe.acquire/send/release/subscribe/unsubscribe/isAvailable` (`luaPipe.cpp`); pinned presets in this one process (`--pin SLOT`, per-preset contexts), the host's `pipe` commands ([Data pipes](#data-pipes)) | done | `electra-host-pipes`, outer `pipes`; in-process: per-preset contexts S2 |

Lua errors after each step:

| After | Cartesian 1.0 | Euclidean 1.2 | Send LFO |
| --- | --- | --- | --- |
| step 1 | `snapshots` nil (onReady, :288); `transport.stopClock`, `clearClockSource` | `snapshots` nil (main chunk, :5171); `Overlay:getValueByIndex` ×6; `transport.setTempo` | `recallJson` nil (onReady) |
| step 2 | the same | `snapshots` nil (main chunk); `pipe` nil ×2 (:2577; the static check missed it); `transport.setTempo` | the same |
| step 3 | `snapshots` nil (onReady) | `snapshots` nil (main chunk); `pipe` nil ×2 | the same |
| step 4 | `recall` nil (onReady, :3556) | `recall` nil (onReady, :5373); `pipe` nil ×2 | the same |
| step 5 | none; then `timer.onTick(ticks)` once running (fixed) | `Control:getType` (fixed); then RUN did nothing: `DOWN`/`UP` undefined (fixed) | `controls.get(7)` raises: the mk2 .epr has no controls (the editor's export, not a shim) |

**Lookups (batch 1):** as the reference documents them, `controls.get`, `groups.get`,
`devices.get`, `overlays.get` and their constructor aliases raise for what the preset lacks;
`pages.get` gives a stand-in page (id 0) for an undeclared page in range; the new
`preset.getControl/getGroup/getPage/getDevice/getOverlay` answer nil.

**Send LFO:** a Mini project (no mk2 layout), so the editor's mk2 download has no controls,
which is what stopped `onReady`. Made with `tools/eproj_convert.py` (the Mini layout scaled
onto the mk2 screen), it loads with no Lua error and runs: the scope animates and the status
reads "LFO running". Its pipe is real now ([Data pipes](#data-pipes)): pinned
(`--pin`, in this process), it modulates Euclidean on screen and follows an incoming clock. What it still lacks is a native Mini layout.

**Now (2026-11-21, `tests/realworld.sh`):** Cartesian 1.0 and Euclidean 1.2 load with no Lua
error, under `--model mk1` and `--model mk2` (the shims only add names). Their Lua-painted
custom controls draw, and their sequencers play on the internal clock: notes on MIDI 1 after
the run control is touched. Send LFO still stops in `onReady`: its mk2 preset has no
controls, so `controls.get(7)` raises on the mk1. The script checks for nil, which suggests
the mk2's `controls.get` answers nil for a missing control; that was not changed (it would
change mk1 behaviour).

### Assumptions made for the internal clock and `midi.at`

The transport page of the mk2 reference does not load, so the internal clock follows what
Euclidean 1.2 and Cartesian 1.0 expect of it (their comments say a lot):

1. `enableClock()` arms the generator; `disableClock()` disarms and stops it. `startClock()`,
   `stopClock()`, `continueClock()` do nothing while it is disarmed (Cartesian calls
   `stopClock()` when it disables; Euclidean always enables first).
2. Pulses (24 a quarter note) run only between `startClock()`/`continueClock()` and
   `stopClock()`, not whenever the clock is armed. Euclidean counts internal pulses toward
   its auto-reset, which should not advance while stopped.
3. `startClock()` sends Start, `stopClock()` Stop, `continueClock()` Continue to the outputs,
   and each pulse a Clock. Each runs the matching `transport.on…` callback with
   `{ internal = true }` (documented for the mk2's internal clock).
4. The internal callbacks run from the scheduler task (every millisecond), after the call that
   caused them, not inside it. Euclidean says the Stop "can cascade straight back … not
   necessarily synchronously", and guards for both.
5. The callbacks, internal and incoming, run whether or not `transport.enable()` was called
   (the mk2's behaviour; `enable`/`disable` are kept and only recorded). Both presets call it
   anyway; Send LFO, which follows an external clock with SYNC on, never does. Every preset in
   memory gets the incoming clock (a pinned one too).
6. `setClockOutputs({ { interface, port }, … })` replaces the list; there are no outputs by
   default. Interface 3 (Cartesian's `IFACE_ALL`, the mk1's `MidiAll`) means all
   interfaces. Ports are `PORT_1` 0 and `PORT_2` 1.
7. `setClockSource(interface, port)` passes on only the incoming clock, start, stop and
   continue from there (interface 3: any interface); `clearClockSource()` passes all.
8. `getBpm()` measures the incoming clock over its last 24 pulses. It answers nil until that
   many have come, or when none has come for half a second (Cartesian: "answers nil until a
   beat has completed"). While the internal clock is armed and nothing arrives, it answers the
   internal tempo. `setTempo()` takes 1 to 1000 and fractions.
9. A late scheduler task catches up pulse by pulse, up to a quarter note, then restarts from
   now. Followers count pulses, so dropping them would slow them down.
10. `midi.at` is as documented, but held sends are released by the 1 ms scheduler task, so
    they can come up to a main-loop pass late. The documented quantisation past 4.6 hours of
    uptime is not modelled.
11. **The preset's end or suspension** (a switch suspends it, a reload of its script or a
    refused load ends it), after its `onLeave` (and `onExit` when it ends): what `midi.at` still holds is dropped, except the note-offs (a note-off,
    or a note-on with velocity 0), which go out at once on their ports, so a note whose end was
    queued does not hang; and a running internal clock sends `Stop` to its outputs (without
    `transport.onStop`, the state is going). A clock the script stopped itself gets no second
    `Stop`. Assumed: what the mk2 does with held messages on a switch is not documented.
    `tests/clean-switch.sim`; `tests/realworld.sh` switches Euclidean away mid-note (it ends
    its notes in `onExit` itself as well). A note ended by `schedule.after()` is covered by the
    note tracking: the notes a context's script left sounding get note-offs at its end or
    suspension. Resumed, a clock stopped at the suspension sends `Continue`.

## Sources

- **mk1, what exists:** `firmware-mk1/LUA-API.md` (module by module, with a "Not
  implemented" section) and, authoritative, the registration tables in
  `firmware-mk1/src/Lua/*.h` and `apps/controller/src/Lua/*.h` (`luaL_Reg` arrays).
  Modules are registered lazily (`LuaLazyGlobal::module`, `src/Lua/luaExtensionBase.cpp`),
  so a dump of `_G` from a running script misses those not touched yet.
- **mk2, what scripts expect:** https://docs.electra.one/developers/luaext.html (firmware 5.0
  selector). It covers midi, bytes, SysexBlock, dmx, osc, midi-ci, controls, Control,
  Value, Message, pages, groups, overlays, devices, parameterMap and patch in detail. It
  links to pages for timer, transport, snapshots, persist/recall, pipes, preset and globals,
  but those pages answer with the site's landing page. So those modules are **not
  documented** anywhere we could read, and their semantics below are inferred from scripts.
- **Which calls presets make:** `tools/lua_api_check.py SCRIPT.lua|PROJECT.eproj …`
  (static, heuristic: module calls against the mk1 registration tables, `:method(` calls
  against every mk1 object binding). Plus the run-time errors in the log
  (`logsearch "lua"`), which also catch semantic differences the static check can't see.
- **Presets checked so far** (`data/`, not committed): Euclidean 1.2, Cartesian 1.0, Send
  LFO, DrivenByMoss (`DrivenByMoss` uses nothing missing).

## What the static check still finds (2026-11-21, after batch 1)

`python3 -I tools/lua_api_check.py data/*.eproj`, which now knows the shims (the modules in
`luaMk2.cpp` by table name, the stub modules, the lazy globals) and also lists constants in
capitals that a script uses but neither defines nor finds registered:

### CARTESIAN 1.0.eproj

| Call | Uses |
| --- | --- |
| `EVENT_SOURCE_TOUCH (constant)` | 3 |
| `EVENT_TYPE_BEGIN (constant)` | 2 |
| `EVENT_TYPE_END (constant)` | 2 |

### DrivenByMoss.eproj

| Call | Uses |
| --- | --- |

### Euclidean 1.2.eproj

| Call | Uses |
| --- | --- |
| `EVENT_TYPE_END (constant)` | 2 |

### Send LFO.eproj

| Call | Uses |
| --- | --- |
| (none since the data pipes; before: `pipe.release (stub)`, `pipe.send (stub)`) | |

- (Done in batch 2: control events and their constants, `b89dbec`; after it the check finds
  nothing for Cartesian or Euclidean.) `EVENT_SOURCE_TOUCH`, `EVENT_TYPE_BEGIN`,
  `EVENT_TYPE_END`: the arguments of a control's "events" actions (preset format: `"events": [{ "source": "touch", "event": "begin",
  "actions": [{ "type": "lua", "function": ... }] }]`). The mk1 firmware does not read
  `events` at all, so Euclidean's tap tempo and Cartesian's touch actions never run. A
  feature to add, not just constants (TODO.md).
- `pipe.*`: real now ([Data pipes](#data-pipes)). The check also reads `pcall(module.fn, …)`
  now, which is how Euclidean calls `pipe.subscribe`/`unsubscribe` (missed before).
- Found by the constant check and added (`ALL_INTERFACES` 3, `CLICK` 5, `DOUBLECLICK` 6, the
  firmware's own touch event numbers): Send LFO's interface table and Euclidean's custom
  buttons, which compared `event.type` with nil before.

## Not a missing function: limits and semantics

| Item | mk1 | mk2 | Seen in | Status |
| --- | --- | --- | --- | --- |
| Local variables per function | `MAXVARS` 200 (`lib/lua/lparser.c`, stock Lua 5.4) | larger (assumed: Cartesian compiles there) | Cartesian: `p000.lua:3152: too many local variables (limit is 200) in main function` | verified. Raising it to 249, the bytecode format's ceiling, makes Cartesian compile; the change is in the working tree, not committed |
| `timer.setPeriod(ms)` with a fraction | refuses: "number has no integer representation" (`luaL_checkinteger`) | accepts it (assumed: the docs say `midi.at` rounds fractions to the millisecond; timer is undocumented) | Cartesian `p000.lua:4347` (4×) | verified on mk1; shim: round |
| Number type | `LUA_32BITS` 1 (`lib/lua/luaconf.h`) | `LUA_32BITS` (documented) | - | same |
| Open standard libraries | base, package, coroutine, table, string, math, debug (lazy) | the same; no io, os, utf8 (documented) | - | same (check `package`/`require` paths if a preset uses modules) |

## Missing modules

| Module | Used by | What the mk2 has (as scripts use it) | mk1 | Shim idea |
| --- | --- | --- | --- | --- |
| `snapshots` | Euclidean, Cartesian | `save`, `load`, `remove`, `move`, `isUsed`, `getBankCount`, `getSlotCount` (assumed signatures: bank/slot addressed) | no Lua module. The firmware has snapshots (SysEx API, `Snapshots.cpp`, the snapshots window) | a Lua module on top of the firmware's `Snapshots` class: the same database the window uses |
| `pipe` | Send LFO, Euclidean | `acquire`, `send`, `release`, `subscribe`, `unsubscribe`: data pipes between presets (undocumented) | none ("Not implemented" in LUA-API.md) | done: [Data pipes](#data-pipes) |
| `dmx`, `osc`, `midici` | (none of ours yet) | documented (osc: mk3 only) | none | stubs: `isAvailable`/`isConnected` false, `getDeviceCount` 0 |
| persist/recall globals | Send LFO (`recallJson`) | `persist(table)`, `recall(table)`, `persistJson()`, `recallJson()`: one file per preset slot (overview only) | none; `parameterMap.keep/recall/forget` is a different thing (the map's state) | a file per slot on the card (`ctrlv2/pNNN.dat`), JSON via the firmware's ArduinoJson |

## Missing functions in existing modules

### `transport`: the mk2's internal clock

The mk1 `transport` module has only `enable()`, `disable()`, `isEnabled()` and the
callbacks (`onClock`, `onStart`, `onStop`, `onContinue`, `onSongSelect`,
`onSongPosition`). It follows incoming clock. The mk2's `transport` is also a clock master.
None of this is documented; the semantics are inferred from Euclidean and Cartesian:

| Function | Used by | Meaning (assumed) | mk1 nearest |
| --- | --- | --- | --- |
| `transport.setTempo(bpm)` | Euclidean 3, Cartesian 2 | internal clock tempo | `timer.setBpm(bpm)` (a timer, not a MIDI clock) |
| `transport.getBpm()` | Euclidean 2, Cartesian 1, Send LFO 1 | the current tempo (internal or measured from incoming clock) | `timer.getBpm()` |
| `transport.startClock()`, `stopClock()`, `continueClock()` | Euclidean, Cartesian | start/stop/continue the internal clock (sends Start/Stop/Continue and 24 ppq clock) | none (`midi.sendStart`/`sendClock` by hand) |
| `transport.enableClock()`, `disableClock()` | Euclidean, Cartesian | turn clock generation on or off | none |
| `transport.setClockSource(src)`, `clearClockSource()` | Euclidean 6, Cartesian 2 | follow an external clock on an interface/port, or the internal one | none (`transport.enable()` follows any incoming clock) |
| `transport.setClockOutputs(outputs)` | Euclidean 2 | where the internal clock is sent | none |

Shim: an internal clock on a host timer (or the firmware's `timer` machinery), feeding
`transport.onClock` with `{internal = true}` (documented for the mk2's internal clock) and
sending clock bytes to the outputs. This is the largest item.

### `midi`

| Function | Used by | mk2 (documented) | mk1 | Shim idea |
| --- | --- | --- | --- | --- |
| `midi.at([time])` | Euclidean 4, Cartesian 2 | holds later sends until `time` on the `schedule.now()` clock; nil sends at once; 256 pending | none (mk1 has `schedule.*`) | queue sends in a host-side list and release them from the timer task; or send at once (loses timing, keeps function) |

### Objects

| Method | Used by | mk2 (documented) | mk1 nearest | Shim idea |
| --- | --- | --- | --- | --- |
| `ControlValue:updateValue(displayValue)` | Cartesian 128, Euclidean 24, Send LFO 1 | sets the value and repaints; sends nothing, runs no callbacks; clamped like `setValue` | `parameterMap.updateValue(deviceId, type, parameterNumber, midiValue)` (stores and repaints, no MIDI, no callback) | `value:getMessage()` → device, type, parameter number; `value:toMidi(v)` → `parameterMap.updateValue(...)` |
| `ControlValue:getOverlay()` | Euclidean 1 | the Overlay object the value shows, or nil | `getOverlayId()` + `overlays.get(id)` | exactly that |
| `Control:setOverride(text [, valueId])`, `getOverride([valueId])` | Cartesian 15 + 4, Send LFO 2 + 1 | override text on a control's value (Control-level, documented) | `ControlValue:overrideValue(text)`, `cancelOverride()` | `self:getValue(valueId):overrideValue(text)`; keep the text in a table for `getOverride` |
| `Overlay:getValueByIndex(index)` | Euclidean 1 | MIDI value at a zero-based index | Overlay objects have no methods on mk1 (`luaOverlay.h` registers `get`, `create`, `print`) | the Overlay object methods as a group (documented list) |

## Seen at run time (Cartesian 1.0, `--model mk2`, MAXVARS 249)

```
p000.lua:4347: bad argument #1 to 'setPeriod' (number has no integer representation)  ×4
p000.lua:328:  field 'stopClock' is not callable (a nil value)                         ×2
p000.lua:316:  field 'clearClockSource' is not callable (a nil value)                  ×2
p000.lua:3014: method 'updateValue' is not callable (a nil value)
p000.lua:4748: method 'updateValue' is not callable (a nil value)   (in onReady)
p000.lua:288:  attempt to index a nil value (global 'snapshots')
```

The first error in `onReady` stops the rest of it, so later gaps only show once the earlier
ones are shimmed. The static list above is the better worklist.

## Order of work (proposal)

1. `MAXVARS` 249 (done in the working tree), `timer.setPeriod` rounding,
   `ControlValue:updateValue`, `getOverlay`, `Control:setOverride/getOverride`. These are
   small and unblock `onReady` in all three presets.
2. The Overlay object methods.
3. `transport` clock master, and `midi.at`.
4. `snapshots` as a Lua module over the firmware's snapshots.
5. persist/recall; `pipe`, `dmx`, `osc`, `midici` stubs.

Each shim is active only with `--model mk2` (or always, if it can't change mk1 behaviour,
i.e. it only adds names), and gets a line in a test sim.

## Data pipes

Done 2026-11-23 (firmware `electra-host-pipes`, outer `pipes`). The mk2 reference names
data pipes but documents nothing: luaext.html lists "data pipe subscriptions" among the
callbacks that run on the application thread, its pipes page answers with the landing page,
and the Send LFO page only says the LFO sends "its output to a DataPipe". Everything below is
**assumed** from the two presets that use them, unless marked otherwise.

### What the scripts say

**Send LFO** (the sender):
- `local ok, channel = pcall(pipe.acquire, name)`, and on failure `info.setText("No free data
  pipe")`: `acquire` takes a name and gives something to send to; it raises when no pipe is
  free, so there is a limited number of them.
- The name comes from a text box (default `"output"`, persisted with `persistJson`). A new name
  is `pipe.release(output)` first, then `acquire` again.
- `pipe.send(output, v)` once a tick, every 20 ms: one number, -1..1 (the LFO's value after
  amplitude and offset). The header: "Every sample goes to a named data pipe, for other
  presets to follow".
- `preset.onExit` does not release the pipe: the firmware drops it with the preset.

**Euclidean 1.2** (the receiver, "MOD SRC"):
- `pcall(pipe.subscribe, bank, slot, name, function(v) onModPipeValue(idx, v) end)` for the
  names `lfo1` … `lfo5`, "broadcast by another preset on this same controller (Cascades, say -
  five LFOs …)". `bank` and `slot` are MOD BANK (a list "Bank 1" … "Bank 6") and MOD SLOT
  ("Slot 1" … "Slot 12"), plus one: **a pipe is addressed by the sender's preset slot and
  its name**, 1-based.
- `pcall(pipe.unsubscribe, bank, slot, name)` before subscribing elsewhere: "re-subscribing
  under a DIFFERENT name/bank/slot does not replace an old subscription, only an identical one
  does (pipe.subscribe's own "re-subscribing replaces" rule)".
- "The pipe itself carries a plain 32-bit float (pipe.send has no 7-bit MIDI limit …)"; the
  -1..1 range is these presets' convention, not the pipe's.
- "pipe.subscribe has no 'the sender went away' signal of its own": the sender may stop at any
  time ("its preset unloaded", "its preset switched out", "nothing actually broadcasting under
  the bank/slot/LFO picked here"), so Euclidean decays to centre after 300 ms without a value.
  Nothing tells a subscriber anything but samples.
- The function gets the value per sample ("an LFO can call pipe.send up to ~50 times a
  second", so `onModPipeValue` only stores it), and stamps its own arrival with
  `schedule.now()`: it uses no time argument.

### The API as implemented (`apps/controller/src/Lua/luaPipe.cpp`)

| Call | Does | Errors |
| --- | --- | --- |
| `pipe.acquire(name)` | a pipe of the running preset: an integer handle. The same name again gives the same handle | raises: not a string, empty, over 31 characters, all 16 in use ("no free data pipe") |
| `pipe.send(handle, value)` | one sample: `value` as a 32-bit float, stamped with the time; `true`. Nobody listening is not an error | raises when `value` is not a number; `false` for a handle that is not acquired (released, nil, anything else) |
| `pipe.release(handle)` | the pipe is gone; `true`, or `false` if it was not acquired | none |
| `pipe.subscribe(bank, slot, name, f)` | `f(value, time)` for every sample sent on the pipe `name` of the preset in bank 1-6, slot 1-12; `true`. The same bank, slot and name again replaces `f` (what is queued stays) | raises: bank or slot out of range, bad name, `f` not a function, all 32 in use |
| `pipe.unsubscribe(bank, slot, name)` | ends that subscription; `true`, or `false` if there was none | none (a bad bank or slot is `false`) |
| `pipe.isAvailable()` | `true` | none |

- **Within the running preset:** a preset hears its own pipes (bank and slot are its own).
  Whether the mk2 does is unknown; nothing forbids it.
- **`time`** (an extension: no script reads one) is when the sample was sent, in milliseconds
  on the receiver's `schedule.now()` clock, with a fraction; from another instance it is
  converted through `CLOCK_MONOTONIC`, so it means the same.
- **Delivery:** `send` only queues. Each subscription has a queue of 64 samples; when it is full
  the oldest goes (counted, `pipe list` shows it). The functions run from the 1 ms scheduler
  task (`Controller::runScheduled`, after the transport callbacks), as the internal clock's
  callbacks do since R5: never inside `send`, never inside a paint. At most 256 calls a pass,
  starting at a different subscription each pass. A subscription is given only the samples
  queued when its turn came, so a function that sends to a pipe it hears is called again on
  the next pass, not recursively; and a pass is not entered while one runs (a function that
  waits in `delay()`). A function that raises is logged (`pipe subscription: error: …`, at
  most every 2 s) and stays subscribed.
- **A preset's end** (a switch, a reload of its Lua) drops all its pipes and subscriptions
  (`pipe_reset`, before the state closes); the next preset starts with none.
- **Nothing connected:** sending on a pipe nobody hears, subscribing to a slot nobody sends
  from, unsubscribing twice: no error, nothing called.

How the mk2 most likely implements them, inferred from its docs and the scripts (details in
docs/architecture.md §1.5): the mk2 is multi-context (a Lua state and parameter map per preset
slot, pinned presets in memory), so pipes are in-process: a static pool of pipe slots holding
the latest value plus a sequence number, delivered on change by the application thread into
the subscriber preset's own Lua state. Euclidean's comments suggest latest-value semantics
rather than queues; ours queue up to 64 samples, a superset. Switching to latest-value
delivery is cheap if mk2 parity matters.

### Where pipes connect: the design decision

Euclidean subscribes to "another preset on this same controller", and the sender has to be
running while Euclidean is on screen: on the mk2 that is a pinned preset, kept in memory and
running in the background. The mk1 firmware holds exactly one preset, and not by accident:
the Lua state (`L`), the preset model (`luaPreset`, `Presets::preset`), the parameter map,
the scheduler (`schedule.*`), the timer task, the transport's clock and callbacks, the MIDI
callbacks, the control callbacks' registry and the display's string and bitmap pools are
all single globals, cleared by every preset switch. Options:

- **(a) pipes within the running preset, and between it and the host.** Done: it is the base
  of the rest. The host side is the control port (below), also the start of the embedding API
  in TODO.md ("High-resolution timing and modulation").
- **(b) a "background preset": a second Lua state running a pinned preset's script without
  its UI.** In process, not without the restructuring below: Send LFO's `onReady` needs its
  own controls (`controls.get(7)`, the scope, before `openPipe`), its values arrive through
  its own parameter map (`setRate`, `setWave`, … from the map's Lua processing), and it uses
  `timer`, `schedule`, `transport`, `persist` and `info`. A Lua state alone runs none of
  that.
- **(c) full pinning in process.** The globals above become one context per preset (a
  `PresetContext` with its `lua_State`, `Preset`, `ParameterMap`, scheduler, timer, transport
  state and callback registry), with the one on screen bound to the windows and the others
  headless; MIDI in fans out to every context, MIDI out merges; the pools are shared and
  reset only when no context uses them. Large: it touches almost every Lua binding and the
  preset loading.

**Chosen first: (b) as a separate instance** (`--pin SLOT[:PORT]` started this program again
per pinned preset, its pipes relayed over the control ports; it had no MIDI and no clock).
**Replaced 2026-11-23 by (c), full pinning in process:** `docs/per-preset-contexts.md` S0-S2.
Each preset in memory is a context with its own Lua state, preset, parameter map, timer,
schedule, transport, `midi.at` hold, pipes and callbacks; the one on screen has the window,
the others a delegate without a screen (`BackgroundDelegate`: their changes to their own
controls, groups, page and info text stay in their model). `--pin SLOT` (and the control
port's `pin SLOT`) loads SLOT's preset into a context of its own once the firmware has
started; it keeps running while other presets are shown.

What that gives (and the separate instance did not):
- **MIDI:** every context hears MIDI in (its map, `midi.onX`, `transport.onX`, note
  triggers), the foreground first; what each sends goes out of this one's ports, each its own
  preset's devices. Send LFO's SYNC follows the clock (`tests/realworld.sh`).
- **Pipes:** one registry for every context, keyed by the sender's bank and slot and the name,
  the 64-sample queue per subscription kept; two pinned presets hear each other.
- **Lifecycle:** switching to a preset in memory brings it forward as it was (`onEnter`,
  no reload); switching away sends it back (`onLeave`): pinned it keeps running, not pinned
  it is suspended (the mk2's lifecycle, `docs/pinning-performance-plan.md` P2); `unpin`
  suspends it; it ends (`onExit`) when reloaded, removed, replaced or evicted.
- **The same slot on screen and pinned** is one context: no second copy.
- **Still open:** the mk2's pinning UI and SysEx (NACKed here, TODO.md; S4); pinning is a
  command-line option and a control-port command.

### The host's side (control port, `host/linux/control.cpp`)

| Command | Does |
| --- | --- |
| `pipe list` | the foreground preset's slot (`owner BANK SLOT`), samples received from outside, function errors; each pipe (`pipe HANDLE NAME sent N`); each subscription (`subscription BANK SLOT NAME queued N delivered N dropped N`) |
| `pipe send BANK SLOT NAME VALUE` | a sample into the subscriptions, as if the preset in that slot had sent it; `ok` |
| `pipe sample BANK SLOT NAME VALUE [TIME]` | the same, with no reply. TIME: when it was sent, `CLOCK_MONOTONIC` in microseconds |
| `pipe watch on\|off` | every sample a preset sends comes to the sender of this as a datagram `pipe sample BANK SLOT NAME VALUE TIME` |
| `pin SLOT`, `unpin SLOT` | SLOT (1-72) pinned (loaded in the background) or unpinned (it ends unless on screen) |
| `contexts` | the presets in memory: `context BANK SLOT [foreground] [pinned] NAME` |
| `lua SLOT TEXT` | Lua run in the state of SLOT's preset in memory (a pinned one too), as SysEx `08 0D` does in the foreground's |

NAME carries `%XX` for a space, a control character, `%` and bytes above 127. VALUE is
printed with 9 significant digits, so a float goes over unchanged. `tools/electra_sim.py`
collects the datagrams: `expect pipe BANK SLOT NAME [MIN MAX]`.

### Tests

- `tests/pipes.sim` (fixtures `tests/fixtures/pipes/receiver.*`, `sender.*`): acquire, send,
  release and their errors, 16 pipes, a preset's own pipe (deferred, in order, with the time),
  re-subscribing, unsubscribing, a burst of 100 into a queue of 64, a function sending to its
  own pipe (20 passes, no re-entry), a function that raises, samples from the host and to it,
  and a preset switch dropping everything.
- `tests/pipes.sh`: the fixtures with the sender pinned (`--pin 2`, one process): its ramp
  reaches the receiver's subscription steadily (about 50 samples a second, each 0.01 on, the
  time within 100 ms of now), and the receiver's pipe reaches a subscription in the pinned
  preset (set up with the control port's `lua 2 ...`).
- `tests/contexts.sim`: two contexts, MIDI in to both, a background timer and clock running
  across switches, pipes both ways, the background's changes kept out of the screen, `02 52`,
  `02 41`, `7E 62` and `7E 63`, onEnter/onLeave, AYE suspended and resumed as it was, BEE
  unpinned (suspended, frozen) and pinned again (running on). `tests/lifecycle.sim`: the
  suspended state (no MIDI, timer, pipes; notes and clock stopped, Continue on resume),
  eviction with `onExit`, an upload ending a suspended preset.
- `tests/realworld.sh`, "pipes": Send LFO pinned in slot 2 with its pipe named `lfo1` (typed
  into its text box with `lua 2 ...`), Euclidean on screen with MOD SLOT 2. Euclidean's
  `modRawValues[1]` swings the LFO's full -1..1 within 1.5 s, and its `applyModulation` turns
  that into channel 1's velocity offset (depth 50). Then Send LFO, SYNC on, follows a clock
  sent into Port 1 at 125 BPM (`getBpm`, its `transport.onClock` without
  `transport.enable()`). No Lua error.

### Still open

- Check against a real mk2: whether a preset hears its own pipes, the limits (16, 32, 64, 31
  characters), what `send` and `release` return, whether `acquire` of a name in use raises.
- The mk2's pinning UI and SysEx (per-preset contexts S4).
- The embedding API (TODO.md): the host side has samples with a time now; a stream with a
  finer clock and the parameter values is the rest.

## Host issue found on the way

The UDP control port read at most 1500 bytes per datagram (`host/linux/control.cpp`,
`controlPoll`). A longer command was cut, and still answered "ok". So a long
`vmidi send ctrl F0 … 08 0D <lua> F7` ran nothing. Fixed: it takes a whole datagram (up to
64 KB) and answers "error: command too long" when one is longer (`MSG_TRUNC`).
