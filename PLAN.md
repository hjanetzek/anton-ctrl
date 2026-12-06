# Anton: the Electra One mk1 firmware on Linux: plan

Status: 2026-11-20. A plan and hand-over for the agent who implements it. Nothing is built
yet. The repository holds `firmware-mk1` as a submodule (github.com/electraone/firmware-mk1 at
93ad374, 2026-10-30, v5.0.6; a subtree since 2026-12-06, §3.9) and this file.

Marks: **verified** = read in the code or measured; **assumed** = an estimate or a guess still
to be checked. The paths below are relative to this repository unless they start with `~`.

> **Direction change (2026-11-21, the owner):** phases 1–9 are done. The target is now **mk2
> behaviour, on Linux only**: the community presets are all mk2.
> - **mk1 fidelity is a non-goal.** Where this plan says "faithful", "as on the unit" or
>   "gate behind `--model mk2`", mk2 behaviour wins, without a flag.
> - **The Teensy/ARM build is not needed.**
> - **Upstream patches stay nice to have.**
>
> Open items are tracked in `TODO.md`.

## 1. Goal and scope

**The goal:** the real Electra One mk1 firmware, i.e. the MIDI Controller app
(`firmware-mk1/apps/controller`), running as a desktop program on Linux x86-64. It is built
from the unmodified firmware sources against a host board layer, the way the MicroDexed-touch
port runs MDT on the PC (`~/bastel/cynthian/port`, §2.3). The host build has to be faithful:
the same preset parser, parameter map, Lua 5.4, windows and components, the same SysEx
answers, and the same rendering as far as the display emulation is exact.

In scope:

- **An SDL2 window** at 1024×600 (scalable): the screen with touch, the 12 knobs with knob
  touch, and the 6 buttons. (Since 2026-11-23 the window is the Qt Quick front end, `host/qt`,
  and SDL is gone: docs/qt-frontend-plan.md Q3. The SDL notes below are history.)
- **A headless mode** with a UDP control port, PNG screenshots, a page walker and `*.sim`
  regression scripts.
- **MIDI over the ALSA sequencer:**
  - the 3 USB device cables (Port 1, Port 2, CTRL);
  - the 2 DIN ports;
  - the 2 USB host sockets (ALSA clients that appear as USB MIDI devices).
- **The SD card** as a host directory.
- **Presets as `.epr` files**, Lua as the firmware's own Lua 5.4 (`lib/lua`).
- **Tests** with the firmware's own presets (`firmware-mk1/tools/compat/presets/*.epr` and
  `*.lua`, the generators `tools/compat/make_*_preset.py`) and its SysEx API, driven by
  `electraone-cli` and by our scripts.
- **`--model mk1|mk2`:** the info reply reports the model (§3.10).

Out of scope:

- the Electra One Mini;
- QEMU-style emulation of the MCU;
- hardware timing fidelity: the host is much faster than the 180 MHz Cortex-M4.

An optional extension for later is a frame and event socket for another front end (§3.11).

### What the mk1 firmware gives for mk2 parity

The real mk2 firmware is not public. The public mk1 firmware was brought close to the mk2 in
2026. Here is what that means for `--model mk2` (verified in `LUA-API.md`, `SYSEX-API.md`,
`COMMANDS.md` unless marked).

**At parity:**

- **The Lua API:** the mk2's module and function names, both spellings where the names
  differ.
- **The commands:** `Commands.inc`, the mk2's names.
- **The SysEx API:** the live control, preset, Lua, configuration, snapshot, event, logger,
  file-read and staged-upload messages.
- **The preset format:** `.epr` version 2 or 3. `Preset.cpp` reads `version`; the mk2's
  "control set chosen the mk2 way" and "Custom control from the mk2's Lua" are recent commits.

**Missing in the mk1 firmware:**

- **Lua:** data pipes (`pipe.*`) and the capture API.
- **SysEx, NACKed:**
  - captures (`02 30`, `02 31`, `14 33`, `01 30`, …);
  - the Lua debugger (`14 40`, `02 40`);
  - the device overrides, performance and persisted Lua data files (`0F`, `11`, `12`);
  - snapshot bank names (`02 38`, `04 37`, `05 37`, `05 38`);
  - pinned presets (several presets in memory; the mk1 holds one);
  - the parameter map dump (`02 41`);
  - the file API locations `slots`, `modules`, `presets`, `updates`, `assets`;
  - staged-upload destinations other than slot preset/Lua and the config (preloaded modules,
    asset packs, firmware images).
- **Commands:** captures, performances, the on-device editor, morphing, button learn.
- **The machine:** the mk2's MCU and memory (the mk1 refuses presets that leave less than
  62,000 bytes of RAM). The mk1 stores on an SD card where the mk2 has internal storage.
  The mk2's hardware revision and serial format are not known here.

So `--model mk2` is "the mk1 firmware saying it is an mk2": useful for hosts that check the
model, not a mk2 emulation.

## 2. Sources to read

### 2.1 The firmware documents (`firmware-mk1/`)

| File | What it tells |
| --- | --- |
| `ARCHITECTURE.md` | the execution contexts (no RTOS: a cooperative TaskScheduler plus a 500 µs MIDI timer ISR), the queues, the data model, the parameter map, the hot paths with measurements, windows and repainting, Lua, the host protocol. **Read first.** |
| `SYSEX-API.md` | every SysEx message answered and refused |
| `LUA-API.md` | the Lua modules and objects |
| `COMMANDS.md` | the named commands (`Commands.inc`) |
| `POTS.md` | how a knob turn becomes a value step (the dual-gang decoder, `ChangeAccumulator`, sensitivity) |
| `README.md`, `Makefile` | the build: sources, include paths, defines (`-DF_CPU=180000000 -D__MK66FX1M0__ -DARDUINOJSON_ENABLE_STD_STRING -DARDUINOJSON_ENABLE_ARDUINO_STRING=0 -DARDUINO=182 -DTEENSYDUINO -DSD_FORCE_1BIT_BUS=0`, `-std=gnu++17 -fshort-enums`), `APPPATH=apps/controller` |
| `tools/compat/README.md`, `electra_midi.py`, `electra_preset.py`, `scenarios.py`, `presets/`, `baseline/` | the compatibility harness: port names (`Electra Controller Electra Port 1`, `… Port 2`, `… Electra CTRL`), upload paths, scenarios with recorded baselines from v3.5.4 |
| `examples/` | `commands.cfg` (a configuration), `pot-scaling.lua` |
| `apps/link/README.md` | the third app (Electra Link); not needed, but it shows how `app.mk` adds sources |

### 2.2 The code at the boundary (`firmware-mk1/`)

- **`bsp/`:** Electra One's copy of the Teensy 3.6 core.
  - `main.cpp`: `initialise()` once, then `processEvents()` forever.
  - `Arduino.h`, `core_pins.h`, `mk66fx1m0.*`, `compat.h`.
  - `IntervalTimer.*`, `SPI.*`, `DMAChannel.*`, `Uart.*` (DIN), `eeprom.*`.
  - `Print`, `Stream`, `Random`, `new`.
  - `usb/` (`usb_midi.c/.h` with 3 cables and Electra One's partial-SysEx callback with a cable
    argument; `usb_desc.h`: `MIDI_NUM_CABLES 3`, VID/PID 0x1FC9:0x82CF).
- **`src/Hardware/`:** `Hardware.h` holds the statics `pots`, `potTouch`, `buttons`, `adc`,
  `touch`, `screen`, `sdcard`, `memory`, `ram`. Also `Pot.*`, `Pots.*`, `PotTouch.h`,
  `Buttons.*`, `HardwareButton.*`, `Touch.h` (`class Touch : public FT5x16`),
  `PersistentStorage.*`, `RamMonitor.h`, `USBDevice.*`, `Compatibility/compat.h`.
- **`src/System/`:**
  - `SystemTasks.cpp`: the task table; `timerReadMidi.begin(readMidi, 500)`,
    `readCtrlMidi` at 6 µs during a CTRL upload, `timerSpinner`.
  - `TaskReadMidi.cpp`, `TaskProcessSysex.cpp` (the `__disable_irq` sections).
  - `Logger.cpp`: the log goes to `usbMIDI.sendSysEx` as `F0 00 21 45 7F 00 text F7`.
  - `Trace.cpp`, `Profile.h` (DWT).
- **`src/Graphics/`:**
  - `Graphics.*`, `FrameBuffer.*` (`class FrameBuffer : public RA8876`; double buffer
    `FRAME_BUFFER_1/2` through `setCanvasAddress`/`setMainWindowAddress` and
    `bteCopyNoWait`);
  - `TextAtlas.cpp` (glyph atlas and masks in display memory; `bteCopyChroma`,
    `bteExpansion`), `VideoRam.*`, `ScreenCapture.*`;
  - `src/Memory/VramStore.cpp` (strings in display memory, `writeRamData`),
    `BitmapPool.*`.
- **`src/Midi/`:**
  - `MidiUsbDev.h`, `MidiUsbHost.*` (`USBHost usbHost; USBHub hub1; MIDIDevice midiDevice1,
    midiDevice2`);
  - `MidiIo.cpp` (`MIDI1(Serial1)`, `MIDI2(Serial2)` over `arduino_midi_library`);
  - `MidiOutput.cpp` (events, info reply, ACK/NACK), `SysexCallbacks.cpp`,
    `SysexHandlerCtrl.h`.
- **`src/Lua/`** and **`apps/controller/src/Lua/`:** the bindings; `luaBridge.cpp` routes
  Lua's file access to the SD layer.
- **`lib/`:**
  - the hardware libraries to replace: `RA8876` (`RA8876.h` 677 lines, `RA8876.cpp` 1,612),
    `FT5x16`, `BU21072`, `ADC`, `i2c_t3`, `SdFat`, `USBHost_t36`, `SEGGER_RTT`;
  - the portable ones to build: `lua` (5.4), `ArduinoJson`, `base64`, `CircularBuffer`,
    `TaskScheduler`, `arduino_midi_library`.
- **`tests/`:** CppUTest, stale (tests a removed `extram.cpp`). Useful only as a seed:
  `tests/fakes/RA8876.*` (a 16 MB SDRAM array with read/write), `tests/fakes/SdFat.*`,
  `tests/stubs/arduino.*`.

### 2.3 The MicroDexed-touch port's host build (`~/bastel/cynthian/port`)

This is the owner's own work. Its files may be copied freely; note the origin in the file
header ("from cynthian/port host/…, at 11dc641").

It is layered:

1. the sketch;
2. `addon/arduino` (the Arduino/Teensy API on Circle, plus a Teensy 4 core subset in
   `addon/arduino/teensycore`, see its `ORIGIN`);
3. Circle;
4. on Linux, `host/shim/circle` + `host/core` + `host/linux`.

The Electra One firmware brings its own Teensy 3 core and has no Circle layer. Take the **host** pieces and
the method, not layers 2–3.

| File | Use here |
| --- | --- |
| `README.md` ("Linux desktop build"), `LINUX_BUILD_PLAN.md` | the method: the syntax survey first, the step list, the pitfalls (a 64-bit `uint32_t` address bug, a sketch relying on a zeroed heap, both found with ASan) |
| `host/CMakeLists.txt`, `host/core/HostCore.cmake`, `cmake/MakeVars.cmake` | CMake that reads the original Makefile's source lists; `-include hostcompat.h`; `SANITIZE` option; `--gc-sections`, `--wrap=malloc` |
| `host/shim/hostcompat.h` | the force-included compatibility header (newlib-isms vs. glibc) |
| `host/core/arduino_time_host.cpp` | `millis`/`micros`/`delay` on `clock_gettime`/`nanosleep` |
| `host/core/hostcontrol.cpp/.h`, `tools/mdtctl.py` | the UDP control port (127.0.0.1:5000: `ping`, `uptime`, `quit`, `inject`, `touch`, `screenshot` to the sender's port 5002) and its client |
| `host/core/hostdisplay.cpp/.h` | touch state (with a minimum hold time, 80 ms there), touch injection, PNG screenshots with zlib |
| `host/linux/hostwindow.cpp/.h` | the SDL2 window: scaled canvas with kept aspect, mouse = touch, keys = encoders/buttons, F12/SIGUSR1 screenshot, `--replay` |
| `host/linux/main.cpp` | the options (`--headless`, `--port`, `--no-alsa`, `--midi-connect`, `--midi-trace`, `--replay`) and the threads |
| `host/linux/alsamidi.cpp/.h` | the ALSA sequencer client: reader thread, `snd_midi_event` encode/decode, hotplug, connection by name, `--midi-trace` |
| `host/core/hostmidi.cpp`, `hostmididevice.h` | ALSA clients and virtual devices as `USBHost_t36` `MIDIDevice`s (a client = a USB device, its ports = cables); `vmidi attach/send` over the control port |
| `addon/arduino/teensycore/usb_midi.c/.h` | the pattern for USB device MIDI: the Teensy parser kept, the transport replaced by packet rings (`usb_midi_rx_packet`, `usb_midi_tx_packet`) |
| `addon/arduino/include/USBHost_t36.h` (+ `mididevicebase.inc`) | a host `USBHost_t36` with `MIDIDevice`, the same API the firmware's `MidiUsbHost` uses (assumed to match, check) |
| `addon/arduino/include/EEPROM.h` | EEPROM to a file |
| `addon/arduino/zeromalloc.cpp` | zeroed allocations (`--wrap=malloc`, `operator new`) |
| `host/core/hostboard.cpp` | the virtual-chip pattern: an I²C shim answering as an MCP23017 (for the FT5x16/BU21072, if emulated at the bus) |
| `app/mdt/ili9341emu.cpp/.h`, `nativefont.cpp` | a display controller emulated at its command level (CASET/PASET/RAMWR …). Only the pattern: the RA8876 is a different, larger chip |
| `tools/uiwalk.py`, `tools/screenshot.py` | the page walker: jump to each page, screenshot, contact sheet |
| `tests/host/run.sh`, `tests/host/*.sim` | the regression runner: a headless binary with its own control port and `--no-alsa`, a script of commands with `expect` lines, PASS/FAIL per script |

## 3. Architecture

### 3.1 Overview

```
 firmware-mk1/src, apps/controller, lib/{lua,ArduinoJson,base64,CircularBuffer,TaskScheduler,arduino_midi_library}
        (upstream plus the ANTON_HOST commits of §3.9, branch anton-host)
                 │
 host/bsp        Arduino.h, core_pins.h, IntervalTimer, SPI/DMA/Uart, usb_midi transport, EEPROM, Print/Stream
 host/ra8876     RA8876 in software (16 MB display memory, primitives, BTE)        ← lib/RA8876
 host/storage    SdFat v2 subset on a directory                                    ← lib/SdFat
 host/input      FT5x16, BU21072, ADC/pots, buttons from injected events           ← lib/FT5x16, BU21072, ADC, i2c_t3
 host/usbhost    USBHost_t36 MIDIDevice on ALSA clients                            ← lib/USBHost_t36
 host/linux      main loop, ALSA client, control port, screenshots (the window: host/qt)
```

**Threads.** The firmware runs on the **main thread**: `initialise()`, then a loop that calls
`processEvents()` and, between tasks, the due timer callbacks (§3.7).

Other threads only move data in and out through lock-protected rings:

- the ALSA reader;
- the SDL event loop (SDL needs the main thread on some platforms, so either SDL runs on the
  main thread and the firmware on a second one, or SDL is polled from the firmware loop; the
  MDT port runs the sketch on its own thread and SDL on the main thread, so copy that);
- the control port.

### 3.2 The board layer (`host/bsp`, replaces `firmware-mk1/bsp`)

- **Headers** under the names the firmware includes: `Arduino.h`, `WProgram.h`, `core_pins.h`,
  `core_id.h`, `pins_electra.h`, `mk66fx1m0.h`, `kinetis.h` as needed, `compat.h`.
  - Pins and register macros become no-ops or dummies. `DMAMEM` and `FASTRUN` are empty,
    and so are the section attributes the firmware uses for SRAM placement (13 uses of
    sections, `LOWRAM`).
  - `__disable_irq`/`__enable_irq` take and release the "interrupt" lock (§3.7).
  - `String.h` → `<string.h>`.
- **Portable core files** taken from `firmware-mk1/bsp` as they are, through the include path:
  `Print.cpp`, `Stream.cpp`, `Random.cpp` (watch the `random()` clash with glibc),
  `elapsedMillis.h`, `new.cpp` if needed.
- **`IntervalTimer`** registers callback and period with the host timer list (§3.7).
- **`SPI`, `DMAChannel`:** stubs. Nothing talks SPI once the RA8876 class is replaced.
- **`Uart` (`Serial1`, `Serial2`, the DIN ports):** a `Stream` on byte rings, connected to the
  ALSA ports `MIDI 1` and `MIDI 2` (§3.5). `availableForWrite` reports the 256-byte transmit
  buffer, so `MidiRouter`'s `canSend()` logic behaves as documented. Real line timing (31,250
  baud) can be simulated later as an option.
- **`Serial`** (the debug serial) goes to stderr.
- **EEPROM** goes to a file next to the card directory, `DIR.eeprom` (`--eeprom FILE`); an
  absent file reads as erased (**verified**, phase 2: not inside the card, which the firmware
  lists and formats).
- **`ADC`:** a stub. The pots are injected above it (§3.4).
- **Time:** `millis`, `micros`, `delay`, `delayMicroseconds`, `systick_millis_count` (copy
  `arduino_time_host.cpp`).
- **`yield()`** is empty, as in `bsp/main.cpp`.

### 3.3 The RA8876 in software (`host/ra8876`, replaces `lib/RA8876`)

Keep `RA8876.h`'s class interface (`Graphics` and `FrameBuffer` derive from it) and implement
the methods in software. Don't emulate the chip at its SPI register level: the firmware calls
the methods, and the method level is far less work.

- **State:**
  - display memory: 16 MB (`SDRAM_SIZE`), 16 bit per pixel (RGB565; check `RA8876_REG_AW_COLOR`);
  - the canvas address and width (where drawing goes);
  - the main window address (what the panel shows);
  - the active window (clip rectangle);
  - foreground colour and text settings;
  - the BTE chroma colour;
  - the memory cursor for `setAddress`/`writeRAM*`/`readRAM*`;
  - the memory mode;
  - the backlight (dimming in the output).
- **Methods the firmware calls (verified, call sites in `src/` and `apps/controller`):**
  - `fillRect` (71), `fillAll` (34), `drawLine` (22), `fillRoundRect` (19);
  - `setCanvasAddress` (17), `fillTriangle` (16), `drawRoundRect` (15);
  - `fillSmoothRoundRect` (13), `fillCircle` (13), `setForegroundColor` (11), `drawPixel` (11);
  - `drawRect` (10), `setMemoryMode` (9), `setAddress` (9);
  - `fillElipse`, `drawElipse`, `drawCircle` (7 each), `setBteChromaColor` (6);
  - `fillTextBox`, `drawString`, `drawSmoothRoundRect` (5 each), `clearScreen` (5);
  - `setBacklightbrightness`, `fillRounded`, `drawVertical`, `drawKnobCurve`, `drawCurve`
    (4 each);
  - `setActiveWindow`, `fillCurve`, `drawTriangle`, `drawStringExpanded`, `bteCopyChroma`
    (3 each);
  - two each: `writeReg`, `writeRAM8`, `setMainWindowAddress`, `setActiveWindowSize`,
    `setActiveWindowPosition`, `bteExpansion`, `bteCopyRop`, `bteCopyNoWait`;
  - one each: `writeRamBulk`, `writeRAM32`, `writeRAM16`, `writeData`, `setBacklight`,
    `readRamBulk`, `readRAM8`, `readRAM32`, `readRAM16`, `armMemoryWrite`;
  - plus `writeRamData` (`TextAtlas`, `VramStore`).
  - Some of these (`fillSmoothRoundRect`, `drawKnobCurve`, `drawString`, …) are `Graphics`
    methods built on the chip primitives; implement only what stays in `RA8876`. The list
    comes from `grep` over the callers. Get the exact set from the link errors once
    `lib/RA8876/RA8876.cpp` is left out.
- **The drawing primitives** follow the RA8876's geometry: line, rectangle, rounded
  rectangle, triangle, circle, ellipse, quarter curve; filled and outlined; clipped to the
  active window; drawn into the canvas.
- **The BTE (block transfer engine):**
  - **copy** between memory areas with source/destination addresses and widths (the double
    buffer copy in `FrameBuffer.cpp`);
  - **copy with ROP** (the raster operations used: check the `bteCopyRop` callers);
  - **chroma-key copy**: copy except pixels of the key colour (the glyph atlas,
    `TextAtlas.cpp:253–268`, bitmaps in `BitmapTools.cpp`);
  - **colour expansion**: 1-bit mask → foreground/background, with the key handling of
    `TextAtlas::setExpansionKey` (`TextAtlas.cpp:305–365`).
  - "NoWait" variants are the same, synchronous.
- **CGRAM and the internal fonts** (`loadCGRAMFonts`, `printFixed`, `selectExternalFont`): the
  firmware builds its fonts itself (`Hardware::screen.system().uploadFonts()` in
  `src/main.cpp`, `TextAtlas`). Implement them only if the link or the screen shows that they
  are used.
- **Output:** after each buffer swap (`setMainWindowAddress`), the window and the screenshot
  read 1024×600 pixels at the main window address and convert RGB565 to RGB888. The swap is
  also the hook for a later frame socket (§3.11).
- **Size (assumed):** 1,500–2,000 lines. `firmware-mk1/lib/RA8876/RA8876.cpp` shows which
  registers each method sets, which is the best description of its semantics short of the
  chip's datasheet (RAiO RA8876; find it for the BTE and geometry details).

**As built (phase 3, verified 2026-11-21)** in `host/ra8876/RA8876.cpp` (about 1,100 lines),
against `lib/RA8876/RA8876.cpp` and the RAiO datasheet (v1.1 of 2017-12-27, the Chinese
edition, ch. 12-13 and REG[76h], [91h], [92h], [B5h]):

- **Pixels:** RGB565, two bytes, **low byte first**: `writeRAM16` sends the low byte first, and
  `TextAtlas` uploads its `uint16_t` rows (little endian on the Cortex-M4) in memory order.
- **Geometry engine:** in the canvas (width 1024) at the memory mode's depth; the library adds
  the active window's position to every point, and the host clips to the active window
  (datasheet: shapes must lie inside it). Curve parts (REG[76h] bits 1-0): 0 lower left, 1
  upper left, 2 upper right, 3 lower right. The library has only the filled curve. Ellipses,
  curves and rounded corners are rows of half widths `round(a·sqrt(1 - dy²/b²))`, outlines are
  the filled shape's border pixels; the chip's rasteriser is not documented to the pixel, so
  edges may differ by a pixel (**assumed** close enough; compare with a unit's own screenshot,
  `7F 76`, when one is at hand).
- **BTE:** windows 1024 pixels wide (set at init and never changed). S0's position is used as
  given, S1's and the destination's get the active window's position added (as the library
  writes them); the BTE is not clipped. Operations used by the firmware: memory copy with ROP
  (`0xC2`, the 16 ROPs of table 13-2), chroma key copy (`0xC5`, S0 pixels other than the
  background colour), memory copy with opacity (`0xAA` in `BitmapTools::dim`: picture mode,
  `D = S0·(1-a) + S1·a`, `a = REG[B5h]/32 = 9/32`; S0 is the tint, S1 the destination, so a
  dim keeps 9/32 of the picture), `0xE2` (`S0 | S1`, `BitmapTools::backdrop`), colour
  expansion with chroma key (`0xFF`, S0 at 8 bpp, a byte per eight pixels, MSB first, 1 =
  foreground, 0 = untouched; `BitmapPool` reverses its bits for this) and solid fill.
  `TextAtlas::setExpansionKey` sets the background register to a colour unlike the ink; in
  operation `0xF` the datasheet says 0 bits are left alone, so the key does not matter to the
  emulation.
- **Memory port:** linear byte address in the linear mode; in the block modes x, y on the
  canvas, moving right and wrapping at the active window's right edge.
- **CGRAM, internal and external fonts, `printFixed`, `write`, `writeChar`:** not used by the
  firmware (no caller), left empty.
- **Output:** `hostPanelPixel` reads the main window; `screenshot` writes a PNG
  (`host/ra8876/hostscreen.cpp`, zlib). The backlight is not applied.
- **Hooks for later:** `RA8876::hostFrameCallback` on each `setMainWindowAddress` (window,
  frame socket), and `RA8876::hostDrawHook`, called with every primitive and BTE operation in
  resolved form (absolute canvas coordinates, clip, colour, addresses) before it is carried out
  in the display memory: the seam for the shadow canvases of §3.12.

### 3.4 Input: touch, knobs, knob touch, buttons (`host/input`)

- **Screen touch** (`Touch : public FT5x16`, polled every 40 ms by `readLCDTouch`): replace
  `lib/FT5x16` with a class of the same interface fed from the SDL mouse (left button down,
  move, up) and from the control port (`touch X Y [ms]`).
  - Keep a minimum hold of at least two polls (the MDT port uses 80 ms for a 40 ms poll).
  - Multi-touch (`TOUCH_POINT_1..5` in Lua) is a later option (e.g. a second point with Ctrl).
- **Knobs** (`Pots`, `Pot`, read through the ADC and a multiplexer in `readPots`): inject the
  turn as a phase delta into `Pot`, the counts per revolution of `POTS.md` (8192).
  - Then `ChangeAccumulator` and the sensitivity work unchanged. Find the narrowest seam in
    `Pot.cpp`/`Pots.cpp` (probably a host `Pot::process()` that returns injected deltas).
  - A later option is to synthesize the two gangs' ADC values and run the real decoder.
- **SDL mapping for the knobs** (proposal):
  - the mouse wheel over a knob's area on the panel image turns it;
  - keys `1`–`6` and `Q`–`Y` select the knob under the keyboard; arrows or the wheel turn it;
  - Shift gives fine steps.
- **Knob touch** (`PotTouch`, BU21072 over I²C, `readPotTouch` 10 ms): replace with injected
  state. In the window a knob counts as touched while the mouse button is held on it or its
  key is down. The control port has `potTouch N 0|1`.
- **The 6 buttons** (`Buttons`, `HardwareButton`, read by `readPots` and while asleep by
  `readButtons`): from keys (e.g. F1–F3 left top/middle/bottom, F4–F6 right) and the control
  port (`button leftTop|leftMiddle|leftBottom|rightTop|rightMiddle|rightBottom [down|up]`).
- **The window:** the screen at 1024×600 scaled, with a panel drawn around it: 12 knob
  circles in two rows of six under the screen, the 6 buttons at the sides, with knob touch
  and pressed states shown. Keep the panel simple; it is SDL drawing, not part of the firmware.

**As built (phase 4, verified 2026-11-21).** The seams are below the firmware's drivers, so
its own code makes the events:

- **Screen touch:** the firmware's `lib/FT5x16` driver is built and runs on a host `i2c_t3`
  (`host/input/i2c_t3.h`) answering as the FT5x16 (registers 0-30, point 1). The driver makes
  Start/Move/End/Click/DoubleClick/LongHold itself. A touch down and a touch up are separate
  reports, so the shortest touch spans two of the 40 ms polls (the "minimum hold" of the plan,
  without a timer); while the finger is down each report is a Move. The touch interrupt is the
  firmware's ISR, attached with `attachInterrupt` and raised by the input poll on the firmware
  thread. A long touch on a control opens its detail view (`onTouchLongHold`); a tap does not.
- **Knobs:** an angle per knob; `ADC::analogSynchronizedRead` returns the gangs of the knob at
  the multiplexer address (`GPIOB_PDOR & 0xF`) on the diamond, with the decoder's seed
  calibration (2048 ± 1800), so `Pot`'s decoder, backlash, median and scaling run unchanged.
- **Knob touch:** `BU21072::readSensors` returns the mask, GPIOA bit 26 is high while a change
  is unread, `clearAllInterrupts` clears it.
- **Buttons:** GPIOA bit 29, active low, for the button at the multiplexer address 0-5;
  `GPIOA_PDIR` is a function of the input state, and `GPIOx_PSOR`/`PCOR` now set and clear
  bits of `PDOR` as on the chip (`MUX_DISABLE` then really un-parks the multiplexer).
- **Button roles (from `MainWindow::onButtonDown`):** left top/middle/bottom select control set
  1/2/3, right top requests the patches, right middle opens the snapshots, right bottom the page
  selection. With a knob touched the left buttons do other things (detail, next/previous
  handle), so a script waits 300 ms after a turn before a button.
- **Threads:** as the MDT port: in window mode SDL runs on the main thread and the firmware on
  its own; the window queues `HostInputEvent`s (`hostInputQueue`), applied on the firmware
  thread by `hostInputPoll()` (main loop and `delay()`), and the firmware thread publishes a
  copy of the panel 60 times a second (`hostPanelPublish`), which the window fetches. Headless
  runs the firmware on the main thread and never initialises SDL. The window's set-up and the
  host's allocations on the firmware thread (control port replies, frame copies:
  `HostHeapUncounted`) are kept out of the RAM model.
- **The window** (`host/linux/window.cpp`): 1304 × 870 logical pixels times `--scale`,
  resizable with the aspect kept; the screen at (140, 40), the knobs in two rows of six under
  it (centres at y 700 and 800), the buttons beside it; touched knobs get a blue ring, pressed
  buttons light up, the finger on the screen shows as a yellow ring. Drawn in software into
  one picture and scaled by SDL. Key map in README.md.
- **Control port:** `touch X Y [MS]` (default 100 ms), `touchdown`, `touchmove`, `touchup`,
  `pot N STEPS`, `potTouch N 0|1`, `button NAME [down|up]` (without: a 120 ms press);
  `logsearch REGEX` (for `expect log`, which no longer reads only the last 200 lines); in
  window mode `wscreenshot FILE`, `wpixel X Y` and `winput click|press|release|move|wheel|key|
  keydown|keyup ...` (real SDL events, for tests on SDL's dummy video driver; since Q3 Qt
  events into the Qt window, on Qt's offscreen platform).

### 3.5 MIDI: ALSA sequencer ports

One ALSA client **`Electra Controller`**, duplex ports:

| Port | Firmware side | Notes |
| --- | --- | --- |
| `Electra Port 1` | USB device cable 0 | `usb_midi` with packet rings, as in the MDT port's `teensycore/usb_midi.c`: keep Electra One's own `bsp/usb/usb_midi.c` parser (3 cables, `usb_midi_handleSysExPartial(cable, …)`), replace the USB transport by rings filled and drained by the ALSA thread |
| `Electra Port 2` | USB device cable 1 | |
| `Electra CTRL` | USB device cable 2 | the SysEx API, the logger. Long uploads arrive fragmented; feed them as USB packets so `SysexHandlerCtrl` sees what the USB stack would deliver |
| `MIDI 1`, `MIDI 2` | `Serial1`, `Serial2` (DIN) | byte streams through the host `Uart` |
| (USB host) | `MIDIDevice midiDevice1/2` | the MDT port's model: other ALSA clients, matched by `--usb-host NAME[,NAME]`, appear as the two USB host devices; plus virtual devices over the control port |

With those names, ALSA shows the ports as `Electra Controller Electra Port 1` etc., the names
the compat harness and `electraone-cli` look for (`tools/compat/electra_midi.py`);
electraone-cli matches "CTRL" (**verified**, below).

**Virtual cables** for tests without ALSA (`--no-alsa`): `vmidi send CABLE HEX` over the
control port, and replies come back as `vmidi CABLE HEX` lines. This is the MDT port's `vmidi`
idea, applied to the device cables.

`--midi-trace` logs every message in and out per port.

**As built (phase 5, verified 2026-11-21):**

- **The board side** (`host/bsp/hostmidi.cpp`): bytes into a USB cable are made into USB MIDI
  event packets (cable number, code index; SysEx in CIN 4/5/6/7, running status, real time
  anywhere) and queued for the firmware's own `usb_midi.c`; the packets it sends are taken
  apart into complete messages. The Teensy's USB interrupt sends a partly filled MIDI packet
  every millisecond (start of frame, `usb_midi_flush_output`); the host does that from the
  poll, otherwise replies sat in the packet until 16 messages filled it. DIN through the `Uart`
  rings, without line timing.
- **ALSA** (`host/linux/alsamidi.cpp`): one user client "Electra Controller", duplex ports
  "Electra Port 1", "Electra Port 2", "Electra CTRL", "MIDI 1", "MIDI 2" (RtMidi lists them as
  `Electra Controller:Electra CTRL 132:2`). electraone-cli's default `--port CTRL` matches it;
  with two instances running it matches both and refuses: then `--port CLIENT:2`.
- **SysEx over the sequencer, the limits (verified):**
  - A sender's single event is limited by alsa-lib's output buffer (16 KB): RtMidi (and so
    electraone-cli's `preset upload`/`lua upload`, one message each) fails above about 16 KB
    with "MidiOutAlsa::sendMessage: error sending MIDI message to port". That is the sender,
    and would be the same with the unit on USB. Large files go through the cli's
    `files upload` (the File Transfer API, 256-byte chunks, each acknowledged): a 150 KB preset
    arrives intact.
  - A user client's input pool is at most 2000 cells of 28 bytes (about 46 KB of 256-byte SysEx
    fragments); the client sets the maximum. There is no flow control between user clients:
    what does not fit is refused, the sender gets an error and the receiver an overrun
    ("ALSA input overrun" in the log). The input thread takes events out under the lock and
    processes them after it, which keeps up with an unpaced 150 KB burst in the normal build;
    under load it does not always, and then the kernel empties the whole input pool (see the
    USB host notes below): the test sender (`tests/tools/seqsysex.c`) paces its fragments. A
    legacy one-message upload (`01 01`, 150 KB) in 256-byte events reaches the CTRL upload path
    as ordered USB packets and arrives byte for byte.
- **Virtual cables:** `vmidi send CABLE HEX`, `vmidi log on|off` (datagrams `vmidi CABLE HEX`,
  cut at about 21,000 bytes); cables `port1 port2 ctrl din1 din2`. `--no-alsa` leaves the
  sequencer out; `--midi-trace` logs every message in and out (`midi in  ctrl alsa: F0 ...`).
- **The logger:** its SysEx (`7F 00`, enabled with `7F 7D 01`) goes out on CTRL like any reply;
  every log line is on stderr anyway (§3.9, `host_log`).

**The USB host sockets (phase 6, verified 2026-11-21):**

- **Board side:** `hostUsbHostAttach/Detach/In` (`host/bsp/hostmidi.cpp`) plug a device into
  the firmware's `midiDevice1`/`midiDevice2` (the host `USBHost_t36`, whose `MIDIDevice` keeps
  the library's parser): its product, manufacturer and serial strings, its USB ids, and its
  cables (bytes made into USB MIDI packets per cable). Attaching is applied on the firmware
  thread; the firmware finds the device at its next 2-second `scanUSBHost` and assigns it to
  a port (default port 1; `usbHostAssigments` in the configuration). What it sends to a device
  is taken apart per cable.
- **ALSA (`--usb-host NAME[,NAME]`):** clients whose names contain a pattern are the devices,
  in the patterns' order (the first match takes the first free socket): product = the client
  name, manufacturer "ALSA", serial = the client number, ids 0:0 (ALSA has none). Its readable
  ports are its cables in, its writable ports its cables out, through a hidden port "USB host"
  of the client. Clients that come and go are found again through the sequencer's
  announcements (`System:Announce`).
- **Virtual devices:** `vmidi attach host1|host2 NAME [VID PID]`, `vmidi detach host1|host2`,
  `vmidi send host1[:CABLE] HEX`; output comes back as `vmidi host1[:CABLE] HEX`.
- **`--through`:** connects Electra CTRL both ways with `Midi Through:0` at the start, for a
  browser (app.electra.one) that only sees Midi Through. Not tested live here (the user's own
  instance was using Midi Through).
- **Findings in the firmware** (`docs/upstream-candidates.md`): the USB ids were 8-bit (B7,
  fixed), an unplugged socket stayed in `02 10` (B8, fixed), and the output to the USB host
  went to socket `p` on cable `p` for port `p` instead of to the sockets assigned to port `p`
  (B9, fixed in phase 7: one dispatch helper in `MidiUsbHost.h` sends to every socket whose
  device is assigned to the port, on cable 1; `tests/usbhost.sim` checks a lone device in
  socket 2 on port 1 and a device on port 2).
- **ALSA overflow, corrected:** when a user client's input pool overflows, the kernel refuses
  the event *and empties the receiver's whole pool* at its next read (`snd_seq_read` →
  `snd_seq_fifo_clear`); resending the refused event does not recover the rest. A long SysEx
  to a user client must be paced (the test sends 256-byte fragments at 200 µs).

### 3.6 Storage: SdFat on a host directory (`host/storage`, replaces `lib/SdFat`)

The firmware uses SdFat v2: `SdFs` (12 uses), `FsFile` (10), `openNext`, `SdioConfig`,
`FIFO_SDIO`, behind `src/Hardware/PersistentStorage.*`, `src/Memory/LocalFile.*` and
`FileIoStream.h`. Provide a header-compatible subset on POSIX files under `--card DIR`:

- `SdFs` with `begin`, `exists`, `mkdir`, `remove`, `rename`, `rmdir`, `open`;
- `FsFile` with `read`, `write`, `seek`, `position`, `size`, `available`, `peek`, `close`,
  `isDirectory`, `openNext`, `getName`, `truncate`, `sync`, `find`/`findUntil` (from
  `Stream`). The parser uses `Stream::find` heavily.

Notes:

- **The card layout** comes from the firmware: `ctrlv2/pNNN.epr`, Lua scripts, snapshots,
  config. Start from an empty directory and let the firmware create it.
- **`tools/mkcard.sh DIR`** copies the compat presets into slots, so a test starts from a known
  card. Each test works on a copy, like the MDT runner's pristine image.
- **Case sensitivity:** the firmware is developed on macOS (§3.9). If it opens a file under
  another case than it created it, a case-folding lookup is needed. Watch for it in the log.

### 3.7 Timers and the cooperative loop

On the chip, `readMidi` runs every 500 µs as a timer ISR (priority 150). It can preempt the
main loop anywhere except inside `__disable_irq` sections, and the main loop never runs during
it. A host thread for the ISR would let both run at once, which is a race the firmware never
has. So:

- Host `IntervalTimer`s are entries in a list (callback, period, next due).
- The main loop runs `processEvents()` (one TaskScheduler pass). Before and after each pass,
  and inside `delay()`/`delayMicroseconds()`, it calls the due timer callbacks. That
  reproduces "the ISR runs between main-loop instructions" at task granularity, deterministic,
  with no data race.
- Long tasks (a full page repaint takes 90 ms on the chip, much less here) delay the ISR, as a
  masked section would. The USB rings buffer in the meantime, as the USB stack does.
  `System::repaintActive` already makes `readMidi` skip its reads during a repaint.
  *(Since R5, TODO.md: the due timers also run from inside the display operations of
  the host RA8876, rate-limited, as the ISR preempts a repaint between chip commands;
  `readMidi` reads through a repaint, and only a SysEx waits, kept in main memory, for
  the display to be free.)*
- The 6 µs `readCtrlMidi` rate during a CTRL upload becomes "drain the CTRL ring each time".
- **The interrupt lock:** with everything on one thread, `__disable_irq` only has to keep the
  ALSA/SDL threads out of the rings. The rings get their own mutex, and `__disable_irq` can be
  a no-op. Keep a debug assert that it is only called on the firmware thread.
- **SysTick:** `millis()` from `clock_gettime`.
- **Idle:** sleep 100–200 µs when no task was due (the MDT port sleeps 200 µs between
  `loop()` calls, about 5 % CPU).

### 3.8 Memory stubs

- **`_sbrk` and the heap/stack checks** (`bsp/mk66fx1m0.c`, `src/Hardware/RamMonitor.h`,
  `adj_free()`): the host uses glibc's heap. `RamMonitor` reports a model of the Teensy's
  256 KB (heap used = allocated bytes tracked by the wrapped `malloc`). Then
  `Presets::loadPreset`'s refusal below 62,000 bytes of `adj_free()` still happens for
  presets too big for the unit.
  - The sizes differ on 64-bit (pointers), so the model is approximate. Make it an option
    (`--ram-model teensy|unlimited`), with `teensy` the default (assumed sensible; review once
    the stress presets load).
- **SRAM placement** (`LOWRAM`, `DMAMEM`, the SRAM_L/SRAM_U boundary): empty attributes.
  `tools/check-sram-boundary.py` is irrelevant here.
- **`SEGGER_RTT`, `Trace.cpp`, `Profile.h`:** build without `TRACE`/`PROFILE`. DWT reads are
  stubbed if anything references them.
- **Zeroed heap:** `--wrap=malloc` and a zeroing `operator new` as in the MDT port
  (`addon/arduino/zeromalloc.cpp`). newlib on the Teensy does not zero `malloc` either, so
  this is a crutch. Run ASan once without it (§5) to find code that relies on zeroed memory.

### 3.9 Firmware changes behind `ANTON_HOST`

**Policy (the owner, 2026-11-20):** real firmware changes are allowed wherever they help:
host hooks, UI forks, layout changes. Staying upstream-compatible is nice to have, not a
requirement. Prefer a guarded or portable change when it costs about the same, and keep
host-only changes in separate commits from fixes upstream could take, so that the latter
can still be offered. A change that is cleaner without a guard needs none.

From the host survey of phase 1 and the boot of phase 2 (**verified** 2026-11-20,
`tools/survey.sh`, `survey/host.txt`, ASan/UBSan boot). They are small, and each is guarded by
`#ifdef ANTON_HOST` or is a portable fix that upstream can take as it is. One commit each on
the branch `anton-host` (a submodule then, a subtree since 2026-12-06: `git log 93ad374..d2b553e^2`):

| Where | Problem on the host | Fix (commit on `anton-host`) |
| --- | --- | --- |
| `apps/controller/src/Midi/Midi.h:4` | `#include <String>`: on the case-insensitive file system it is `<string>` | `#include <string>` (portable) |
| `src/Components/Component.cpp` | `std::find` without `<algorithm>` (came transitively on ARM); one file, not two | `#include <algorithm>` (portable) |
| `lib/lua/loadlib.c:435` | `lua_compat_exists()` implicitly declared: an error since GCC 14 | declare it, as `lauxlib.c` declares the other `lua_compat_*` (portable) |
| `apps/controller/src/Model/Span.h:117` | `static_assert(sizeof(Span<int>) == 5)`: a packed pointer + count, 9 bytes on 64-bit (41 files) | guarded: the size is the Teensy's RAM budget, not a layout contract |
| `apps/controller/src/Model/Control.cpp:56` | `static_assert(sizeof(Control) == 32)` | guarded |
| `bsp/Print.cpp` (`Print::printf`) | newlib's `vdprintf((int)this, …)`: the object as a file descriptor, a pointer cast to `int` | guarded: `vsnprintf` into a buffer and `write` |
| `src/Hardware/RamMonitor.h` | walks the memory between `__brkval` and `_estack` writing markers: a crash on the host | guarded: the host's `HostRamMonitor.h` (§3.8), phase 2 |
| `src/Hardware/Reset.h` | `CPU_RESTART` writes the AIRCR register at `0xE000ED0C` | guarded: `host_cpu_restart()` re-executes the process, phase 2 |
| `src/System/Logger.cpp` | the logger puts only LOG_LUA messages on the wire by default (minimum level `LOG_ERROR` = 0, `level < minimumLevel`), and nothing before `usb_init`: no boot log | guarded: every message also to `host_log()` (stderr, the control port's `log`), as the trace build does, phase 2 |
| `bsp/usb/usb_midi.c` | `data[2] << 24` shifts an `int`: undefined for bytes ≥ 0x80 (UBSan) | portable: shift a `uint32_t`, phase 2 |
| `src/Utils/helpers.cpp` (`copyString`) | `MainWindow::switchPage` sets the info text to itself: overlapping `strncpy` (ASan) | portable: skip the copy onto itself, phase 2 |
| `src/Midi/MidiOutput.cpp` (`sendElectraInfo`) | the info reply has no `model` | phase 8: `--model mk2` adds `"model":"mk2"` |

Not firmware changes after all (**verified**):

- `Message.h`, `Group.h` size asserts hold on the host.
- `bsp/compat.h` (`"String.h"`, the `exp10` declarations) and `random()` (`bsp/Random.h`):
  the host BSP has its own `compat.h` and `Random.h` (`host/bsp`).
- SdFat `File` vs `FsFile` and `write(int)` ambiguous in `Database.h`: both came from the
  real SdFat in its host configuration (`SDFAT_FILE_TYPE 1`, `File` = `File32`). The host
  SdFat subset has SdFat's Teensy signatures (`File` = `FsFile`, `StreamFile`'s `write`
  overloads), and both go away without a firmware change.
- `src/Lua/luabridge.cpp` and `luaBridge.cpp` (and `.h`): the same blob under two names. The
  Makefile's wildcard lists both on Linux; CMake drops `luaBridge.cpp`.

**How the changes are kept** (changed 2026-11-20, the owner's decision): on a branch
`anton-host` inside the submodule, one commit per change, and the outer repository's
submodule pointer is on that branch's head. The branch is local (the submodule's remote is
upstream's GitHub, nothing is pushed). The earlier idea, patch files in
`patches/firmware-mk1/` applied to a worktree by `tools/apply-patches.sh`, was dropped: the
branch is simpler to build from and `git format-patch 93ad374..anton-host` gives the same
patch files for upstream. A pin bump is a rebase of `anton-host` onto the new upstream
commit, then `tools/survey.sh`.

**Changed 2026-12-06 (the owner's decision):** `firmware-mk1/` is a subtree with its full
history (merge `d2b553e`; the branch's last commit `d867f90`); firmware and host changes are
now one commit each, in this repository. Upstream's later commits come in with
`git subtree pull --prefix=firmware-mk1 electraone master` (then `tools/survey.sh`); a fix for
upstream goes out as `git format-patch --relative=firmware-mk1` of its commit.

### 3.10 The model flag

`--model mk2` (the default since 2026-11-21) or `--model mk1` sets only the info reply
(`02 7F` → `01 7F`: `model`, `modelNum` for mk2; the mk1 firmware's reply without them for
mk1) and `controller.getModel()`/`getNumModel()` in Lua (`luaController.cpp`). The mk2 Lua API
and everything else are the same either way.

### 3.11 Later: a frame and event socket (optional)

For another front end, e.g. a QML shell or a tablet:

- frames from the buffer-swap hook (RGB565, 1.2 MB, at most 40 a second) on a UNIX socket;
- events in as the control port's commands (`touch`, `pot`, `potTouch`, `button`);
- the MIDI trace out.

Not part of this plan's phases. Keep the swap hook and the event injection functions shaped
so that it can be added without touching the firmware side.

### 3.12 Later: a hi-res display (optional, phase 9)

The goal is a sharp window at 2× or 3× (2048×1200, 3072×1800) where pixel exactness is not
needed. The exact 1× RA8876 emulation (§3.3) stays: it is the reference for screenshots and
tests, and the firmware reads display memory back. The hi-res picture is a second output
beside it, never a replacement.

**The cheap baseline:** scale the finished 1× frame in the window (`--scale`, linear or a
pixel-art filter such as xBR). There are no firmware hooks, and the result is soft, not sharp.

**The model: the MDT port's native renderer** (`~/bastel/cynthian/port/app/mdt/ili9341emu.cpp`,
`UI_NATIVE_PLAN.md`, verified). MDT draws in 320×240; the emulator renders straight onto a
480×320 canvas:

- each logical pixel becomes a block, with floor-scaled edges (x·480/320, y·320/240), so
  adjacent fills tile with no gaps;
- lines run between block centres, 1 native pixel wide;
- circles use the smaller scale factor (round, not elliptic), with an outline of about one
  native pixel;
- text goes through a hook in `ILI9341_t3n::drawChar()` into `DrawChar()`. That draws real
  fonts generated by `tools/mkfont.py` from DejaVu Sans Mono Bold (9×11 and 18×22 cells). It
  returns false where it has no glyph, and the original glyph is then drawn as scaled pixels;
- touch maps back through the same factors, and screenshots come from the canvas.

The MDT layout scales because almost every position derives from a few constants. The
The firmware's components have bounds in screen pixels, so a uniform factor works as well.

**The firmware's drawing layers** (verified, 2026-11-20):

1. **The widget layer:** a JUCE-style tree, `Component` (`src/Components/Component.h`:
   `paint(Graphics &)`, `repaint()`, bounds, children). There are 39 `paint()`
   implementations, in `src/Components` (Knob, sliders, bars, lists, envelopes, pads, meters,
   status bar, …) and `apps/controller/src/Components` (`FaderControl`, `KnobControl`,
   `ListControl`, `CustomControl`, `PadControl`, `XyPadControl`, the detail controls, the
   buttons, `BottomBar`, …).
2. **The painter:** `LookAndFeel` (`src/Components/LookAndFeel.*`), about 35 static
   `paint*` functions (`paintKnob`, `paintFaderTrack`, `paintBar`, `paintList`,
   `paintEnvelope`, `paintXyPad`, `fillSmoothRoundRect`, `drawKnobCurve`, …), called 124
   times.
3. **The draw API:** `Graphics` = `TextSystem`/`TextUser` (text through the glyph atlas) +
   `Geometry` + `BitmapTools` (`dim`, bitmaps, masks) + `BitmapReader` + `VideoRam`, on
   `FrameBuffer : RA8876`. All `paint` code, `LookAndFeel` included, makes about 320 `g.*`
   calls:
   - `setColour` 101, `fillRect` 45, `user()`/`system()` text 48 (`printText` 38),
     `fillAll` 28;
   - `fillRoundRect` 15, `drawLine` 14, `drawRoundRect` 12, `fillTriangle` 11,
     `fillCircle` 9, `drawPixel` 8;
   - `dim`/`dimAll` 10, `paintBitmap` 7, `switchWriteLayer`/`showPreparedLayer` 6, a few
     ellipses and rectangles.
4. **Raw chip use:** below `Graphics`, mostly in `src/Graphics`. The exceptions that reach
   into display memory from component code:
   - `Knob::paintValue` (`src/Components/Knob.cpp:114–140`) draws the value arc into
     `FRAME_MASK` and then `g.copy`s it into the canvas;
   - `BitmapTools.cpp:87, 125` uses `bteCopyRop` with `FRAME_MASK`;
   - `ListDetailControl` paints bitmaps from `bitmapPool`;
   - Lua's `graphics.*` (`src/Lua/luaGraphics.cpp`, custom controls) uses the same
     primitives.

**How a frame is made** (`src/System/RepaintManager.cpp:152–163`, verified):
`paintComponent` sets the RA8876 active window to the component's screen rectangle, and
`paint()` draws in local coordinates. `RA8876::drawTwoPointShape` and its relatives add
`activeWindowX/Y`, so the active window gives both the offset and the clip. A dimmed
component is then darkened in place (`g.dim`). The frame is drawn into the write layer, and
`FrameBuffer::syncLayers`/`showPreparedLayer` copy or flip the two buffers with BTE.

**The seam:** the hi-res renderer fits at the `Graphics` call level, with a few overrides
above it. Taking the widget layer alone is not enough. Components draw imperatively through
`g`, not declaratively, and about 200 of the 320 `g.*` calls are made in component `paint()`
code, not in `LookAndFeel`. Reimplementing 39 `paint()`s would fork the UI.

- **A hi-res shadow canvas:** one per frame buffer plus `FRAME_MASK`, at N×. Each `Graphics`
  primitive (rectangles, rounded rectangles, lines, triangles, circles, ellipses) is drawn a
  second time there:
  - scaled by N with the current active-window offset;
  - clipped to the scaled active window;
  - anti-aliased, through `QPainter` on a `QImage` or a small rasteriser of our own.

  These primitives cover most of every page. The RA8876 class is ours on the host (§3.3),
  so the duplication happens inside it, with no firmware change.
- **BTE copies between buffers** (`syncLayers`, `showPreparedLayer`, the `Knob` mask copy):
  the same copy with every rectangle multiplied by N.
- **Text:** an `ANTON_HOST` hook in `TextUser::printText` (and `printTextSplit`,
  `printVerticalText`, the `TextRenderer` side) passes the string, position, font size and
  colour to the host. The host draws it with a vector font at N× (as `DrawChar()` does in
  MDT), and the 1× atlas path still runs for the exact buffer. Without the hook, text is
  blocky: the atlas is 1-bit masks at 1×.
- **The `LookAndFeel` helpers that fake smoothness with pixels** (`fillSmoothRoundRect`,
  `drawSmoothRoundRect`, `drawKnobCurve`, `maskKnobUnused`): if they look poor at N×, hook
  them (`ANTON_HOST`) so the host draws the shape anti-aliased.
- **The special cases rendered from 1× data:**
  - `drawPixel`, raw `writeRAM*`;
  - bitmaps (`paintBitmap`, `bitmapPool`);
  - chroma-key and expansion copies outside the text path;
  - `dim`, `bteCopyRop`.

  These are scaled nearest-neighbour from the 1× result. Anti-aliased edges in a source that
  is later chroma-keyed would fringe, so draw such sources (the `FRAME_MASK` content) without
  anti-aliasing.
- **Touch and the window:** the window shows the shadow canvas of the main-window buffer,
  and the mouse maps back by ÷N.
- **Memory:** 16 MB of display memory at 1×; the shadow canvases are about 2.4 MB × N² each
  (3 canvases at 3× ≈ 65 MB). Only the visible buffers and `FRAME_MASK` need shadows, not the
  whole 16 MB.

`FRAME_MASK` and similar off-screen areas are found by address. Keep a table of the canvas
addresses that have a shadow (`FRAME_BUFFER_1/2`, `FRAME_MASK`). Any operation on another
address only touches the 1× memory.

**Step 2, optional: a forked hi-res UI, opt-in per component.** The owner accepts a fork of the
UI on the `anton-host` branch. It builds on the shadow canvases above and does not replace
them, in the way MDT's phase B (native layouts page by page) builds on its phase A.

- **The hook:** under `ANTON_HOST`, `Component` gets
  `virtual bool paintHiRes(HiResGraphics &g) { return false; }`.
  - `RepaintManager::paintComponent` always runs the normal `paint(g)` for the exact 1×
    buffer (tests, screenshots, the firmware's own reads).
  - It then calls `paintHiRes` with the component's bounds scaled by N. If that returns
    true, the shadow canvas takes the hi-res drawing, and the shadow path of the component's
    1× primitives is suppressed for that rectangle.
  - Components without an override keep the shadow path, so the fork can grow one widget at
    a time.
- **`HiResGraphics`:** a host API in float coordinates and logical (1×) units, scaled
  inside. It offers anti-aliased paths, arcs and rounded rectangles, gradients if wanted,
  text with real font metrics, and images. It is a thin wrapper over `QPainter` or a
  similar library.
- **What to fork first:** a fork of `LookAndFeel` (`HiResLookAndFeel`, about 35 functions)
  plus the `paintHiRes` of the widgets that cover most of a page:
  - `Knob`/`KnobControl`: this removes the `FRAME_MASK` arc trick;
  - the faders and sliders, `ListControl`, `PadControl`, the envelopes, `XyPadControl`;
  - `BottomBar`, `StatusBar`.

  The detail windows and rarer widgets come later or never.
- **The state comes from the real objects:** value, colour, name and dimmed state come from
  the `ControlComponent` and its model, never from a copy. The fork changes only the
  drawing; the behaviour, layout, bounds and hit-testing stay the firmware's. Touch keeps
  working unchanged.
- **The costs:**
  - **Drift:** upstream changes a widget's look, and the fork is stale. Mitigation: the
    walker's contact sheets at 1× and N× side by side after each pin bump, and a list of the
    forked widgets with the upstream commit each was taken from.
  - **Fidelity:** the hi-res picture is no longer the firmware's rendering, only its state.
    The 1× buffer stays the reference for all tests.
  - **Effort:** a widget is roughly 50–200 lines (assumed); the first few set the style.
- **Beyond the device's look:** the fork can also change the layout for the window (bigger
  touch targets, more text), like MDT's phase B. That changes bounds and hit-testing, so it
  means real firmware changes, which the owner accepts. It is a later option, done page by
  page.

**A reference for the hi-res look: the web editor's SVG previews** (verified 2026-11-21,
`data/euclidean2.svg`, `euclidean3.svg`, `send-lfo2.svg`, `send-lfo3.svg`; third-party
files, not committed). The editor (app.electra.one) renders each preset page as SVG
(`class="display preview-image computed-image"`):

- **The canvas:** 1024×565 for the mk1/mk2 layout (`layoutId="mk2-6x6"`), 800×440 for the
  Mini. That is the screen area under the top bar of port labels. The device draws that
  bar itself, about 27 px high on our 1024×600 screen (assumed from one comparison: the
  LENGTH fader's track is at SVG y 50 and at about y 77 in our screenshot).
- **One `<g>` per control**, with `type` (`fader`, `label`, …), `pageId`, `id` and
  `bounds` taken straight from the preset (e.g. the LENGTH fader at `20,28,146,56`, where
  the emulator draws it too). So each control's vector drawing can be read off by type.
- **Per widget**, e.g. a fader:
  - a track of 146×7 at y 22 with `rx` 3 (`#192d42` for a blue control);
  - the value bar on top of it (`#529eef`);
  - the value text at y 16 and the label at y 49, centred;
  - Open Sans 600 at 16.8 px.

  A group is a 1 px `#313131` outline with `rx` 2, and its title (11.2 px, 700) sits on a
  black box over the line.
- **Text with per-glyph x positions** (`<text x="64 73">16</text>`): the editor places
  each character where the device's own font puts it. So hi-res text can keep the
  firmware's positions and widths exactly while using a vector font (the text hook above).
- **Not covered:** Lua-painted custom controls (the editor leaves them empty), and the
  mk2-only types and buttons the mk1 firmware doesn't draw (e.g. Euclidean's
  MESSAGE/LOGIC buttons).
- **A device reference:** `data/euclidean1.png` and `send-lfo1.png` are device screenshots
  (1024×600 and 800×480, probably an mk2 and a Mini). They are useful for comparing the
  firmware's own look, including Lua graphics, not for the mk1's pixels.

For step 2 this means: implement `paintHiRes` per control type to match the editor's SVG
(sizes, radii, fonts, colours) at N×. A test can render the editor's SVG with
`rsvg-convert -z N` and compare it with our hi-res frame of the same page, cropped to the
1024×565 area under the top bar, with a tolerance.

**Open:**

- Qt (`QPainter`) or a rasteriser of our own: decided, Qt 6 (phase 9), optional at build time.
- Whether the text hook reproduces the firmware's own text metrics (truncation, `printTextSplit`
  line breaks). The layout decisions stay in the firmware at 1×; the host only draws the
  glyphs larger, so the line breaks stay the firmware's.
- Lua custom controls (`graphics.*`) go through the same primitives, so they need nothing
  extra (assumed; check with the compat presets that use them).

## 4. Directory layout

```
anton-ctrl/
├── PLAN.md                     this file
├── README.md                   build and run (phase 1)
├── CMakeLists.txt              top level: options, the firmware source lists, targets
├── cmake/
│   ├── MakeVars.cmake          the firmware Makefile's variables (from the MDT port, plus mk_query)
│   └── printvars.mk            makes make print its evaluated source lists (mk_query)
├── firmware-mk1/               the firmware: a subtree with its history (§3.9)
├── survey/                     the survey results: host.txt, baseline-upstream.txt
├── host/
│   ├── hostcompat.h            force-included
│   ├── bsp/                    Arduino.h, compat.h, core_pins.h, mk66fx1m0.h, IntervalTimer, SPI, Uart, Random, EEPROM,
│   │                           usb/usb_host.c (usb_midi transport), hostcore.cpp (time, timers, irq, pins),
│   │                           hostmemory.cpp + HostRamMonitor.h, hosttasks.cpp, hostapi.h (for linux/)
│   ├── ra8876/                 RA8876.h (interface from lib/RA8876), RA8876.cpp; hostshadow.cpp (the
│   │                           hi-res display's firmware side: draw hook, glyph hook, HiResGraphics)
│   ├── hires/                  hires.cpp: the hi-res display's renderer (Qt 6, QPainter; §3.12)
│   ├── storage/                SdFat.h subset (SdFs, FsFile) on POSIX
│   ├── input/                  FT5x16.h, BU21072.h, ADC.h, pot/button injection
│   ├── usbhost/                USBHost_t36.h (MIDIDevice), from the MDT port
│   └── linux/                  main.cpp (options, main loop), control.cpp (UDP); later alsamidi.cpp, window.cpp (SDL2; replaced by host/qt), screenshot.cpp (PNG, zlib)
├── tools/
│   ├── anton_remote.py          one control-port command (like mdtctl.py)
│   ├── anton_walk.py         every page of the loaded preset: screenshots, contact sheet
│   ├── mkcard.sh               a card directory with the compat presets in slots
│   ├── anton_sim.py          plays a *.sim script against the control port
│   ├── anton_png.py          PNG read/write/compare and contact sheets (stdlib only)
│   ├── compat_replay.py        the firmware's compat scenarios against build-trace/anton
│   ├── eproj_extract.py        the Lua of an editor project (.eproj), into a card with its .epr
│   ├── hires_compare.py        the hi-res frame against the web editor's SVG preview (PySide6)
│   └── survey.sh               the host syntax survey (§6 phase 1), kept for pin bumps
└── tests/
    ├── run.sh                  headless binary per script, PASS/FAIL (like the MDT tests/host/run.sh)
    ├── *.sim                   scripts: commands and expect lines
    └── fixtures/               reference PNGs, expected SysEx replies
```

Build output goes to `build/` (ignored). The binary is `build/anton`.

Dependencies: CMake, Ninja, a C++17 compiler, ALSA (libasound), zlib, and Python 3 for
the tools (stdlib only); optional Qt 6 Gui, Quick and Qml for the window and the hi-res
display (SDL2 was the window until Q3), and PySide6 with numpy for
`tools/hires_compare.py`.

## 5. Tooling

- **Options of `build/anton`:**
  - `--card DIR`;
  - `--headless` (no window);
  - `--port N` (UDP control port on 127.0.0.1, default 5000, 0 = none);
  - `--no-alsa` (virtual cables only);
  - `--model mk1|mk2`;
  - `--midi-trace`;
  - `--usb-host NAMES`;
  - `--scale N`;
  - `--ram-model teensy|unlimited`;
  - `--replay EVENTS` (a test aid, as in the MDT port).
- **Control port commands** (text over UDP, one reply each, like `hostcontrol.cpp`):

  | Command | Effect |
  | --- | --- |
  | `ping`, `uptime`, `quit` | as in the MDT port |
  | `screenshot [FILE]` | PNG of the main window's buffer; without FILE, `screenshot-N.png` in the working directory (phase 3) |
| `pixel X Y` | the panel's pixel as `RRGGBB` (phase 3) |
  | `touch X Y [MS]`, `touchdown X Y`, `touchup` | screen touch |
  | `pot N STEPS` | turn knob N (1–12) by STEPS (signed, in detents of the decoder; define the unit in phase 4) |
  | `potTouch N 0\|1` | knob touch |
  | `button NAME [down\|up]` | a hardware button; without down/up: press and release |
  | `vmidi send CABLE HEX` | MIDI in on a cable (`port1`, `port2`, `ctrl`, `din1`, `din2`, `host1`, `host2`) |
  | `vmidi log on\|off` | MIDI out comes back as `vmidi CABLE HEX` datagrams |
  | `log` | the last N firmware log lines (the logger's SysEx text, also on stderr) |
  | `state` | page, control set, open windows, loaded slot; via the firmware's own objects where it is cheap |

- **`tools/anton_remote.py CMD …`:** sends one command, prints the reply.
- **`tools/anton_walk.py OUTDIR`:** for the loaded preset, every page (`09 0A` on the CTRL
  cable, or the `button` path through the page selection), each control set, and the detail
  window of a few controls. It saves a screenshot each, a contact sheet and an index.
- **`tests/run.sh`:** for each `tests/*.sim`:
  1. copy a pristine card;
  2. start `build/anton --headless --no-alsa --port 5100`;
  3. play the script;
  4. PASS/FAIL, with the log kept.
- **The `.sim` lines:**
  - control-port commands;
  - `send ctrl F0 00 21 45 02 7F F7`;
  - `expect ctrl F0 00 21 45 01 7F …` (prefix or regex);
  - `expect port1 B0 07 40`;
  - `expect log REGEX`;
  - `expect pixel X Y RRGGBB [TOL]`;
  - `expect screenshot NAME [TOL]` (compare with `tests/fixtures/NAME.png`);
  - `wait MS`.
- **`electraone-cli`** (github.com/electraone/electraone-cli, GPL-3.0, C++): the vendor's
  complete protocol client. Build it once; use it in tests over ALSA (not `--no-alsa`) for
  preset/Lua upload, slot switching, config upload and file fetches. `tools/compat/README.md`
  shows the commands (`electraone --port "Electra CTRL" preset upload …`).
- **The compat harness:** `tools/compat/electra_compat.py` records over J-Link RTT, which the
  host doesn't have. Its MIDI side (`electra_midi.py`, `scenarios.py`, the
  `baseline/v3.5.4-*.json` wire recordings) can be replayed against the host build: same
  stimuli, compare the MIDI on the wire. This is a strong fidelity test; adapt it in phase 7.
- **Sanitizers:** `-DSANITIZE=ON` builds with ASan + UBSan. `tests/run.sh` with
  `ANTON=build-asan/anton` runs every script under it.

## 6. Phases

Each phase ends with its acceptance criteria met and a commit. Effort estimates are assumed;
the whole is about 2–3 weeks of agent work, half of it the RA8876.

| # | Phase | Acceptance |
| --- | --- | --- |
| 1 | **Survey and skeleton.** `tools/survey.sh`: host `g++ -std=gnu++17 -fsyntax-only -fshort-enums` with the Makefile's defines over every `.cpp` of `src/` and `apps/controller/src`, then over the libraries; record the failures. The first host BSP headers (`Arduino.h`, `core_pins.h`, `compat.h`, `String.h`), the patches of §3.9, CMake from the Makefile's lists with `lib/RA8876`, `FT5x16`, `BU21072`, `ADC`, `i2c_t3`, `SdFat`, `USBHost_t36`, `SEGGER_RTT` left out | every firmware `.cpp` compiles (survey: 0 failures); the survey output and the patch list are committed |
| 2 | **Link and boot with a null display.** Stubs for everything left out: a null RA8876 that draws nothing, the SdFat subset on `--card DIR`, null input, USB MIDI rings with no ALSA, `IntervalTimer` in the cooperative loop, the memory stubs. `main` runs `initialise()` and the loop | `build/anton --headless --card /tmp/card` boots: the log (stderr) shows the boot to the main loop, the card directory gets the firmware's layout, `quit` over the control port ends it, and no task stalls (loop counter in `uptime`) |
| 3 | **The RA8876 in software and screenshots.** Primitives, display memory, double buffer, BTE copy/ROP/chroma/expansion; `screenshot` | the boot screen and an empty page are legible in a PNG; the compat preset (`tools/compat/presets/compat.epr` placed in a slot by `mkcard.sh`) shows its controls with names and values; `tests/boot.sim` checks a few pixels; ASan clean |
| 4 | **The SDL window and input.** The window with the panel; mouse touch; knobs (wheel/keys), knob touch, the 6 buttons; the same over the control port | by hand: switch pages and control sets with the buttons, turn a fader with a knob and see its value change, open the detail view by touch. `tests/input.sim`: `pot 1 +10` changes the value shown (pixel or `state`) |
| 5 | **MIDI.** ALSA client `Electra Controller` with Port 1, Port 2, CTRL, MIDI 1, MIDI 2; virtual cables; `--midi-trace`; the logger | `tests/sysex.sim` (`--no-alsa`): `02 7F` → `01 7F` with `versionText` v5.0.6; `02 04` → the preset list; `09 0A 01` → ACK + `7E 06 01`; an unknown request → NACK; a knob turn → the compat preset's CC on Port 1; an incoming CC moves the control. Over ALSA: `aseqdump` and `sendmidi`/`amidi` see the ports; `electraone-cli` reads the info and uploads a preset and a Lua script into a slot, and the firmware loads them |
| 6 | **The USB host and DIN ports.** `--usb-host` connects ALSA clients as `midiDevice1/2`; DIN through the `Uart` rings; the router | a message into `MIDI 1` is routed as the configuration says; a client given by `--usb-host` shows in the USB host window (`02 10` lists it) |
| 7 | **Fidelity tests.** The compat scenarios replayed over ALSA against the host build and compared with `tools/compat/baseline/*.json`; the stress presets (`stress-max`, `stress-mixed`, `stress-sysex` with their Lua) load or are refused as on the unit; `anton_walk.py` over each compat preset; reference PNGs | the scenario MIDI matches the baselines (differences explained in a findings file); the walker's contact sheets are committed as fixtures |
| 8 | **`--model mk2`, sanitizers, upstream.** The model flag; an ASan/UBSan run of all scripts, once without the zeroing allocator; the `anton-host` commits prepared for upstream | `02 7F` reports `"model":"mk2"` with the flag; clean sanitizer run, or findings fixed as commits; `git format-patch 93ad374..anton-host` ready to send |
| 9 | **Hi-res display (optional, later).** §3.12: shadow canvases at N× in the host RA8876 for the frame buffers and `FRAME_MASK`; primitives drawn anti-aliased and BTE copies scaled there; the `ANTON_HOST` text hook with a vector font; nearest-neighbour fallback for bitmaps and pixel data; `--hires N` in the window and for screenshots. Step 2 (optional): the per-component `paintHiRes` fork, starting with `LookAndFeel` and the knob/fader/list widgets | at 2× and 3× every compat preset page is legible and sharp (contact sheet from `anton_walk.py --hires`); the 1× screenshots and every `tests/*.sim` are unchanged with and without `--hires`; touch hits the controls drawn |

**The first thing to do:** phase 1, the survey. The previous survey (below) gives the starting
list.

**The previous survey** (2026-11-20, verified; host `g++` 64-bit, `-fsyntax-only`, against the
**unchanged** `bsp/`, include paths: `firmware-mk1`, `src`, `bsp`, `bsp/usb` and every directory
under `src`, `lib`, `apps/controller`; defines as in the Makefile):

- **Of 194 `.cpp` files, 29 compile.** Run the script with `bash`: zsh does not split an
  unquoted `$INC`, which makes every include fail.
- **All but a handful fail in the Teensy core headers:**
  - `DMAChannel.h` and the register macros cast pointers to `uint32_t`/`int32_t` (133 files);
  - `bsp/compat.h` redeclares `exp10`, `exp10f`, `exp10l` with a different exception
    specification than glibc (158 files).
  - Both go away with the host BSP.
- **The application-level errors:**
  - `Span.h` static assert (41 files) and `Control.cpp` static assert;
  - `File`/`FsFile` conversions (8);
  - `#include <String>` in `apps/controller/src/Midi/Midi.h` (4 files through it:
    `ControlComponent.cpp`, `MainWindow.cpp`, `ControllerApp.cpp`, `Midi.cpp`);
  - `write(int)` ambiguous in `Model/Database.h` (4);
  - `std::find` without `<algorithm>` (2);
  - `random()` ambiguating glibc's declaration (1).
- **First, before anything compiled:** `bsp/compat.h:167` `#include "String.h"` fails on Linux
  (167 files), and so does `<String>`. That had to be shimmed (a `String.h` that includes
  `<string.h>`) for the survey to get further.

**Phase 1 result** (2026-11-20, **verified**): `tools/survey.sh` over the 226 sources of the
host build (the 194 firmware `.cpp`, Lua's 29 `.c`, the portable libraries and `bsp/Print.cpp`,
`bsp/Stream.cpp`): **226 compile, 0 fail** (`survey/host.txt`). The same 194 files against the
upstream pin and its own `bsp/`: 26 compile (`survey/baseline-upstream.txt`, 167 of the
failures are `"String.h"`). What the survey found is in §3.9. Findings on the method:

- **CMake from the Makefile:** the Makefile builds its lists with `$(wildcard)` and
  `$(foreach)`, which the MDT port's `mk_read` does not evaluate. `mk_query`
  (`cmake/MakeVars.cmake`) lets make evaluate them: `make -f Makefile -f cmake/printvars.mk
  APPPATH=apps/controller printvars` prints the lists, and no rule of the firmware Makefile
  runs. Note that GNU make's `**` is a plain `*`: `src/**/*.cpp` is one level deep, which is
  what the firmware has.
- **Include order:** `host/{bsp,ra8876,storage,input,usbhost}` first, then the Makefile's
  own list unchanged (including `bsp/` and the replaced libraries' directories). The host
  headers shadow the replaced ones; the portable headers (`Print.h`, `Stream.h`,
  `core_id.h`, `eeprom.h`, `pins_electra.h`, `usb/usb_midi.h`, `lib/FT5x16/TouchPoint.h`, …)
  come from the firmware. A quoted include inside `bsp/` finds `bsp/` first, so the host
  headers keep the original include guards (`ARDUINO_H`, `COMPAT_H`, …) and the host has its
  own `elapsedMillis.h` (the original includes `"Arduino.h"`).
- **Flags:** the firmware's defines, `-fshort-enums` (an ABI: classes shared between the
  firmware and `host/` depend on it, so `host/` code that includes firmware headers gets it
  too) and **`-funsigned-char`**, because `char` is unsigned on `arm-none-eabi` and signed on
  x86-64 (not in the plan before; fidelity). `-include host/hostcompat.h` defines
  `ANTON_HOST`.
- **Unmodified sources compiled against host transports:** `bsp/usb/usb_midi.c` and the
  library's `MIDIDevice` parser are kept. `usb_midi.c` is compiled through a host wrapper
  that defines the include guard of `usb_dev.h` first and provides `usb_rx`/`usb_tx`/
  `usb_malloc` on packet rings. For `USBHost_t36`, the host header carries the library's
  `MIDIDevice` public interface verbatim and `host/usbhost/midi.cpp` the library's parser with
  the EHCI transfers replaced by rings.

**Phase 2 result** (2026-11-21, **verified**): `build/anton --headless --card DIR` links and
boots to the main loop in about 1.1 s (1 s of it the font build with the splash fade-in delays),
the log on stderr, `quit` over the control port ends it. On a fresh card the firmware creates
`ctrlv2/` and `ctrlv2/snaps/` on the first boot and `ctrlv2/snaps/snapshot.db` on the second (an
upstream quirk: `Snapshots::createSnapshotDir` returns false after creating `snaps`, so the
first boot logs "cannot create snapshot directories"; the unit does the same). No task stalls:
in 30 s `readPots` ran 28,866 times (1 ms), `readMidi` 57,725 (500 µs), `processMidi` and
`sendMidi` every 2 ms, `repaintGraphics` every 25 ms; the longest main loop pass 0.3 ms; about
3 % CPU. A boot under ASan + UBSan (`-DSANITIZE=ON -DZERO_MALLOC=OFF`, `build-asan/`) is clean
after the two portable fixes of §3.9. Findings:

- **Hidden hardware answer at boot (§7):** the buttons are active low (`GET_BUTTON_STATE`, bit
  29 of `GPIOA_PDIR`). A zero register reads as "left top button held", which is the
  firmware's special boot mode (no preset loaded). The host's `GPIOA_PDIR` rests at
  `0x20000000`. Nothing else waited on hardware.
- **The GPIO registers are host variables** (`host/bsp/mk66fx1m0.h`), so `bsp/pins_electra.h`
  is used unchanged; the multiplexer address (`GPIOB_PDOR`) and the button input are the seam
  for phase 4.
- **The cooperative timers (§3.7) as planned:** `IntervalTimer`s are a list run from the main
  loop and from `delay()`; held back while `__disable_irq` is nested or a timer callback runs.
  The control port is polled on the firmware thread (main loop and `delay()`), so it needs no
  thread of its own and its commands may touch firmware state directly.
- **The task counters** come from `--wrap` on the task functions' mangled names (each
  `void name(void)`, referenced from `SystemTasks.cpp`); no firmware change. The list is in
  `CMakeLists.txt` (`HOST_TASKS`); `tasks` on the control port shows runs, last run, longest.
- **The RAM model (§3.8):** the firmware thread's allocations are counted through the wrapped
  allocator (`malloc_usable_size`); the display memory is `mmap`ed so it does not count. With
  no preset, the firmware holds about 11 KB, and `adj_free` reads about 183 KB (budget: 256 KB
  minus 60 KB static minus 6 KB stack, assumed). Whether stress presets are refused as on the
  unit is for phase 7.
- **Static destructors:** the firmware's objects are never destroyed on the unit, and at
  `exit()` their destructors ran into host objects already gone (ASan). `quit` ends with
  `_exit()`.
- **The EEPROM** is a file next to the card (`DIR.eeprom`, `--eeprom FILE`), not in the card
  directory as §3.2 said: the card is the firmware's to list and format.
- **USB device MIDI (§3.5):** `bsp/usb/usb_midi.c` runs unchanged on `host/bsp/usb/usb_host.c`
  (packet queues for `usb_rx`/`usb_tx`). Without a consumer (no ALSA yet) the sent packets are
  dropped, as by a computer that reads its port and ignores it. `usb_dev.h` cannot be skipped
  by defining its include guard: its `#else` branch then declares `usb_init(void)`.

**Phase 3 result** (2026-11-21, **verified**): the boot splash (logo outline, "electra one
mk1", "v5.0.6"), the empty page (status bar with "NO NAME", the MIDI port labels) and the
compat preset (six faders with names, Lua-formatted values `S0`, `F0`, `B0`, the bipolar pitch
bend, the page name in the status bar) render legibly. `stress-mixed` renders with its
inactive control sets dimmed through the opacity BTE. `tests/run.sh` runs `tests/boot.sim`
(a compat card from `tools/mkcard.sh`, 14 pixel and log checks): PASS, also with the ASan +
UBSan build, which stays clean. Findings:

- **`Stream::findUntil` took `strlen(NULL)`** for a missing terminator (every `find()`): 0 on
  the Teensy by accident (address 0 is the vector table, whose first byte is 0), a fault on the
  host at the first preset name scan. Portable fix on `anton-host`.
- **ArduinoJson capacities and 64-bit:** a variant slot holds pointers, 16 bytes on the Teensy,
  32 here. The firmware's fixed `StaticJsonDocument<N>` capacities then hold half the values,
  and the stress presets failed with `NoMemory`. Guarded fix on `anton-host`: capacities
  scaled by `sizeof(void *) / 4` on the host. With it, `stress-mixed` loads (`adj_free` 51 KB
  left) and `stress-max` and `stress-sysex` are refused as too large by the RAM model (about
  52 KB of heap before the check). Whether the unit refuses them too is phase 7, and the RAM
  model's numbers (§3.8) are the first suspect if not.
- **The control port** has `screenshot [FILE]` (without FILE: `screenshot-N.png` in the
  working directory, not a datagram to port + 2: a PNG does not fit a datagram) and
  `pixel X Y` (`RRGGBB`). The `.sim` lines so far: commands, `wait MS`,
  `expect pixel X Y RRGGBB [TOL]`, `expect log REGEX`, `expect reply CMD = REGEX`
  (`tools/anton_sim.py`); expectations are retried for up to 3 s.

**Phase 4 result** (2026-11-21, **verified**): `tests/run.sh` runs five scripts, all PASS, also
under ASan + UBSan and with no `DISPLAY`: `input.sim` (`pot 1 10` moves CC7 to 23, display and
pixels; `pot 1 -20` back; the left buttons switch control sets, the dimming checked by pixel),
`detail.sim` (a long touch opens the detail view), `pages.sim` (right bottom opens the page
selection, a touch on a tile switches to page 2, stress-mixed), `window.sim` (window mode on
the dummy video driver: wheel, fine wheel, a button click, F1, a held knob key with its ring
drawn, an arrow key, a long press on the screen; checked in the firmware's panel and in the
composed window). Findings:

- **The RAM model was too strict for 64-bit:** stress-mixed sat on the firmware's 62,000-byte
  threshold and loaded or not by chance. The host heap now counts at 5/8 (**assumed**:
  64-bit model objects); stress-mixed and stress-sysex load, stress-max is refused. Static
  initialisers of host code count as the firmware's heap (they run before `main`), so host
  globals allocate lazily.
- **The status bar's ten marks at its left are the memory gauge** (`getUsedMemory`), which
  follows the RAM model; tests must not check them.
- A blocking wait in a control command (`delay()` on the firmware thread) stalls the
  firmware's tasks: a press and release inside one command are never seen. Timed input is
  scheduled instead (the input layer, the window's delayed events).

**Phase 5 result** (2026-11-21, **verified**): `tests/sysex.sim` (`--no-alsa`) PASS: info with
`versionText` v5.0.6, the preset list, a page switch with the subscribed page event and the ACK,
NACKs (a missing page, an unknown request, the transaction id echoed), a knob turn as `B0 07 17`
on Port 1 and MIDI 1, an incoming CC 7 moving the fader, a Lua `print` as a logger line.
`tests/alsa.sh` (real sequencer, skipped without one) PASS: the ports in `aconnect -l`,
`electraone info`, a knob turn seen by `aseqdump`, compat and its Lua uploaded with
electraone-cli into slot 7 and loaded, stress-mixed (150 KB) and its Lua with `files upload`
into slot 9 and loaded, the same preset as one fragmented legacy upload into slot 10, all files
byte-identical. All of it also with the ASan + UBSan build, after two firmware fixes found
there (`docs/upstream-candidates.md` B5, B6): a stack overflow by one in the SysEx Lua execute,
and the parameter map cleared after the preset values it chains were freed (use after free on
every preset load). Note: `09 0A n` takes a 0-based page; `09 0A 01` is page 2 (NACKed on the
one-page compat preset), and the page event (`7E 06`) is only sent when subscribed (`14 79 01`).

**Phase 6 result** (2026-11-21, **verified**): `tests/usbhost.sim` (virtual devices,
`--no-alsa`) PASS: a device attached as 1234:5678 is found by the scan, listed by `02 10`
(product, ids), shown in the USB host window (`tests/build/usbhost.png`); its CC moves the CC7
control and is routed to MIDI 1 and Port 1 (default router); a knob turn reaches it; a note into
MIDI 1 goes to Port 1 and the device; after a configuration upload with `midiIoToUsbHost` false
(`01 02`) it reaches Port 1 only; unplugged, it leaves the list. `tests/alsa.sh` with
`--usb-host aseqdump,seqsysex`: both clients plugged in by hotplug, aseqdump listed by `02 10`
and receiving the knob's `B0 07 17`, seqsysex's CC 7 moving the control, its exit unplugging
it. All PASS also under ASan. The USB host window with an ALSA client:
`tests/build/usbhost-alsa.png`.

**Phase 7 result** (2026-11-21, **verified**): `docs/fidelity-findings.md` has the details.

- **The compat scenarios** (`tools/compat_replay.py`, the trace build `cmake -DTRACE=ON`
  writing the firmware's own behavioural trace to `--trace FILE`, judged by the harness's own
  `electra_compat.py compare`): in all six scenarios the MIDI on the wire is identical to the
  v3.5.4 baselines and the trace differs in two records, both explained (onEnter, an intended
  change since v3.5.4; a SysEx the baselines' recording host sent unasked). `--probes`
  replays the macOS device inquiries the baselines show.
- **The stress presets** all load, as on the unit, after a host artefact was found (the host's
  log tail counted as the firmware's heap). The heap factor is 3/4, **assumed**, with the
  reasoning written down; a unit measurement after a fresh boot would settle it.
- **The walker** (`tools/anton_walk.py`): every page and control set and a few detail views
  of the four compat presets; contact sheets and references in `tests/fixtures/walk/`;
  `expect screenshot` with `tests/screens.sim`, `tests/screens-stress.sim`.
- **Fixed:** B9 (USB host output) and B4 (the snapshot directory on a fresh card).

**Phase 8 result** (2026-11-21, **verified**):

- **`--model mk1|mk2`:** the info reply gets `"model":"mk2","modelNum":2` and Lua's
  `controller.getModel()`, `getNumModel()`, `require()`, `isRequired()` answer as an mk2;
  the default mk1 gives the firmware's own reply. `tests/model.sim`, `tests/sysex.sim`
  (the mk1 default), `tests/alsa.sh` (`electraone info`).
- **Sanitizers:** all scripts and `alsa.sh` under ASan + UBSan with and without the zeroing
  allocator (with ASan's fill of new allocations), and with `-ftrivial-auto-var-init=pattern`:
  clean, no new finding (`docs/fidelity-findings.md` §4; memcheck cannot run here).
- **Upstream:** `anton-host` reordered into 13 portable commits (P1, P3-P5, B1-B9) followed
  by 6 host-only ones; the portable series exported with `git format-patch`, applying onto
  `93ad374` (= upstream `main`); summary in `docs/upstream-candidates.md`. Built and tested on
  the host only (no newlib for the ARM build here).
- **Real-world presets:** the web editor sends a project's mk2 preset unchanged and its Lua
  folded to ASCII; `tools/eproj_extract.py`; Euclidean 1.2 and Send LFO load, their mk2-only
  Lua fails cleanly (`docs/fidelity-findings.md` §5, with a wish list). `tests/realworld.sh`.

**Phase 9 result** (2026-11-21): the hi-res display, `--hires N` (§3.12).

- **Step 1, the shadow canvases:** FRAME_BUFFER_1/2 and FRAME_MASK at N× as QImages, drawn with
  QPainter from `RA8876::hostDrawHook` (`host/ra8876/hostshadow.cpp` with the firmware's flags,
  `host/hires/hires.cpp` with Qt's; they share only `host/bsp/hosthires.h`, plain ints). The
  shapes are anti-aliased, scaled, offset and clipped by the active window. FRAME_MASK is drawn
  without anti-aliasing, because it is a keyed source. BTE copies run at N×, with ROP, chroma
  key and opacity per pixel; a sourceless or unshadowed copy, a pixel, a memory write or an
  expansion is scaled from 1× by nearest neighbour.
- **Text:** a per-glyph hook in `TextAtlas` (anton-host, host only) draws each glyph with the
  face it was cut from, at the firmware's pen and baseline. The glyphs' own blits are skipped.
- **Step 2:** `Component::paintHiRes(Graphics &, HiResGraphics &)` (anton-host, host only).
  RepaintManager asks for it first; if it answers true, the hi-res copy of `paint()` is left
  out. `FaderControl` answers for the fader variants and the dial (rounded tracks and bars,
  the dial's ring as arcs). The other widgets keep the step 1 path, which already looks like
  the editor (below).
- **Window and screenshots:** the window shows the hi-res canvas in the screen's place
  (touch goes through the logical size, so it is divided by N) and opens at N× its size, kept
  on the desktop. `screenshot FILE hires` writes the hi-res canvas.
- **The 1× picture is unchanged:** all sims pass with `EXTRA_OPTIONS="--hires 2|3"`, and
  `tests/hires.sim` passes. The walker's 1× screenshots are pixel-identical with and without
  `--hires` (97/97).
- **Against the editor's SVG** (`tools/hires_compare.py`): the canvas sits 25 px below our
  screen's top (measured), not 27. 93.5% of the pixels of Euclidean's page 3 are within
  tolerance; the remainder is the firmware's own metrics and its dimming
  (`docs/fidelity-findings.md` §6).
- **Without Qt 6:** without Qt 6, or with `-DHIRES=OFF`, the build is as before.

**After phase 9: the web editor's upload through Midi Through** (2026-11-21). The user's
110 KB "Cartesian 1.0" preset arrived corrupt: a chunk was missing in the middle.

- **Cause:** the ALSA input pool did not overflow. Midi Through, bridged both ways with
  Electra CTRL, sends the firmware's own output straight back into CTRL, so a reply to an
  earlier request landed inside the upload. Reproduced: an info request followed by 110 KB
  sent unpaced the way Chrome does is corrupt with the loop and intact without it.
- **Fixes:**
  - The host recognises its echoes from a Midi Through loop and drops them.
  - The input thread only drains; a second thread delivers. An unpaced burst straight into
    CTRL survived about 150 KB before, and 1.5 MB after.
  - An overrun goes into the firmware log once per burst, with the count of refused events.
  - B10: no snapshot database without a project id, and none created by opening one.
- **Test:** `tests/alsa.sh` has the unpaced cases. The Midi Through case is skipped while
  another client uses Midi Through.

## 7. Risks

- **The RA8876 emulation.** It is the largest piece, and the text needs an exact BTE: the
  chroma key, the expansion with its key colours, widths and strides, and the colour depth. A
  wrong detail shows as garbled or missing text. Mitigation:
  - screenshots from phase 3 on;
  - read `lib/RA8876/RA8876.cpp` for the register semantics of each method, and get the RAiO
    RA8876 datasheet;
  - if a unit is at hand, compare with the firmware's own screenshot (`7F 76`, fetched with
    `02 35`; `src/Graphics/ScreenCapture.cpp`).
- **64-bit.** The size asserts are known. Pointers stored in 32-bit fields, or a pointer
  difference stored in `uint16_t` indexes, are not known but plausible (the MDT port had one).
  Mitigation: ASan/UBSan from phase 3.
- **Hidden hardware answers at boot:** `Hardware::initialise()` may wait for a chip (touch
  controller ID, SD card detect, the RA8876's status bits through `waitForStatus`). The stubs
  have to answer "ready". Find these in phase 2 from where the boot hangs.
- **Timing differences:**
  - the host is fast, so bugs that need a slow repaint or a full DIN line (the 600-message
    burst of `ARCHITECTURE.md` §5.3) may hide;
  - the cooperative timer keeps the order of events, not their durations;
  - optional later: a throttle (repaint cost per pixel, DIN at 31,250 baud).
- **Long SysEx through ALSA:** the sequencer delivers big SysEx in fragments. Feed them to the
  USB rings as 4-byte USB MIDI packets in order, so the CTRL upload path (which writes large
  transfers straight to a temporary file) is exercised as on the unit. Test with
  `electraone-cli` uploads of the stress presets (100 KB+).
- **Case-sensitive file names** (macOS-developed firmware): includes (known, patched) and
  maybe runtime file names on the card. Watch the log in phases 2 and 5.
- **Upstream churn:** the firmware is very active. A pin bump can break the boundary: a new
  RA8876 call, a new hardware task, a new static assert, a patch that no longer applies.
  Mitigation: `tools/survey.sh` and `tests/run.sh` after each bump, and the patches upstream.
- **`electraone-cli` port matching:** it may look for a port name in a form the ALSA client
  doesn't give. Check in phase 5; the client and port names are configurable.

## 8. Open questions

1. **Upstream (nice to have, §3.9 policy):** offer the host BSP and the patches to Electra One (Martin Pavlas is actively
   working on firmware-mk1), and when: after phase 3, or after phase 8?
2. **The panel drawing in the SDL window:** a simple schematic panel (proposed), or a photo of
   the unit as the background?
3. **The knob step unit** (**decided**, phase 4): 1/64 of a turn (128 of the decoder's 8192
   counts) for a wheel click, an arrow key and one `pot N STEPS` step; Shift: 1/8 of that (16
   counts). A proportional control spans its range in 300° = about 53 steps, a list moves one
   entry per 45° = 8 steps. A turn touches the knob for 300 ms, so the 8-count backlash of a
   touched knob applies (not the 24 of an untouched one) and fine steps work. Revisit if the
   feel by hand says otherwise.
4. **The RAM model** (`--ram-model teensy` as the default): should the host refuse presets the
   unit refuses (the default here), or load anything?
5. **DIN line timing:** simulate 31,250 baud on `MIDI 1/2` from the start, or leave it for
   later?
6. **The licence of this repository:** GPL-3.0-or-later like the firmware (assumed). The files
   copied from the MDT port carry their origin in the header; the Teensy core parts keep
   PJRC's MIT-style notice; Lua and ArduinoJson are MIT, SdFat MIT (assumed).
