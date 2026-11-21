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
reads "LFO running". What it needs next: real data pipes (`pipe.acquire/send`, the stub
raises, so it only draws and sends CC), and a native Mini layout.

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
5. The internal callbacks, like the incoming ones, run only while `transport.enable()` is in
   force. Both presets call it.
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
| `pipe.release (stub)` | 1 |
| `pipe.send (stub)` | 1 |

- (Done in batch 2: control events and their constants, `b89dbec`; after it the check finds
  nothing for Cartesian or Euclidean.) `EVENT_SOURCE_TOUCH`, `EVENT_TYPE_BEGIN`,
  `EVENT_TYPE_END`: the arguments of a control's "events" actions (preset format: `"events": [{ "source": "touch", "event": "begin",
  "actions": [{ "type": "lua", "function": ... }] }]`). The mk1 firmware does not read
  `events` at all, so Euclidean's tap tempo and Cartesian's touch actions never run. A
  feature to add, not just constants (TODO.md).
- `pipe.*`: the stub (TODO.md: real data pipes).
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
| `pipe` | Send LFO | `acquire`, `send`, `release`: data pipes between presets/modules (undocumented) | none ("Not implemented" in LUA-API.md) | stubs that do nothing and return failure, so scripts take their fallback |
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

## Host issue found on the way

The UDP control port read at most 1500 bytes per datagram (`host/linux/control.cpp`,
`controlPoll`). A longer command was cut, and still answered "ok". So a long
`vmidi send ctrl F0 … 08 0D <lua> F7` ran nothing. Fixed: it takes a whole datagram (up to
64 KB) and answers "error: command too long" when one is longer (`MSG_TRUNC`).
