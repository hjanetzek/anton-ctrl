# The Lua extension API

What a preset's Lua script can call on this controller, and what the firmware
calls back. Written against the mk2's published API: where a name differs from
the mk2's, both are accepted, and where something is missing it is listed under
[Not implemented](#not-implemented) with the reason.

The API is in two halves. `src/Lua/` holds what belongs to the firmware itself
and is compiled into every app - MIDI, the timer, transport, the window, the
controller, SysexBlock. `apps/controller/src/Lua/` holds what belongs to the
MIDI Controller app and exists only when that app is built - the preset model,
the parameter map, the graphics library.

---

## Modules

### `midi` — `src/Lua/luaMidi.cpp`

Every send function takes either `(port, ...)` or `(interface, port, ...)`.
Left out, the interface defaults to all of them. The optional trailing flags -
`lsbFirst`, `resetRpn` - take `true` / `false` or `0` / `1`.

| Function | Notes |
| --- | --- |
| `sendMessage([interface,] port, midiMessage)` | `midiMessage` is a table with `type` and the fields that type needs |
| `sendControlChange([interface,] port, channel, controllerNumber, value)` | |
| `sendNoteOn([interface,] port, channel, noteNumber, velocity)` | |
| `sendNoteOff([interface,] port, channel, noteNumber, velocity)` | |
| `sendProgramChange([interface,] port, channel, programNumber)` | |
| `sendPitchBend([interface,] port, channel, value)` | `value` is −8191..8192 |
| `sendAfterTouchPoly([interface,] port, channel, noteNumber, pressure)` | |
| `sendAfterTouchChannel([interface,] port, channel, pressure)` | |
| `sendClock([interface,] port)` | |
| `sendStart([interface,] port)` | |
| `sendStop([interface,] port)` | |
| `sendContinue([interface,] port)` | |
| `sendActiveSensing([interface,] port)` | |
| `sendSystemReset([interface,] port)` | |
| `sendTuneRequest([interface,] port)` | |
| `sendSongSelect([interface,] port, songNumber)` | |
| `sendSongPosition([interface,] port, position)` | |
| `sendSysex([interface,] port, data)` | `data` is an array of 7-bit bytes without `F0`/`F7`, or a `SysexBlock` |
| `sendNrpn([interface,] port, channel, parameterNumber, value [, lsbFirst [, resetRpn]])` | `resetRpn` defaults to true |
| `sendRpn([interface,] port, channel, parameterNumber, value)` | |
| `sendControlChange14Bit([interface,] port, channel, controllerNumber, value [, lsbFirst])` | |
| `sendControlChange14(...)` | the mk2's name for the same function |
| `flush()` | pushes the output queue out now |
| `at([time])` | the mk2's: every message sent after it is held until `time` (the `schedule.now()` clock, ms; a fraction allowed), at most ten seconds ahead; `at()` sends at once again. SysEx is never held; at most 256 messages are |
| `getPending()` | how many of the preset's messages `at` holds now |

`midi.at` on the host (Anton): with a timed output (the source's JACK client or host-I/O
port; not ALSA) a held message keeps its time to the microsecond and is handed to that output
up to the MIDI horizon (the period and 2 ms, `anton_options.midi_horizon_us`) before its time,
stamped; it goes out at its time's frame, a period later as everything the firmware sends,
however busy the firmware is meanwhile (another preset's load, a repaint). Handed over, it no
longer counts in `getPending()` and is no longer dropped when the preset is suspended or ends:
the note offs of that end go after it. Without a timed output, and on the unit, the output timer
sends it when due (1 ms grid), as on the mk2.

Callbacks. Each is called only if the script defines it; the firmware looks for
them once, when the preset loads. `midiInput` is a table of `interface` and
`port`.

`midi.onMessage(midiInput, midiMessage)`,
`midi.onNoteOn(midiInput, channel, noteNumber, velocity)`,
`midi.onNoteOff(midiInput, channel, noteNumber, velocity)`,
`midi.onControlChange(midiInput, channel, controllerNumber, value)`,
`midi.onProgramChange(midiInput, channel, programNumber)`,
`midi.onAfterTouchPoly(midiInput, channel, noteNumber, pressure)`,
`midi.onAfterTouchChannel(midiInput, channel, pressure)`,
`midi.onPitchBend(midiInput, channel, value)`,
`midi.onSongSelect(midiInput, songNumber)`,
`midi.onSongPosition(midiInput, position)`,
`midi.onClock(midiInput)`, `midi.onStart(midiInput)`, `midi.onStop(midiInput)`,
`midi.onContinue(midiInput)`, `midi.onActiveSensing(midiInput)`,
`midi.onSystemReset(midiInput)`, `midi.onTuneRequest(midiInput)`,
`midi.onSysex(midiInput, sysexBlock)`.

On the host (Anton) `onNoteOn`, `onNoteOff` and `onAfterTouchPoly` get the note's id as a fifth
argument, `sendNoteOn` answers the id of the note it sent, and `midi.onNoteExpression` is called
too: "Note ids and per-note expression" under Anton extensions.

### `transport` — `src/Lua/luaTransport.cpp`

`enable()`, `disable()`, `isEnabled()`.

Callbacks: `transport.onClock(midiInput)`, `onStart`, `onStop`, `onContinue`,
`onSongSelect(midiInput, songNumber)`, `onSongPosition(midiInput, position)`.

The transport handlers are a cheaper path to the clock than `midi.onClock`:
they are wired only while `transport.enable()` is in force.

### `timer` — `src/Lua/luaTimer.cpp`

`enable()`, `disable()`, `isEnabled()`, `setPeriod(millis)` (10..60000),
`getPeriod()`, `setBpm(bpm)` (1..6000), `getBpm()`.

Callback: `timer.onTick()`.

### `controller` — `src/Lua/luaController.cpp`

| Function | Answers |
| --- | --- |
| `uptime()` | milliseconds since reset |
| `getModel()` | `"mk1"` |
| `getNumModel()` | `MODEL_MK1` |
| `getFirmwareVersion()` | e.g. `"v3.5.4"` |
| `getFirmwareNumVersion()` | e.g. `300500400` |
| `require(model, minimumVersion)` | raises if this controller does not meet it |
| `isRequired(model, minimumVersion)` | the same as a boolean |

`model` is a name (`"mk1"`) or a number (`MODEL_MK1`); `minimumVersion` is a
string (`"3.5.4"`, `"v3.5"`, `"3"`) or the numeric sequence. Either argument may
be omitted.

### `logger` — `src/Lua/luaLogger.cpp`

`write(format, ...)` writes one line to the log, as `print()` does and with its
`lua: ` prefix, but formatted in one call: `print()` makes each argument a
message of its own. The conversions are `string.format`'s - `%d %i %u %c %o %x
%X`, `%a %A %e %E %f %F %g %G`, `%s` and `%%` - with flags `-+ #0`, a width and
a precision of up to two digits each. `%s` takes any value, through
`tostring()`. A missing argument or another conversion raises, as
`string.format` does. A log message holds about 190 characters of text, and a
longer line is cut there. The mk2's function.

```lua
logger.write("cutoff %d -> %5.1f Hz (%s)", value, hz, device:getName())
```

### `bytes` — `src/Lua/luaBytes.cpp`

The byte handling a preset that talks to an instrument needs: hex, 7-bit
packing, nibbles, checksums. Every function takes its data as a Lua string or
an array of numbers 0..255, and answers an array - except `toHex` and
`toString`, which answer a string. All pure, so they work at load time too. The
mk2's functions.

| Function | Answers |
| --- | --- |
| `toHex(data [, separator])` | `"F04110F7"`, or with a separator `"F0 41 10 F7"` |
| `fromHex(text)` | the bytes; anything that is not a hex digit separates, and a `0x` prefix is skipped. Raises when the text ends on half a byte |
| `pack7(data)` | seven bytes as eight, the first carrying their top bits, lowest first - the MIDI convention for 8-bit data in SysEx |
| `unpack7(data)` | the reverse |
| `toNibbles(data [, highFirst])` | each byte as two 4-bit values, high first unless `highFirst` is `false` |
| `fromNibbles(data [, highFirst])` | the reverse; raises on an odd count |
| `checksum(data [, kind])` | `"roland"` (the default: the 7-bit value that makes the sum a multiple of 128), `"sum"` or `"xor"`, all 7-bit |
| `toString(data)` | the bytes as a Lua string, for `midi.sendSysex` or `string.find` |

### `window` — `src/Lua/luaWindow.cpp`

`repaint()`, `clear()`, `stop()`, `resume()`,
`addAndMakeVisible(component)`, `findChildById(id)`.

`stop()` and `resume()` bracket a run of drawing so the display is not
repainted halfway through it.

### `graphics` — `src/Lua/luaGraphics.cpp`

Only from a control's paint callback; called from anywhere else it raises,
because outside a paint the shapes would land wherever the last component left
the drawing window. The measuring and colour functions are the exception - they
touch no framebuffer and may be called at load.

| Function | |
| --- | --- |
| `setColor(colour)` | 24-bit `0xRRGGBB` |
| `setBackgroundColor(colour)` | what anti-aliased text is blended onto |
| `drawPixel(x, y)` | |
| `drawLine(x1, y1, x2, y2)` | |
| `drawRect(x, y, width, height)` / `fillRect(...)` | |
| `drawRoundRect(x, y, width, height, radius)` / `fillRoundRect(...)` | |
| `drawTriangle(x1, y1, x2, y2, x3, y3)` / `fillTriangle(...)` | |
| `drawCircle(x, y, radius)` / `fillCircle(...)` | |
| `drawEllipse(x, y, radiusX, radiusY)` / `fillEllipse(...)` | |
| `fillCurve(x, y, radius, segment)` | one quadrant |
| `drawArc(x, y, radius, fromDegrees, toDegrees [, thickness])` | degrees clockwise from twelve o'clock |
| `print(x, y, text, width, align [, fontface, size, spacing])` | |
| `getTextWidth(text [, fontface, size, spacing])` | |
| `getTextHeight([fontface, size])` | |
| `rgb(red, green, blue)` | a colour from three channels |
| `dim(colour, factor)` | the panel's own darkening |
| `blend(from, to, position)` | `position` 0..1 |

The same functions as the mk2's, with the same arguments.

### `parameterMap` — `apps/controller/src/Lua/luaParameterMap.cpp`

| Function | |
| --- | --- |
| `get(deviceId, type, parameterNumber)` | the stored MIDI value |
| `set(deviceId, type, parameterNumber, midiValue)` | stores, sends, and calls back |
| `updateValue(deviceId, type, parameterNumber, midiValue)` | stores and repaints only - no MIDI, no callback |
| `apply(deviceId, type, parameterNumber, midiValueFragment)` | ORs a fragment into the value |
| `modulate(deviceId, type, parameterNumber, modulationValue, depth)` | sends a modulated value without storing it: the stored MIDI value plus `depth * modulationValue`, rounded, clamped to the message's range (a negative modulation pulls it down) |
| `getValues(deviceId, type, parameterNumber)` | the `ControlValue`s bound to that parameter |
| `map(deviceId, type, parameterNumber)` | a closure: called with a number it sets, called with none it gets |
| `resetAll()` | every value to zero |
| `resetDevice(deviceId)` | one device's values to zero |
| `keep()` / `recall()` / `forget()` | the snapshot the map keeps across a preset load |
| `print()` | the whole map, to the log |
| `send(...)` | deprecated; validates its arguments and does nothing |

Callback: `parameterMap.onChange(controlValues, origin, midiValue)`. `origin` is
`INTERNAL`, `MIDI` or `LUA`.

### `preset` — `apps/controller/src/Lua/luaPreset.cpp`

No functions; five callbacks, the mk2's. As on the mk2 (UG p32, LX p6, p64), a
preset stays in memory once loaded: switching away from it does not end it.
Not pinned, it is **suspended** - no MIDI in, timer ticks, schedule, pipe
samples or clock until it is shown again - and coming back to it resumes it as
it was, without re-initialising it. Pinned (the PIN PRESET button,
`togglePinPreset`), it keeps running in the background. At most four suspended
presets are kept (the host's `--max-suspended`); beyond that the least
recently shown one ends.

| When | Called, in order |
| --- | --- |
| A preset is loaded: switched to for the first time (or after it ended), reloaded, uploaded into the current slot, at power-on | the script's main chunk, `preset.onLoad()`, the initial values, `preset.onReady()`, `preset.onEnter()` |
| It is left for another preset (suspended, or pinned and running on) | `preset.onLeave()` |
| It is shown again | `preset.onEnter()` |
| It ends: reloaded, removed, its files replaced, evicted as the least recently shown suspended preset | `preset.onLeave()` if it is on screen, then `preset.onExit()` |
| Only its Lua script is replaced, by an upload | the old script's `preset.onExit()`, then the new script's main chunk, `preset.onLoad()`, `preset.onReady()`, `preset.onEnter()` |

`onExit` is not called on a switch (LX p64). When a preset is suspended, what
it holds with `midi.at` gets its note-offs and the rest is dropped, the notes
its script left sounding get note-offs, and a running internal clock sends
Stop to its outputs (no callback runs); resumed, the clock sends Continue and
runs on, and the waits of `schedule.after`/`every` resume where they were.

`onReady` and `onEnter` come on the first repaint pass after the load, once the
parameter map has been brought up to date. A preset left before that pass never
had `onEnter`, and gets no `onLeave` either - only `onExit`. Replacing the
script calls `onExit` without `onLeave`, as the mk2 does: the preset stays on
the screen. Sleep, power-off and a reboot call nothing, on either model.

`preset.userFunctions` is a table the script writes rather than a function it
calls: what the preset offers under FUNCTIONS, one entry per knob.

```lua
preset.userFunctions = {
    pot1 = { name = "DEFAULTS",
             call = function() commands.run("setAllDefaultValues") end },
    pot2 = { name = "PAGE 1",
             call = function() commands.run("switchPage", 1) end,
             close = true }
}
```

`name` goes on the button, `call` is what running it does, and `close` asks for
the window to be put away afterwards. The same entries are reachable as the
`runUserFunction` command, so a hardware button or an incoming MIDI message can
fire one without the window being open - see COMMANDS.md.

### `patch` — `apps/controller/src/Lua/luaPatch.cpp`

`requestAll()`.

Callbacks: `patch.onRequest(device)`,
`patch.onResponse(device, responseId, sysexBlock)`.

### `pages` — `apps/controller/src/Lua/luaPage.cpp`

`get(pageId)`, `getAll()`, `getActive()`, `display(pageId [, controlSetId])`,
`setActiveControlSet(controlSetId)`, `getActiveControlSet()`,
`setControlSetIndicatorVisible(shouldBeVisible)`,
`isControlSetIndicatorVisible()`; the host build adds `showDetail(pageId)`,
`closeDetail()` and `getDetail()` (Anton extensions, "Detail pages" below).

Callback: `pages.onChange(newPageId, oldPageId)`.

A page object adds `lockActiveControlSet(shouldBeLocked)`, which holds the page
on the control set it is showing, and `isActiveControlSetLocked()`. While
locked, the control set buttons and `pages.setActiveControlSet()` do not move
the page, and paging back to it lands on the held set. A lock taken before the
preset is on the screen, as in `preset.onLoad()`, holds the set the page opens
on. It lasts until unlocked or the preset is loaded again.

### `surface` — `apps/controller/src/Lua/luaSurface.cpp`

The surface contract (the host's `docs/surface-link.md` §6b): the active row
and the selected control, which a surface (a controller driving this one's
pages) follows. This firmware's module, not the mk2's.

| Function | |
| --- | --- |
| `setRow(r)` | row 1-6: control set (r - 1) / 2 + 1, its upper half (pots 1-6) for odd r, the lower (pots 7-12) for even r. `true`, or `false` when out of range or the page holds another control set |
| `getRow()` | the active row, 1-6 |
| `select(id)` | selects a control of the current page (0: none) and frames it; `true`, or `false` when it is not one (the selection is then unchanged). A hidden control is selected without a frame |
| `getSelected()` | the selected control's id, 0 for none |
| `onRowChange(r, origin)` | defined by a script: called after each change of the row |
| `onSelect(id, origin)` | the same for the selection |

`origin`: 0 the device itself (buttons, keys, touch), 1 SysEx, 2 Lua. A page
switch resets the row to the upper row of the set the page opens on and the
selection to none; a control-set switch selects its upper row. These carry
the origin of what caused them (`pages.display` and `pages.setActiveControlSet`
are Lua's).

```lua
function surface.onRowChange(row, origin)
    print("row " .. row .. (origin == 2 and " (mine)" or ""))
end
surface.setRow(4)
```

### `controls` — `apps/controller/src/Lua/luaControl.cpp`

`get(controlId)`, `print()`.

### `groups` — `apps/controller/src/Lua/luaGroup.cpp`

`get(groupId)`.

### `devices` — `apps/controller/src/Lua/luaDevice.cpp`

`get(deviceId)`, `getByPortChannel(port, channel)`,
`create(deviceId, name, port, channel)`.

### `overlays` — `apps/controller/src/Lua/luaOverlay.cpp`

`get(overlayId)`,
`create(overlayId, {{value=, label=, bitmap=}, ...})`.

### `events` — `apps/controller/src/Lua/luaEvents.cpp`

`subscribe(eventFlags)` - an OR of `PAGES`, `CONTROL_SETS`, `POTS`, `TOUCH`,
`BUTTONS`, `WINDOWS`, `USB_HOST_PORT`, or `NONE`. `setPort(port)` chooses the
port the events are reported on.

Callbacks: `events.onPageChange(newPageId, oldPageId)`,
`events.onPotTouchChange(potId, controlId, touched)` (also accepted under the
older name `events.onPotTouch`),
`events.onUsbHostChange(port, eventType)`.

### `commands` — `apps/controller/src/Lua/luaCommands.cpp`

| Function | What it does |
| --- | --- |
| `run(name [, parameter])` | asks the instrument for one of the things it can do |
| `exists(name)` | whether a name is one it has |
| `getNames()` | every name, as an array |

`run` is the same road a button on the panel, a MIDI control assignment and a
host over SysEx take, so a script cannot ask for anything they cannot. It
returns whether the command ran, and raises only when the name is not one the
instrument has. Every name is in COMMANDS.md.

```lua
commands.run("openPresetMenu")
commands.run("switchPage", 3)
```

### `info` — `apps/controller/src/Lua/luaInfo.cpp`

`setText(text)`, `getText()`. Twenty characters, in the bottom bar.

### `schedule` — `apps/controller/src/Lua/luaSchedule.cpp`

Functions run later, or when a combination of notes is held. The mk2's module,
with its names, arguments and answers. `timer.onTick` is unchanged; this is for
what a preset used to multiplex into it by hand.

| Function | |
| --- | --- |
| `after(ms, fn, ...)` | runs `fn(...)` once, `ms` from now; answers a handle |
| `every(ms, fn, ...)` | runs `fn(...)` every `ms` (at least 1), the first `ms` from now; answers a handle |
| `cancel(handle)` | `true` when it was still waiting; works for `whenNotes` handles too |
| `now()` | `millis()` |
| `stats()` | `pending`, `ran`, `errors`, `worstOverrun` (ms), `capacity`, `whenNotes` |
| `whenNotes(notes, fn [, options])` | runs `fn(device, held, match)` when the notes are held; answers a handle |

Thirty-two functions may wait at once, and thirty-two `whenNotes` triggers. A
repeating function is re-armed from when it ran, not from when it was due, so
one that fell behind does not fire a burst to catch up. One that raises is
dropped and counted in `errors`. Everything waiting is dropped when the preset
is loaded again or another is.

They run from a task in the main loop every millisecond, so a due function can
wait a few milliseconds behind a repaint or a SysEx message. Nothing stops one
that never returns - as nothing stops a `timer.onTick` that never returns.

`notes` is a note number or a list of them. A trigger fires on the change that
makes a device's held notes match, and not again until a change has made them
stop matching: a chord held down fires once. `match` has `notes` (the held notes
that made it), `root`, `transpose`, `velocity` (their average) and `spread`
(ms between the first and last press). Options:

| Option | |
| --- | --- |
| `device` | a `Device` or a device id; every device of the preset when left out |
| `exact` | nothing else may be held |
| `anyOctave` | notes by name: C is C in every octave |
| `anyKey` | the same shape on any root |
| `minVelocity`, `maxVelocity` | every matching note within 0..127 |
| `within` | the notes pressed within this many ms of each other, 0..60000 |
| `once` | the trigger is removed when it fires |
| `onRelease` | `fn(device, held)` when the notes stop matching |

A note belongs to the device the preset hands that port and channel to. The held
notes are followed from power-on, preset or none, so a trigger set while a chord
is already down sees it. On the host (`ANTON_HOST`) each preset context keeps
its own, from its load on, of the messages that reach it: the anton
library's sources each have their own MIDI input, and notes held on one source's
input are not held for another. A Note Off, a Note On of velocity 0, All Sound Off,
All Notes Off, the mode messages and a System Reset release notes; the sustain
pedal does not. On the host each held note has its id (Anton's note ids, below): a
held note's table has `id` (of a number held twice, the newest press's), and two
notes of one key with different ids (two sources into one chain) are held both
until each one's own note off.

### `helpers` — `apps/controller/src/Lua/luaHelpers.cpp`

`slotToBounds(slot)`, `boundsToSlot({x, y, width, height})`, `delay(millis)`
(1..5000).

The arithmetic between a knob and what it drives, the same as the mk2's. All
pure, so they work at load time too.

| Function | Answers |
| --- | --- |
| `clamp(value, low, high)` | `value` held to the range; `low` and `high` may come either way round |
| `map(value, inLow, inHigh, outLow, outHigh)` | `value` moved from one range to the other, held to the output range. An empty input range raises an error |
| `scale(value, inLow, inHigh, outLow, outHigh [, curve])` | `map()` with the position raised to `curve` first: above 1 the low end gets more of the travel. `curve` defaults to 1 and must be above 0 |
| `midiToSigned(midiValue [, bitWidth [, signMode]])` | a MIDI value read as a signed number: `midiToSigned(127)` is `-1` |
| `signedToMidi(value [, bitWidth [, signMode]])` | a signed number as MIDI, clamped to what the width holds: `signedToMidi(-64)` is `64` |

`bitWidth` is 1 to 14 and defaults to 7; `signMode` is `"twosComplement"` (the
default) or `"signBit"`. A MIDI value wider than `bitWidth` raises an error
rather than being masked.

---

### `pipe` — `apps/controller/src/Lua/luaPipe.cpp`

Data pipes, the mk2's module: a preset sends samples down a named pipe, other
presets (and itself) subscribe to it by the sender's preset slot and the name.
Undocumented on the mk2; the semantics are inferred from Send LFO and Euclidean
1.2 (docs/mk2-lua-gaps.md "Data pipes" in the host build).

| Function | |
| --- | --- |
| `acquire(name)` | a pipe of the running preset (name 1-31 characters); answers an integer handle, the same one for a name already acquired. Raises when all 16 are in use |
| `send(handle, value)` | one sample, a number (sent as a 32-bit float); `true`, or `false` when the handle is not acquired. Nobody listening is not an error |
| `release(handle)` | `true`, or `false` when it was not acquired |
| `subscribe(bank, slot, name, fn)` | `fn(value, time)` for each sample on the pipe `name` of the preset in bank 1-6, slot 1-12 (`time`: when it was sent, ms on the `schedule.now()` clock). The same bank, slot and name again replaces `fn`. At most 32 |
| `unsubscribe(bank, slot, name)` | `true`, or `false` when there was no such subscription |
| `isAvailable()` | `true` |

`send` only queues: 64 samples per subscription, the oldest dropped when full.
The functions run from the scheduler task (every millisecond), not inside
`send` and not inside a paint; a function sending to a pipe it hears is called
again on the next pass, not recursively. A preset's pipes and subscriptions end
with it. On the host build the samples also reach the host: pinned presets
running as instances of their own (`--pin`), and the control port's `pipe`
commands.

## Anton extensions

What the host build (Anton, `ANTON_HOST`) adds to the API. The units' firmware has none of
it: a preset checks before it uses it (`if modulation then ... end`).

### `modulation` — `apps/controller/src/Lua/luaModulation.cpp`

Modulation computed natively: LFOs, envelopes and step sequences sampled at 1 kHz (`RATE`)
from the MIDI clock's interrupt, each driving up to four targets. The script sets them up and
changes their parameters; no Lua runs per sample. Every value is computed from the time (a
free phase anchored when the rate changes, or the transport's position), so a late sample is
still the waveform's at its time. A modulation belongs to the preset that made it and ends with
it (reloaded, switched away from and evicted, unloaded); it is not part of the state: the script
makes it again at its load. Design and figures: docs/modulation.md in the host build.

| Function | |
| --- | --- |
| `lfo(options)` | an LFO: a `Modulation` |
| `envelope(options)` | an envelope (AD, or ADSR with `sustain`), triggered by `:trigger()` or by notes |
| `steps(options)` | a step sequence: `values` (1-256), one a step, `glide` into each |
| `stopAll()` | ends every modulation of the preset; answers how many |
| `position()` | the preset's transport: beats (quarter notes), rolling, tempo (BPM) |
| `stats()` | `rate`, `active` (the preset's), `allActive`, `samples`, `missed`, `sent`, `coalesced`, `dropped`, `errors`; on the host also `ahead` (samples published ahead of their time: the lane lookahead, anton.h) , `revisions` (its revision markers), `revisedRecords` (the samples they made again), `aheadSent` (parameter messages made ahead for a timed output) and `aheadRevisions` (their revisions), `exprAhead` (expression values made ahead, API 26) and `exprRevisions`, and the per-note voices' `voicesStarted`, `voicesReleased`, `voicesStolen`, `voicesFreed`, `voiceValues` (sent to their notes), `voiceUnmatched` (no such note), `voiceRevisions` |
| `RATE` | 1000, samples a second |

Options (each optional):

| Option | | Default |
| --- | --- | --- |
| `shape` | LFO: `"sine"`, `"triangle"`, `"saw"` (up), `"ramp"` (down), `"square"`, `"random"` (sample and hold), `"smooth"` (smooth random), `"table"` | `"sine"` |
| `table` | LFO: 2-256 numbers, one cycle, linearly interpolated (cyclic); implies `shape = "table"` | |
| `rate` | cycles a second (steps: steps a second), 0.0001-1000 | 1 (steps 4) |
| `sync` | follow the transport instead of `rate`: a division `"1/4"` (a beat), `"1/16"`, `"1/8T"` (triplet), `"1/4."` (dotted), `"2 bars"` (of 4/4), or beats as a number; a cycle (a step) that long, phase-locked to the clock's position; `false` back to `rate` | |
| `phase` | added to the phase, in cycles (0.25: a quarter cycle on) | 0 |
| `start` | the time (`schedule.now()` clock, ms) the cycle (sequence) starts at phase 0 | now |
| `width` | square: the high part of the cycle; triangle: where it peaks (0-1) | 0.5 |
| `depth`, `offset` | the output is `offset + depth * generator` | 1, 0 |
| `bipolar` | LFO: -1..1 (`false`: 0..1); envelope: 0..1 (`true`: -1..1) | LFO `true`, envelope `false` |
| `seed` | the random shapes' sequence (the same seed, the same values) | 1 |
| `glide` | steps: the part of a step spent gliding from the previous value (0-1); the `"random"` LFO shape: the part of a cycle eased (a half cosine) from the value before, 0 sample and hold, 1 always moving | 0 |
| `attack`, `decay`, `sustain`, `release` | envelope, seconds and a level 0-1; without `sustain` it is AD (back to 0 after the decay) | 0.01, 0.3, none, 0.3 |
| `note`, `channel` | envelope: triggered by a note on of the preset's MIDI in (`true`: any note, or a number), released by its note off (of the note that last triggered it; a Note On of velocity 0 is one; on the host that note's by its id, not another of its number from another source); `channel` 1-16 (any by default) | |
| `legato` | envelope from notes: a note on while another of its notes is held does not start a new attack, the envelope goes on where it is (attack, decay or sustain); only the last held note's note off releases it. A note number counts once whatever its channel. `:trigger()` and `:release()` are unaffected | `false` |
| `velocity` | envelope: the trigger's velocity scales the peak; a number 0-1 is how much (the peak `1 - v + v * velocity`; `true` is 1) | `false` |
| `target` | one target table or a list of up to four (below) | none |
| `perNote` | envelope, LFO (the host's, API 26): a voice for each note (below, "Per-note modulation"); its targets `{ expression = kind }` only | `false` |
| `notes` | `perNote`: the notes it follows: `"in"` (those reaching the preset; the unit's thru keeps their ids on the way out), `"out"` (those the preset sends: its patterns', its script's), `"both"` | `"in"` |

Targets:

| Target | |
| --- | --- |
| `{ pipe = name }` | a data pipe of the preset (as `pipe.acquire`): every sample to the host (the library's lanes), to the firmware's own subscribers at most 100 a second. The modulation declares its output's range on the pipe (the host's lanes report it from the start): `0..1` (an LFO with `bipolar = false`, an envelope, steps of values 0-1) or `-1..1`, as far as `offset + depth` keeps it within; none when it does not |
| `{ output = N [, name = "..."] }` | output N (1-4) of the preset's slot: in the anton.lv2 plugin its CV output `lane_N` (every sample, at its frame) and its control output `lane_N_value`. Outputs 1 and 2 are bipolar (-1..1), 3 and 4 unipolar (0..1): an LFO's or an envelope's generator takes the output's polarity (as `bipolar = true` on 1-2, `false` on 3-4: a unipolar LFO on output 1 swings -1..1, a bipolar one on output 3 0..1, an envelope belongs on 3 or 4), then `offset + depth`, held to the output's range; steps' values as they are, held to it. `name` (1-31 characters; default `LFO`, `Envelope` or `Steps`) names the output for the host (the plugin's shared memory `LANES`, anton_lanes `label`). In the plugin it is the data pipe `outN` of the preset (as `{ pipe = "outN" }`, the values in the output's range; a script's own `pipe.send` on `outN` reaches the output too, held, not interpolated). Outside the plugin (the standalone host, zynthian's in-process engine: the slot has no host-I/O port when the modulation is made) it is inert: no lane `outN`. There a modulation with no `{ pipe = ... }` target of its own has one ordinary lane named after its (first) output's `name` instead, with its own values and range, so its signal is still there |
| `{ control = id [, value = valueId] }` | the control value's parameter, as `parameterMap.modulate`: its MIDI out sends `base + value * (max - min)`, the base being its stored value, without storing it (no callbacks, no formatters); sent only when the MIDI value changes, at most `rate` times a second (default 200 on the host, 100 on the unit, up to 1000). `mode = "set"`: `min + value * (max - min)`. On the host with a timed output (a JACK client, a host-I/O port) the messages are made ahead to the MIDI horizon, stamped with their grid times and placed at their frames (a 14-bit pair or an NRPN at one frame); an event that changes the curve revises what was made ahead |
| `{ device = id, type = PT_*, number = n }` | the same, by parameter. CC 7/14 bit, NRPN, RPN, pitch bend and aftertouch only |
| `{ fn = function(value, time) ... end [, rate = 20] }` | a Lua function with the latest sample and its time (`schedule.now()` clock), at most `rate` times a second (0.1-100), from the main loop |
| `{ expression = kind [, range = st] [, rate = hz] }` | every note the preset sounds: that expression of each (`"pitch"`, `"pressure"`, `"timbre"`; Anton's note ids, below "Note patterns") |

Methods of a `Modulation`:

| Method | |
| --- | --- |
| `set(options)` | changes any option but `target` (a new rate goes on from the current phase); `true`, `false` when it has ended |
| `stop()` | ends it; `true`, `false` when it had ended already |
| `trigger([velocity])` | envelope: attack from where it is (velocity 0-1); LFO, steps: the cycle (sequence) from its start. Per note: `trigger(velocity, id)`, a voice for the note `id` (one the preset sent: from when it went out) |
| `release()` | envelope: release from where it is. Per note: `release([id])`, the voice of note `id` (`false`: none), every voice without one |
| `value()` | the latest sample and its time (ms); nil when it has ended. Per note: the newest voice's |
| `valueAt(ms)` | the value at a time on the `schedule.now()` clock (for a synced one, near now). Per note: `valueAt(ms, id)`, the voice of note `id` (nil: none) |
| `voices()` | per note: its voices, oldest first, each `{ id, channel, key, velocity, start, placed, released, value }` (`start`: its note on's time, ms; `placed`: when its note on went out, nil not yet; `released`: its note off's time, nil while held; `value`: now) |
| `get()` | its options: `kind`, `shape`, `rate`, `sync`, `phase`, `depth`, `offset`, `bipolar`, `width`, `legato` (an envelope's), `perNote` (and per note `notes`, `voices`: how many), `targets`, `samples` |
| `isRunning()` | whether it has not ended |

At most 16 modulations a preset (64 for all of them). Bad options raise ("failed: ..."); the
calls with a side effect are refused in a paint callback like the rest (paint purity).
A handle that goes out of scope does not stop its modulation (as a timer keeps running):
`stop()` or `stopAll()` does. A synced modulation follows the clock arriving at the preset
(Start, Continue, Stop, Song Position, Clock; the host's JACK transport arrives as these): while
the transport is stopped it runs on at the last tempo, and jumps to the transport's position at
the next Start, Continue or Song Position.

A synced modulation's clock: the first Clock after Start (or Continue) is the downbeat (the Song
Position) itself; until it comes the position holds there. All Notes Off, All Sound Off and the
mode messages (CC 120, 123-127) on its channel let a note-triggered envelope's held notes go (it
is released).

#### Note patterns — `apps/controller/src/Lua/luaPattern.cpp`

Step sequences of notes the engine plays from its interrupt, phase-locked to the preset's
transport (they play while it rolls), with no Lua per step: the script makes them and changes
them, the engine draws each step's probability, places its ratchets, micro timing and swing, holds
its ties and sends every note at its time (on the host's JACK output up to `LOOKAHEAD` ms early,
stamped, so a stall of the firmware thread does not move it). Design and figures:
docs/patterns.md in the host build.

| Function | |
| --- | --- |
| `pattern(options)` | a `Pattern` (16 a preset, 64 in all) |
| `euclid{hits, steps, rotate, note, velocity, gate}` | steps: `hits` spread evenly over `steps` (Bjorklund: E(3, 8) is `x..x..x.`), rotated right; rests `false` |
| `random{steps, density, seed, notes, velocity, gate}` | steps: each a hit with probability `density`, its note one of `notes` (or `note`), `velocity` a number or `{low, high}`; the same seed, the same steps |
| `arp{mode, octaves, gate, velocity, seed, channel, notes, follow, amount}` | steps: the notes held on the preset's input (or `notes`), `mode` `"up"`, `"down"`, `"updown"`, `"downup"`, `"order"` (as pressed), `"random"` (by the seed), over 1-4 `octaves`; empty when nothing is held. On the host each step from a held note has its id as `parent` (a number held twice: its first press, whose velocity it takes); its octaves' steps too; and (API 27) `follow` (`true`, `false` or a list of `"pitch"`, `"pressure"`, `"timbre"`; default all three) and `amount` (0-1, default 1): its note takes the held note's expressions live ("Parents followed" below) |
| `noteLog()` | the notes the preset's patterns sent since the last call: `{t, at, note, velocity, channel, step, timed}` (`t` when it went, `at` its time, ms on the `schedule.now()` clock; velocity 0 an off) |
| `LOOKAHEAD` | how far ahead (ms) notes go out on a timed output |

Options of `pattern` and `set` (each optional):

| Option | | Default |
| --- | --- | --- |
| `steps` | the length (1-64), or the steps as a list (its length the pattern's) | 16 rests |
| `notes` | the steps sparse: `{ {step = 1, note = 36, ...}, ... }` | |
| `division` | a step: `"1/1"` .. `"1/64"`, triplets `"1/8T"`, dotted `"1/4."`, or beats | `"1/16"` |
| `swing` | every second step later by this part of a step, 0-0.75, or `"50%"` .. `"87.5%"` | 0 |
| `channel` | 1-16 | the device's, else 1 |
| `device` | a device of the preset: its port, interfaces and channel | every interface, port 1 |
| `target` | `{device = id}` or `{port = PORT_1 \| PORT_2 [, interface = MIDI_IO \| USB_DEV \| USB_HOST]}` | |
| `transpose`, `octave` | added to every note | 0 |
| `mute` | the steps run on without notes | `false` |
| `playing` | `false`: made stopped | `true` |
| `seed` | probability's draws | 1 |
| `note`, `velocity`, `gate` | the defaults of a step that does not give them | 60, 100, 0.5 |
| `onStep` | `function(step, bar)`, from the main loop, at most once a step while it plays | |
| `parent` | the host's: a note's id (a held note's that triggered or transposed it); its notes are made from that note, during its life, unless their step has its own; `false` none. It ends with that note (below) | none |
| `follow`, `amount` | (API 27) the host's: its notes take their parent's expressions live, `true`, `false` or a list of `"pitch"`, `"pressure"`, `"timbre"`, by `amount` (0-1); a step's own first ("Parents followed" below) | `false`, 1 |
| `rate` | (API 27) free running: this many steps a second (0.1-100) from its start (made playing, `start()`), the transport not looked at; `false`: the transport again | `false` |

A step is a note number, `false` (a rest) or a table: `note` (0-127), `velocity` (`vel`, 1-127;
0 a rest), `gate` (a part of the step, 0-1), `probability` (`prob`, 0-1, drawn each time it
comes), `ratchet` (1-4 notes in the step), `offset` (micro timing, -0.5 .. 0.5 step), `tie` (its
note holds into the next step: no new note on when that one plays the same note, else it ends
just after that one's note on), `active` (`false`: a rest that keeps its data), and on the host
`parent` (a note's id its notes are made from; `false` none: the pattern's), `follow` and
`amount` (API 27: as the pattern's options, for its notes; left out: the pattern's).

**Parents** (the host's; docs/note-ids-plan.md N2): each note on a pattern plays carries its
step's `parent`, else the pattern's, as its parent (each ratchet's note and each pass; a tie's
note keeps the one it began with), "during the parent's life" (the note takes its parent's
modulation as it is meanwhile, as `midi.parent(id)` without `replay`). A parent is let go when its
note ends on the preset's input: its note off (by its id), All Notes Off, All Sound Off or the mode
messages on its channel, a System Reset; the pattern's and the steps' `parent` become none and the
notes made and not yet sent carry none either (a script filling from `arp` again gets the notes
still held). A step whose own `parent` ended is a rest until it is set again (API 28: the arp's
steps of a note let go are not made; their notes made and not sent are dropped); the pattern's
own `parent` ended, it plays on without one. On the host a note handed ahead whose note on comes
at or after its parent's end is not played (nor its note off). `p:get()` and `p:get(i)` give
`parent`, `p:render` lists it on a note's on. `modulation.stats()` adds `parents` (note ons with
one), `parentsEnded` and `afterParent` (API 28: steps not made and notes dropped, their step's
parent ended).

**Parents followed** (the host's, API 27; docs/modulation.md "Parents followed"): a note made
from a note that came in with `follow` (the arp's steps by default; a pattern's or a step's
`follow`; `midi.parent(id, { follow = ... })` for a script's notes) takes that note's expressions
while both sound: its pitch, pressure and timbre (an MPE member channel's bend, channel pressure,
CC 74; poly pressure) as they come in, passed on by the host's audio thread at the frames they
came in at, not by Lua, and the parent's values as they are when the note starts, right after
its note on; `amount` (0-1) of them. With the note's own expression (a per-note envelope on the
notes out) the pitches add (the parent's bend in semitones on top of the note's own); its own
pressure or timbre wins over the parent's once it has one. The parent's channel-wide expression
follows too (API 28): its MPE zone master's bend, channel pressure and CC 74 (a member note's, or
a note played on the master channel: a keygrid in channel mode), else its own plain channel's (a
plain keyboard's pitch wheel); the bend in semitones over that channel's range is added to the
parent's own pitch, the pressure and timbre are the parent's when it has none of its own. Lua's
`midi.thru(false)` still forwards none of them. A replay's note (`midi.parent(id, {
replay = true })`, an echo) does not follow: it takes the parent's modulation from its start. Up
to 16 parents and 16 children each per source; on an output encoded plain the pressure goes as
poly pressure, pitch and timbre are dropped (counted).

**Free running** (API 27): with `rate` a pattern runs on its own clock, step 1 at once when it
starts (made playing, `start()`, `set{rate}` from the transport), a step every 1 / `rate`
seconds; `set{rate = r}` while it plays goes on from the next step at its time; `position()` and
`onStep` follow its own steps, `stop()` ends its notes. MPE Arp (presets/MPE) is one over `arp`'s
steps: it fills them again when the held notes change and starts it at the first note held.

Methods of a `Pattern`:

| Method | |
| --- | --- |
| `set{step = i, ...}` | step i: the fields given (a `note` makes it play); `true`, `false` when removed |
| `set(options)` | the pattern's options, as `pattern` takes them |
| `fill(steps)` | the steps from a list (a generator's), the length its length; an empty list: every step a rest |
| `clear()` | every step a rest |
| `start()`, `stop()` | stop ends its notes; start goes on from the next step |
| `remove()` | ends it (`modulation.stopAll()` removes the preset's patterns too) |
| `isPlaying()` | |
| `position()` | the step the transport is at (1-based), the bar, the beats |
| `get([i])` | the options, `sounding` and `data` (the steps); or step i |
| `render(from, count [, bpm])` | the events of steps `from` .. (counted from the transport's beat 0) on a transport from beat 0 at `bpm` (120): `{beat, note, velocity, step [, parent]}`, offs velocity 0 |

Every note on gets its note off: at its gate's end, and at once when the pattern stops, is muted,
removed or edited away from it, its channel or output changes, the transport stops, the preset
ends or is suspended, or All Notes Off (CC 120, 123-127) arrives on its channel. A note on of a
note the preset's patterns already sound on that channel sends its off first. The calls with a
side effect are refused in a paint callback (paint purity); the generators, `get`, `position`,
`render` are pure. `modulation.stats()` adds `patterns`, `allPatterns`, `sounding`, `notes`,
`noteOffs`, `timedNotes`, `lateUs` (`stats(true)` starts it again), `gapUs`, `lateNotes`,
`skipped`.

```lua
local kick = modulation.pattern{ steps = modulation.euclid{ hits = 3, steps = 8 }, note = 36,
                                 device = 1, division = "1/16" }
kick:set{ step = 4, probability = 0.5, ratchet = 2 }
```

A step's expression (Anton's note ids: "Note ids and per-note expression" below): `pitch`
(`bend` too; semitones off the note's key, -48..48), `pressure`, `timbre` (0..1), each a number
(the value at the note's start) or a curve `{a, b [, c [, d]]}` (spread evenly from the note's
start to its end, linear between, sampled every 10 ms or so, at most 16 times a note; the last
sample just before its off), `false` none. They go to the note the step plays, by its id: each
ratchet's note gets them over its own length, a tied note over the step's. Out of the plain
encoding (MIDI as it is) only pressure arrives, as poly pressure; the host's note ring or MPE
carry the rest. `p:get(i)` gives them back; `p:render` lists them as `{beat, note, step,
expression, value}` (velocity 0) after their note's on. `modulation.stats()` adds `expressions`
(sent).

```lua
local swell = modulation.pattern{ device = 2, division = "1/8", steps = {
    { note = 48, pressure = { 0.1, 0.9, 0.2 } },
    { note = 51, pitch = { 0, 2 } },          -- a glide up a whole tone
} }
```

A modulation target for the notes, too: `{ expression = "pitch" | "pressure" | "timbre" [, range
= semitones] [, rate = hz] }`: every note the preset sounds (its patterns', its script's) gets the
modulation's value as that expression: pressure and timbre 0..1 (a bipolar LFO's -1..1 mapped
there, then `offset + depth`), pitch `offset + depth * generator` times `range` semitones (default
2; a unipolar generator mapped to -1..1). Sent when it changes, at most `rate` times a second
(200 on the host), and to a note that starts at once. On a timed output (API 26) made ahead to
the MIDI horizon as the parameter targets are: each value at its time to the notes sounding then
(from a millisecond after a note's on, before its off), placed at its frame; without one at the
tick.

```lua
modulation.lfo{ rate = 5, depth = 0.3, target = { expression = "pitch", range = 1 } }   -- vibrato
```

**Per-note modulation** (the host's, API 26; docs/modulation.md "Per-note modulation"): with
`perNote = true` an envelope or an LFO keeps a voice for each note it follows (`notes`; `note`
and `channel` filter them, as a note-triggered envelope's), up to 16, keyed by the note's id: the
note's on starts it (an envelope's attack from 0, its peak by the note's velocity as `velocity`
says; an LFO's phase 0 at the note's start), its own note off releases it, and it ends after its
release (an ADSR's `release`, an AD's decay, an LFO's at the off); the pool full, a new note takes
the oldest released voice, else the oldest. Its targets are `{ expression = kind }` only, each
voice's value going to its own note (pitch, pressure, timbre: on an MPE output the note's member
channel's bend, channel pressure, CC 74; plain MIDI only pressure, as poly pressure), through its
release too; made ahead to the MIDI horizon on a timed output, never before the note's on.
`sync`, `start` and `legato` are refused; at most 16 per-note modulations in all. An output encoded
MPE keeps a released note's channel for its tail (the port map's `"mpe": {"release": ms}`, 500 by
default): longer than the release, or the release's end finds no voice.

```lua
if modulation and modulation.stats().voicesStarted then       -- API 26
    env = modulation.envelope{ perNote = true, attack = 0.02, decay = 0.4, sustain = 0.5,
                               release = 0.4, velocity = 0.7, target = { expression = "timbre" } }
    vib = modulation.lfo{ perNote = true, rate = 5, depth = 0.2,
                          target = { expression = "pitch", range = 1 } }   -- each note's own vibrato
end
-- env:voices()[1].value, env:valueAt(schedule.now() + 50, id)
```

### Note ids and per-note expression — `src/Lua/luaMidi.cpp`

Every note a preset sends or hears on the host has an id (an integer, zynthian's note-id form:
`4 << 28 | counter`, Anton's origin), so two notes of one key stay apart and a note's expression
follows it. docs/mpe-plan.md and docs/note-ids-plan.md in the host build. Check before use:
`if midi.sendExpression then ... end`.

| Function | |
| --- | --- |
| `sendNoteOn(...)` | as the mk2's; answers the note's id (velocity 0, a note off: nothing) |
| `sendMessage(...)` | a note on answers its id the same way |
| `sendExpression(id, kind, value)` | an expression for a note the preset sent: `kind` `"pitch"` (`"bend"`; semitones off its key, -96..96), `"pressure"` or `"timbre"` (0..1), clamped; `true` when the note sounds (or is on its way out), `false` when not. `midi.at` holds it as a message. (API 28) Into zynthian's chain (the note ring) each is a per-note expression of the note, pitch clamped to ±48 there |
| `parent(id [, { replay = true }])` | the notes sent after it are made from note `id` (a received note's, a sent one's), until `parent()`: each note on carries it as its parent. Without `replay` the note takes its parent's modulation as it is during the parent's life (an arpeggio's step); with it, the parent's from its start, shifted to the note's start (an echo) |
| `parent(id, { follow = true \| {kinds} [, amount = a] })` | (API 27) as `parent(id)`, and the notes take the parent's expressions live (a note that came in: its pitch, pressure, timbre; `true` all three, or a list of `"pitch"`, `"pressure"`, `"timbre"`), `amount` (0-1, default 1) of them, passed on by the host's audio thread at the parent's frames (modulation's "Parents followed"). Not with `replay` (raises): an echo replays its parent from its start, it does not follow it live. Without `follow` nothing is followed (Lua's default) |
| `thru([on])` | (API 25) the unit's MIDI router's thru for this preset: `false` forwards none of the channel messages meant for it (notes, poly pressure, control and program changes, pitch bend, channel pressure), `true` (the default) as the unit's router settings say. The clock, Start, Stop, Song Position, the other system messages and SysEx are forwarded either way. Answers the setting it had; without an argument only that. Back to `true` when the script ends. For a preset that plays the notes itself from what comes in (an echo, an arpeggiator): with the thru on the next device would get the input's notes too |

| Callback | |
| --- | --- |
| `onNoteOn(midiInput, channel, note, velocity, id)` | the mk2's, the id after (a script that takes four arguments is unchanged) |
| `onNoteOff(midiInput, channel, note, velocity, id)` | the id of the note it ends: its key's oldest sounding (FIFO) |
| `onAfterTouchPoly(midiInput, channel, note, pressure, id)` | the id of the newest note of the key |
| `onNoteExpression(id, kind, value)` | an expression for the note `id`: poly pressure arrives as `"pressure"` (value / 127), after `onAfterTouchPoly`; an MPE member channel's pitch bend as `"pitch"` (semitones over the channel's bend range), channel pressure as `"pressure"`, CC 74 as `"timbre"` (value / 127), each for the newest note sounding on that channel, after `onPitchBend`, `onAfterTouchChannel`, `onControlChange` (which get the message as before). (API 28) In zynthian, a note's per-note expression from its chain's note ring (zynthian's UMP expression records, the note's id the router's): `"pitch"` in semitones off the note's key (±48), `"pressure"` and `"timbre"` 0..1 at their full resolution, on its own (no other callback; a pressure that also came as poly pressure after `onAfterTouchPoly`, as before) |

Ids: a note off ends its key's oldest sounding note (per port and channel), poly pressure belongs
to the newest. The ids of notes that come in are zynthian's where the host reads its router's
ring for the source (anton.h `anton_source_note_rings`, API 23: the router's own, its origin 2,
zynseq's 1, ...), each note off and poly pressure the id of its own note (two sources' notes of
one key stay apart); elsewhere, and for what reaches the port another way, the host's stand-ins
(Anton's origin, the counter's bit 27 set); a preset's own notes get theirs at the send, its patterns' at each
note on (each ratchet, each pass; a tie keeps the note). What the router's thru forwards (API 25)
is the input's note on the way out: its note on, off and poly pressure keep the input's id (no
new id, no parent); `midi.thru(false)` stops it for a preset that plays the notes itself. How the notes leave is the host's: the
port map's encoding per output (include/anton.h `anton_source_ports`): plain MIDI (pressure as poly
pressure, pitch and timbre dropped), zynthian's note ring with each note's id and parent, MPE
(each note on a member channel of a zone, its pitch, pressure and timbre as that channel's bend,
channel pressure and CC 74).

MPE in (the host's, API 24): an MPE device's zones are learned from its MPE configuration
message (MCM: RPN 6 on channel 1 for the lower zone, 16 for the upper), or set by the host (the
port map's `"inputs"`, the standalone's `--mpe-in`). A note on a member channel is a note as any
(its id, its off); the channel's pitch bend, channel pressure and CC 74 are that note's
expressions (`onNoteExpression`; two notes on one channel: the newest's), the bend in semitones
over the channel's range (48 by default; RPN 0 on a member sets it for the zone). The master
channel's (1 or 16) are the zone's, no note's: they come as the messages they are. All Notes Off
and All Sound Off on a member channel end that channel's notes, on the master the zone's. Without
an MCM nothing changes.

```lua
function midi.onNoteOn(midiInput, channel, note, velocity, id)
    midi.parent(id, { replay = true })
    midi.at(schedule.now() + 250)
    local echo = midi.sendNoteOn(PORT_1, channel, note, velocity // 2)
    midi.at()
    midi.parent()
end
```

### Detail pages — `apps/controller/src/Lua/luaPage.cpp`

A page shown as a framed panel over the dimmed current page, as the unit's own detail windows
(a fader's, an envelope's) are drawn: for a step's parameters, a sound's details, anything a
preset wants at hand without leaving its page. A preset marks the page in its file:

```json
"pages": [{ "id": 1, "name": "STEPS" }, { "id": 2, "name": "STEP", "detail": true }]
```

(an editor project's page entry passes `"detail"` through: `tools/eproj_convert.py`). A detail
page is not a page of the navigation: the page selection, next and previous skip it (as a
hidden page); `pages.get(id)` and `pages.getAll()` have it, `page:isDetail()` says so.

| Function | |
| --- | --- |
| `pages.showDetail(pageId)` | the detail page shown over the current page; one shown before closes. `true`, or `false` when the page is no detail page or is the current page |
| `pages.closeDetail()` | closes it; `true`, `false` when none was shown |
| `pages.getDetail()` | the detail page shown (a `Page`), or `nil` |

Callback: `pages.onDetailChange(newPageId, oldPageId)` (0 for none): a detail shown `(new, 0)`,
replaced `(new, old)` or closed `(0, old)`, whoever did it (the script itself, a touch outside
the panel, a page switch, the host's back button); not for a load or a state restore (the
script starts without one), nor when the preset moves off the screen and back (it keeps it).

The panel holds the detail page's controls and groups at their own bounds, framed with a 10
pixel margin around them; lay them out on the page grid where the panel should be (two rows
of one control set, say, rows 3 and 4 in the middle of the screen). Its controls are ordinary
controls: value functions, formatters, Custom controls, MIDI all work. The touches on the panel
are its controls'; a touch outside it closes the detail. The knobs: while it shows, they turn
the detail page's controls of its control set (the lowest control set any of its shown controls
with an input is in), not the page's; when it closes they are the page's again. One detail per
preset at a time; it closes with `pages.closeDetail()`, a touch outside the panel, the page
selection's button, a switch of the current page (`pages.display` of another page, the page
selection, next and previous), a load or reload of the preset, a state restore, and the host's
`anton_detail_close` (a back button). A pinned preset switched away from and back keeps it,
and a preset not on the screen (another source of the host) has one too: the host's page view
(`"overlay"`) and its knobs follow it. Check before use: `if pages.showDetail then ... end`.

A long press: a Custom control's touch callback hears `LONG` (4; the unit's touch layer's long
hold) after a touch held 500 ms without moving, while the finger is still down: `DOWN`,
`MOVE`..., `LONG`, `MOVE`..., `UP`, and no `CLICK` or `DOUBLECLICK` after a touch that had a
`LONG`. A host (zynthian) decides its own hold time and sends `LONG` likewise
(`anton_touch_control` with `ANTON_TOUCH_LONG`). When the callback opens a detail on `LONG`, the
rest of that touch on the screen goes to no control.

```lua
function onTouch(control, event)
    if event.type == LONG and pages.showDetail then
        pages.showDetail(2)
    elseif event.type == CLICK then
        toggleStep(control, event.x)
    end
end
```

`pages.showDetail` and `pages.closeDetail` are refused in a paint callback (paint purity).
The host build's own test preset: `tests/fixtures/detail`.

### `midi.portName`, `midi.portRoute` — `src/Lua/luaMidi.cpp`

What the host made of the unit's MIDI outputs (the library's port map, `anton_source_ports`;
docs/port-map-plan.md in the host build). A preset device sends on its port of every interface at
once; in a host such as zynthian each output means something else (the chain's MIDI, a hardware
port, nothing), and the host names it. Check before use: `if midi.portName then ... end`.

| Function | |
| --- | --- |
| `portName(interface, port)` | the host's label for that output (at most 10 characters, e.g. `"Chain"`, `"HW Out 1"`), else the unit's name: `"MIDI IO 1"`, `"USB DEV 2"`, `"USB HOST 1"`, `"CTRL"`; `nil` where there is no output (`ALL_INTERFACES`, `PORT_CTRL` but on `USB_DEV`) |
| `portRoute(interface, port)` | where its MIDI goes: `"chain"` (into the chain's MIDI), `"port"` (an output of its own the host connects where it wants) or `nil` (dropped, or no such output) |

`interface` is `MIDI_IO`, `USB_DEV` or `USB_HOST`, `port` `PORT_1`, `PORT_2` or `PORT_CTRL`. The
answer is the preset's own: each preset has its map. Neither changes anything (no paint purity
check). A preset that names the outputs in its own text (a table in its script, such as Key
Zones' destinations) keeps the unit's names unless it asks these; an overlay whose items are
the unit's port names ("Port 1", "USB DEV 1", "MIDI IO 2", ...) is shown with the host's labels
by the host itself, while Lua reading the overlay (`overlay:getItems`, `getLabel`) gets the
preset's own text.

```lua
local function destinationName(interface, port, own)
    if midi.portName then
        return midi.portName(interface, port)
    end
    return own
end
```

## Objects

### `Control` — from `controls.get()`

`getId()`, `getName()` / `setName(name)`, `getColor()` / `setColor(colour)`,
`getVariant()` / `setVariant(variant)`, `isVisible()` / `setVisible(bool)`,
`getBounds()` / `setBounds({x, y, width, height})`,
`setSlot(slot [, pageId])`, `setPot(controlSet, potId)`,
`getValueIds()`, `getValue([valueId])`, `getValues()`, `repaint()`, `print()`,
`getActiveValueId()` / `setActiveValueId(valueId)`,
`setPaintCallback(fn)`, `setTouchCallback(fn)`, `setPotCallback(fn)`,
`setPotTouchCallback(fn)`, `setSwitchCallback(fn)`.

`getActiveValueId()` is the id of the value the control's knob turns now: an
envelope's or XY pad's handle, which the knob touch and the next/previous
buttons choose, or the value of its first input. `setActiveValueId(valueId)`
makes a value the handle, as SysEx `14 56` does (SYSEX-API.md), and answers
whether it is the active one now: false for a control not on the current page,
a value it does not have, or another value of a control with one knob value.

A control is also a table: fields a script sets on it survive to the next
callback, so a Custom control can keep its own state on itself.

The five callbacks are each handed the control as their first argument.

* paint: `fn(control)` - draw with `graphics`
* touch: `fn(control, event)` - `type`, `id`, `x`, `y`, `touchDownX`,
  `touchDownY`; `type` `DOWN`, `MOVE`, `UP`, `CLICK`, `DOUBLECLICK`, and in the
  host build `LONG` (a long press, "Detail pages" above)
* pot: `fn(control, event)` - `type`, `id`, `valueId`, `delta`
* pot touch: `fn(control, event)` - the same table, with `delta` zero
* switch: `fn(control, event)` - the same table, `type` `1` pressed and `3`
  released, `id` the knob (zero based), `valueId` that input's value, `delta`
  zero

All five exist on the mk2 as well. The switch is a knob's push: the Electra
One Mini's push encoders and its four context buttons (the Mini's pots 9-12).
This firmware's knobs have none; the host gives it (libanton's
`anton_switch_pot`, the control port's `potSwitch N 0|1`) to the control the
knob turns now. A Mini preset (`"targetDevice":"mini"`) keeps the Mini's pot
numbers, so `event.id` is 0-3 for its upper row, 4-7 for the lower and 8-11
for the context buttons, as on the Mini (`docs/mini-plan.md`).

Variant numbers are the mk2's, gaps and all: `0` default, `2` thin, `3` value
only, `4` dial, `5` checkbox, `7` baseline.

### `ControlValue` — from `control:getValue()`

`getId()`, `getControl()`, `getMessage()`,
`getDefault()` / `setDefault(value)`, `getMin()` / `setMin(value)`,
`getMax()` / `setMax(value)`,
`setRange(min, max, default, updateMessage)`,
`getOverlayId()` / `setOverlayId(overlayId)`,
`getSensitivity()` / `setSensitivity(factor)`,
`overrideValue(text)`, `cancelOverride()`,
`toMidi(displayValue)`, `fromMidi(midiValue)`, `print()`.

`toMidi()` is the MIDI value a display value is sent as, and `fromMidi()` the
display value a MIDI value is shown as - the same translation the control uses,
sign mode included. A list's display value is an item index and its MIDI value
that item's value; a pad's display value is `0` or `1` and its MIDI value the
message's off or on value. Arguments outside the range are held to it: on a
`100`..`8000` fader sent as a 7-bit CC, `toMidi(99999)` is `127`.

`setSensitivity(factor)` is how far the knob turns to move this value, as a
factor on the usual rate: `0.1` is a tenth of it, `10` ten times. The usual rate
is a whole range per three hundred degrees of travel, whatever the range. It is
read on every turn, so the next one already moves at the new rate, and `0.001` to
`100` is the range a factor may take. A preset carries the same thing as
`"sensitivity"` on a value.

The device keeps a factor in one byte, so what comes back out of
`getSensitivity()` is the nearest of two significant figures times a power of
ten - every round figure exactly, and `0.333` as `0.3`.

### `Message` — from `value:getMessage()`

`getType()` / `setType(type)`, `getDeviceId()` / `setDeviceId(deviceId)`,
`getParameterNumber()` / `setParameterNumber(n)`,
`getValue()` / `setValue(midiValue)`,
`getMin()` / `setMin(v)`, `getMax()` / `setMax(v)`, `setRange(min, max)`,
`getOnValue()` / `setOnValue(v)`, `getOffValue()` / `setOffValue(v)`,
`getBitWidth()`, `isLsbFirst()`, `getSignMode()`, `print()`.

`getSignMode()` answers the preset's own word for it: `"noSign"`,
`"twosComplement"`, `"signBit"`, `"signBit2"` or `"binOffset"`.

### `Page` — from `pages.get()`

`getId()`, `getName()` / `setName(name)`, `isHidden()` / `setHidden(bool)`,
`isDetail()` (the host build: a detail page, "Detail pages" above), `print()`.

### `Group` — from `groups.get()`

`getId()`, `getLabel()` / `setLabel(label)`, `getColor()` / `setColor(colour)`,
`isVisible()` / `setVisible(bool)`,
`getBounds()` / `setBounds({x, y, width, height})`,
`setSlot(slot, width [, height])`, `setHorizontalSpan(width)`,
`setVerticalSpan(height)`, `setVariant(variant)`, `print()`.

### `Device` — from `devices.get()`

`getId()`, `getName()` / `setName(name)`, `getPort()` / `setPort(port)`,
`getChannel()` / `setChannel(channel)`, `getRate()` / `setRate(millis)`,
`print()`.

### `Overlay` — from `overlays.get()`

`print()`.

### `SysexBlock` — from `SysexBlock()`, `midi.onSysex()`, `patch.onResponse()`

`getLength()`, `getManufacturerSysexId()`, `read()`, `write(byte)`,
`seek(position)`, `peek(position)`, `poke(position, byte)`, `close()`,
`print()`. Positions count from one.

A block a script makes with `SysexBlock()` is freed when Lua collects it; one
handed over by a callback belongs to the firmware and is not.

### `Component` — from `window.findChildById()`

Opaque; hand it to `window.addAndMakeVisible()`.

---

## Preset functions

Three kinds of plain global function, named from the preset rather than
registered by the script.

* a **formatter**, named by a value's `formatter` field:
  `fn(valueObject, value)` returning the text to show
* a **function**, named by a value's `function` field: `fn(valueObject, value)`,
  called whenever the value changes
* a **SysEx template function**, named inside a message's byte pattern:
  `fn(device, value)` returning one byte

A formatter that raises, returns nothing, or returns something that is not text
leaves the value showing what it showed before, and says so in the log.

---

## Global constants

| Group | Names |
| --- | --- |
| Interfaces | `MIDI_IO` 0, `USB_DEV` 1, `USB_HOST` 2 |
| Ports | `PORT_1` 0, `PORT_2` 1, `PORT_CTRL` 2 |
| Origins | `INTERNAL` 0, `MIDI` 1, `LUA` 2 |
| Models | `MODEL_MK1` 1, `MODEL_MK2` 2, `MODEL_MINI` 3 |
| Buttons | `BUTTON_1` .. `BUTTON_6` |
| Pots | `POT_1` .. `POT_12` |
| Touch points | `TOUCH_POINT_1` .. `TOUCH_POINT_5` |
| Message types | `NOTE_OFF` 128, `NOTE_ON` 144, `POLY_PRESSURE` 160, `CONTROL_CHANGE` 176, `PROGRAM_CHANGE` 192, `CHANNEL_PRESSURE` 208, `PITCH_BEND` 224, `SYSEX` 240, `TIME_CODE_QUARTER_FRAME` 241, `SONG_POSITION` 242, `SONG_SELECT` 243, `TUNE_REQUEST` 246, `CLOCK` 248, `START` 250, `CONTINUE` 251, `STOP` 252, `ACTIVE_SENSING` 254, `RESET` 255 |
| Bounds indices | `X` 1, `Y` 2, `WIDTH` 3, `HEIGHT` 4 |
| Event flags | `NONE` 0, `PAGES` 1, `CONTROL_SETS` 2, `USB_HOST_PORT` 4, `POTS` 8, `TOUCH` 16, `BUTTONS` 32, `WINDOWS` 64 |
| Colours | `WHITE`, `RED`, `ORANGE`, `BLUE`, `GREEN`, `PURPLE` |
| Parameter types | `PT_VIRTUAL` 0, `PT_CC7` 1, `PT_CC14` 2, `PT_NRPN` 3, `PT_RPN` 4, `PT_NOTE` 5, `PT_PROGRAM` 6, `PT_SYSEX` 7, `PT_START` 8, `PT_STOP` 9, `PT_TUNE` 10, `PT_ATPOLY` 11, `PT_ATCHANNEL` 12, `PT_PITCHBEND` 13, `PT_SPP` 14, `PT_RELCC` 15, `PT_NONE` 16 |
| Control sets | `CONTROL_SET_1` .. `CONTROL_SET_3` |
| Group variants | `VT_DEFAULT` 0, `VT_HIGHLIGHTED` 1 |
| Text alignment | `ALIGN_LEFT` 0, `ALIGN_CENTER` 1, `ALIGN_RIGHT` 2 |
| Text face | `FONT_REGULAR` 0, `FONT_BOLD` 1 |
| Text size | `SIZE_SMALL` 0, `SIZE_MEDIUM` 1, `SIZE_LARGE` 2, `SIZE_HUGE` 3 |
| Text spacing | `SPACING_PROPORTIONAL` 0, `SPACING_MONOSPACED` 1 |

The Lua standard library is open, and `print()` goes to the firmware log.

---

## Not implemented

Deliberately, because each needs functionality this model does not have rather
than a binding:

* The capture API. Out of scope for this firmware. (Data pipes, once listed
  here, are the `pipe` module above.)
