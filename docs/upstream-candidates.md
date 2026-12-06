# Upstream candidates

Bugs and portability problems in the firmware (github.com/electraone/firmware-mk1, pinned at
93ad374, v5.0.6) found by the Linux host build, which upstream could fix. Offering them is
nice to have, not a requirement (PLAN.md §3.9).

**How to keep this file:**

- One entry per problem. When a fix exists, put it as its own commit touching only
  `firmware-mk1/` (the subtree), separate from host-only changes, and give the commit id
  here; `git format-patch --relative=firmware-mk1 -1 <id>` makes the patch for upstream.
- Host-only changes (`ANTON_HOST` guards, host build adaptations) don't belong here,
  unless they show a real upstream problem.
- Status: **open** (found, no fix yet), **fixed** (a commit on `anton-host`), **sent**
  (offered upstream, with a link), **merged**, **dropped** (with the reason).
- Severity: **bug** (wrong behaviour or undefined behaviour on the unit too),
  **portability** (breaks only other compilers or file systems), **cosmetic**.

## Bugs

| # | Where | Problem | Effect on the unit | Found by | Status |
| --- | --- | --- | --- | --- | --- |
| B1 | `bsp/Stream.cpp`, `Stream::findUntil` | `find()` passes no terminator, and `findUntil()` takes `strlen(NULL)` | It works by accident: address 0 is the vector table, whose first byte is 0, so the length comes out as 0. Any other memory layout faults. | host boot, preset name scan (segfault) | fixed `74e8a47` |
| B2 | `bsp/usb/usb_midi.c` | `data[2] << 24` shifts a promoted `int`, which overflows for bytes ≥ 0x80 | Undefined behaviour on every 4th-byte value ≥ 0x80 (e.g. `F7` ending a SysEx). GCC on ARM happens to give the intended result. | UBSan | fixed `d3d9598` |
| B3 | `src/Utils/helpers.cpp`, `copyString` | `strncpy` onto itself: `MainWindow::switchPage()` sets the info text to the info text, and `strncpy`'s buffers must not overlap | Undefined behaviour on each page switch; harmless with newlib's `strncpy` as long as source and destination are the same pointer | ASan | fixed `7014bfb` |
| B4 | `apps/controller/src/Model/Snapshots.cpp:469–477`, `Snapshots::createSnapshotDir` | `return (false)` sits outside the inner `if`, so the function also returns false after it created `snaps` successfully | On a fresh card the first boot logs "Snapshots::initialise: cannot create snapshot directories" and skips the rest of the snapshot setup. The next boot finds `snaps` and completes, creating the project directory and `snapshot.db`. | host boot log on an empty card | fixed `9f1bcc9` |
| B5 | `src/System/TaskProcessSysex.cpp:276–279`, `processSysexMemory` (execute Lua, `08 0D`) | the payload is copied into a VLA of its length, then the terminating zero is written one past its end | A stack write one byte past the buffer on every Lua line sent over SysEx; what it overwrites depends on the frame layout | ASan (`tests/sysex.sim`) | fixed `3271009` |
| B6 | `apps/controller/src/Model/Presets.cpp:264–268`, `Presets::reset` | `preset.reset()` frees the control values, then `parameterMap.clear()` walks their `nextDestination` chains (`LookupEntry::removeAllDestinations`), reading and writing freed memory | On every preset load after the first: reads and nullptr writes into freed heap blocks, which `preset.reset()`'s own later allocations (e.g. `luaFunctions`) may already reuse: heap corruption | ASan (preset switch after an upload, `tests/alsa.sh`) | fixed `7efcfec` |
| B7 | `src/Hardware/USBDevice.h/.cpp` | the USB vendor and product ids are kept as `uint8_t` | The USB host device list (`02 10`) reports a device's `vid`/`pid` cut to their low byte (1234:5678 as 52, 120) | virtual USB host device, `tests/usbhost.sim` | fixed `946294d` |
| B8 | `src/Midi/MidiOutput.cpp`, `sendUsbHostDevices` | an unplugged socket is skipped only when its driver name is empty, but `USBDevice::reset()` leaves "NONE" | After a device is unplugged, `02 10` lists a nameless device with ids 0:0 until the next device is plugged in | virtual USB host device, `tests/usbhost.sim` | fixed `91e0bbf` |
| B9 | `src/Midi/MidiUsbHost.h`, every `send…` | output for Electra One port `p` goes to `USBDevices[p]`, i.e. to USB host socket `p`, and on cable `p`; but `USBDevices` is indexed by socket, and each socket's device has its own port assignment (`midiBus`, default port 1) | A device in socket 2 gets nothing of what the Electra One sends on port 1 (its default), and a device in socket 1 assigned to port 2 gets nothing; output for port 2 reaches socket 2's device on cable 2, which a one-cable device ignores. Input is right (`readMidi` maps each socket by its `midiBus`). Expected: send to every socket whose `midiBus` is `p`, on cable 1. | virtual USB host devices (one in socket 2 only) | fixed `f04c52b` |
| B10 | `apps/controller/src/Model/Database.h` `open()`, `Snapshots::initialise`, `SnapshotsView::updateSnapsButtons` | `open()` opens with `FILE_WRITE`, which on SdFat includes `O_CREAT`: opening a database that does not exist creates an empty file, which every later `open()` reports as "File is broken", and which `createSnapshotDatabase()` never replaces (it creates only where no file exists). The snapshots window does this with no preset loaded or after a preset that failed to parse: the project id is empty and the path is `ctrlv2/snaps//snapshot.db` | Seen on the host (a 0-byte `snaps//snapshot.db`, "Database::open: File is broken" repeating); the same on a unit by reading the code (SdFat's `FILE_WRITE` is `O_RDWR \| O_CREAT \| O_AT_END`). Expected: a missing database is not opened, no snapshots without a project id, and an empty file is made again. | open the snapshots window with no preset loaded | fixed `4d0fe21` |
| B11 | `apps/controller/src/Model/Preset.cpp`, `Preset::parseValue` | a pad's default is stored as the message's `onValue`/`offValue`, but `Control::setDefaultValue` tells on from off by `defaultValue == 1` (a pad's value is 0 or 1) | A pad with `"defaultValue": "on"` and any `onValue` other than 1 (the usual 127) comes up off | the widget gallery (`tests/gallery.sim`) | fixed `1321080` |
| B12 | `src/Components/List.cpp`, `List::setIndex` | reads `getList()->getMaxIndex()` with no null check; a list value without an `overlayId` has no list | A preset with such a list control crashes while its page is built (null pointer read) | the widget gallery, ASan | fixed `f01c0cb` |
| B13 | `apps/controller/src/Components/ListDetailControl.cpp`, `onTouchClick` (unpaged) | chooses `touchY / itemHeight` without checking it against the number of items | A touch in the empty part of a short list's detail window chooses an item past the end: reads past the overlay's items and sends whatever value it finds | the widget gallery, ASan | fixed `7079ec5` |
| B14 | `src/Events/ButtonBroadcaster.cpp`, `triggerCallbacks` | each listener in the address-ordered map is checked for being active when it is reached, so a window activated by an earlier listener's callback gets the same press | Closing the preset selection with the right middle button also opens the snapshots when the main window sorts after the preset selection window: depends on heap addresses (seen with `--hires 2`, not without) | the widget gallery (`tests/gallery.sim` with `--hires 2`) | fixed `3e46df6` |
| B15 | `apps/controller/src/Components/GroupControl.cpp`, `paint` (and the `LookAndFeel::paint…Group` it calls) | the label is printed at the group's width, but the text renderer does not clip, so a longer label runs past the group's right edge | A long group label is drawn over the next group, and the part outside the group stays bright when the group is dimmed | the widget gallery (`gallery-pads`, page 2) | fixed `24280ce` |
| B16 | `apps/controller/src/Model/Presets.cpp`, `loadPreset` | the preset list's slot names are read from the files only at start-up and after an upload | A slot whose file changed any other way keeps its old name in the preset selection until the next restart (on the host: after a control-port `load`) | `tests/gallery.sim` (`gallery-window-presets`) | fixed `c8a98c6` |
| B17 | `apps/controller/src/Windows/MainWindow.cpp`, `setControlSlot` (page form), `switchControlSet`, `setRamPercentage` | they call `pageView->…` unguarded, but Lua's `preset.onLoad` runs before the first page view is built | A preset whose `onLoad` moves a control to another slot (`control:setSlot`) calls into a null `PageView`: undefined behaviour, a crash under ASan | the XY Pad and LFO template (`data/xy-lfo`) under ASan | fixed `6bf9edb` |
| B18 | `src/Events/PotBroadcaster.cpp`, `triggerCallbacks` | the dispatch walks the live listener map and, on a touch-up, resets each listener's step count after calling it; a callback that closes a window deletes the listener it is in and its siblings. The same pattern, without a crash seen: `ButtonBroadcaster` (B14 kept the live map iterator, which a callback that closes the next window in the map leaves dangling) and the touch dispatch's walk up the parents (guarded only by the window change and `uiEventsValid`) | A knob lifted over a tile of the page selection: the tile's `Button::onPotTouchUp` chooses the page and `PageSelection::setActivePage` closes the selection (unless the right bottom button is held), deleting the button, which the dispatch then reads: heap-use-after-free, a crash under ASan (seen after 80 minutes with Send LFO). On a unit it writes into freed heap | `tests/pagetouch.sim` under ASan | fixed `8de240a` |
| B19 | `apps/controller/src/Model/Presets.cpp`, `Presets::loadPreset` (the "too large" and "invalid preset" branches) | B6's order, missed in two places: a load that fails frees the preset's values with `preset.reset()` while the parameter map still chains them, and the `reset()` `loadPresetById` makes after the failure walks the chains (`ParameterMap::clear` → `LookupEntry::removeAllDestinations`) | Every preset refused as too large or invalid: reads and nullptr writes into freed heap blocks, which the next allocations may already reuse | ASan, `tests/alsa.sh` (the 400 KB unpaced upload, refused as too large once the host's RAM model stopped miscounting USB packets) | fixed `3c7bb09` |

## Portability

| # | Where | Problem | Found by | Status |
| --- | --- | --- | --- | --- |
| P1 | `apps/controller/src/Midi/Midi.h:4` | `#include <String>` resolves only on a case-insensitive file system (macOS), where it is `<string>` | host survey | fixed `c596f38` |
| P2 | `bsp/compat.h:167` | `#include "String.h"`, the same case problem (167 files fail on Linux) | host survey | open (the host BSP replaces `compat.h`; upstream would rename the include) |
| P3 | `src/Components/Component.cpp` | `std::find` without `#include <algorithm>`; it came in transitively with the ARM toolchain's headers | host survey | fixed `6122d1d` |
| P4 | `lib/lua/loadlib.c` | `lua_compat_exists()` used without a declaration; an implicit function declaration is an error from GCC 14 on | host survey | fixed `1eeda78` |
| P5 | `src/Lua/luabridge.cpp` / `luaBridge.cpp` (and `.h`) | the same content tracked twice under names that differ only in case (since `9ea5f82`). A case-insensitive checkout keeps one; a case-sensitive one gets both, and the Makefile's wildcard compiles both (duplicate symbols). The host CMake drops `luaBridge.cpp` | phase 1 | fixed `4d2fafa` (the copies removed) |

## Cosmetic

| # | Where | Problem | Status |
| --- | --- | --- | --- |
| C1 | `Snapshots.cpp:485–490` | "snaphot" typo in a log message; "directory created" is logged at `LOG_ERROR` | open |
| C2 | `FaderControl.cpp`, `ListControl.cpp`, `TextBoxControl.cpp` | the mk2's `valueOnly` fader and `thin`/`baseline` lists drew as the default; a huge value face overran the fader's bar; an empty valueOnly text box was a lone dash | fixed `ed21584` (mk2 look; the exact mk2 drawing is not documented) |

## The series

`electra-host` (in `firmware-mk1/`) is ordered for upstream (2026-11-21): first the fixes upstream
could take, one per commit, then the host build's own changes, which upstream would not want
as they are. The branch before this ordering is kept as the tag `electra-host-before-series`;
the tree is the same apart from P5's removal.

**Portable (14 commits, `93ad374..4d0fe21`):**

| # | Commit | Entry | Subject |
| --- | --- | --- | --- |
| 1 | `c596f38` | P1 | Include `<string>` in Midi.h, not `<String>` |
| 2 | `6122d1d` | P3 | Include `<algorithm>` for std::find in Component.cpp |
| 3 | `1eeda78` | P4 | Declare lua_compat_exists() in loadlib.c |
| 4 | `4d2fafa` | P5 | Remove luaBridge.cpp and luaBridge.h, copies of luabridge.cpp and .h |
| 5 | `74e8a47` | B1 | Stream::findUntil: no strlen() of a null terminator |
| 6 | `d3d9598` | B2 | usb_midi: shift the fourth packet byte as uint32_t |
| 7 | `7014bfb` | B3 | copyString: do not strncpy a string onto itself |
| 8 | `9f1bcc9` | B4 | Snapshots: go on after creating the snaps directory |
| 9 | `3271009` | B5 | Execute Lua over SysEx: room for the terminating zero |
| 10 | `7efcfec` | B6 | Clear the parameter map before the preset it points into |
| 11 | `946294d` | B7 | USBDevice: keep the USB vendor and product ids in 16 bits |
| 12 | `91e0bbf` | B8 | 02 10: leave out a USB host socket whose device was unplugged |
| 13 | `f04c52b` | B9 | USB host: send to the devices assigned to the port, on their first cable |
| 14 | `4d0fe21` | B10 | Snapshots: no database without a project id, and none made by opening one |

Exported with `git -C firmware-mk1 format-patch -o build/upstream-patches 93ad374..4d0fe21`;
the 14 patches apply with `git am` onto `93ad374`, which is also upstream's current `main`
(fetched 2026-11-21: no newer commits), and give exactly the series' tree. They have been
compiled and tested on the host build only: this machine has `arm-none-eabi-gcc` but not newlib,
so the firmware Makefile's own build could not be run (open: build them with the vendor's
toolchain and try them on a unit, B9 in particular).

**mk2 compatibility (6 commits, `4d0fe21..ad59c87`):** MAXVARS 249, then the mk2 Lua shims
(docs/mk2-lua-gaps.md). They only add names and could go upstream as a group if the mk1 is to
run mk2 presets; they come after the fixes and before the host-only commits.

**Host only (8 commits, `ad59c87..electra-host`), not for upstream as they are:** the size
asserts skipped on 64-bit (`ANTON_HOST`), Print::printf without newlib's vdprintf, the
Logger's host hook, Reset and RamMonitor for the host, the ArduinoJson capacity scale, the
`--model` hook, and the hi-res display's text hook and `paintHiRes()` (phase 9).
B11–B16 and C2 (2026-11-21/22, the widget gallery), B17, B18 and B19 are on top of the branch for now, after the mk2
commits; they belong in the portable part at the next reordering. B10 was
added to the portable part later the same day; the branch before that is tagged
`electra-host-before-b10`. P2 (`"String.h"` in bsp/compat.h) stays open: the host replaces that header.
