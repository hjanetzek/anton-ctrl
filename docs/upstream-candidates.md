# Upstream candidates

Bugs and portability problems in the firmware (github.com/electraone/firmware-mk1, pinned at
93ad374, v5.0.6) found by the Linux host build, which upstream could fix. Offering them is
nice to have, not a requirement (PLAN.md §3.9).

**How to keep this file:**

- One entry per problem. When a fix exists, put it as its own commit on the submodule
  branch `electra-host`, separate from host-only changes, and give the commit id here.
- Host-only changes (`ELECTRA_HOST` guards, host build adaptations) don't belong here,
  unless they show a real upstream problem.
- Status: **open** (found, no fix yet), **fixed** (a commit on `electra-host`), **sent**
  (offered upstream, with a link), **merged**, **dropped** (with the reason).
- Severity: **bug** (wrong behaviour or undefined behaviour on the unit too),
  **portability** (breaks only other compilers or file systems), **cosmetic**.

## Bugs

| # | Where | Problem | Effect on the unit | Found by | Status |
| --- | --- | --- | --- | --- | --- |
| B1 | `bsp/Stream.cpp`, `Stream::findUntil` | `find()` passes no terminator, and `findUntil()` takes `strlen(NULL)` | It works by accident: address 0 is the vector table, whose first byte is 0, so the length comes out as 0. Any other memory layout faults. | host boot, preset name scan (segfault) | fixed `d9c57c8` |
| B2 | `bsp/usb/usb_midi.c` | `data[2] << 24` shifts a promoted `int`, which overflows for bytes ≥ 0x80 | Undefined behaviour on every 4th-byte value ≥ 0x80 (e.g. `F7` ending a SysEx). GCC on ARM happens to give the intended result. | UBSan | fixed `d50224f` |
| B3 | `src/Utils/helpers.cpp`, `copyString` | `strncpy` onto itself: `MainWindow::switchPage()` sets the info text to the info text, and `strncpy`'s buffers must not overlap | Undefined behaviour on each page switch; harmless with newlib's `strncpy` as long as source and destination are the same pointer | ASan | fixed `48d3e17` |
| B4 | `apps/controller/src/Model/Snapshots.cpp:469–477`, `Snapshots::createSnapshotDir` | `return (false)` sits outside the inner `if`, so the function also returns false after it created `snaps` successfully | On a fresh card the first boot logs "Snapshots::initialise: cannot create snapshot directories" and skips the rest of the snapshot setup. The next boot finds `snaps` and completes, creating the project directory and `snapshot.db`. | host boot log on an empty card | open |
| B5 | `src/System/TaskProcessSysex.cpp:276–279`, `processSysexMemory` (execute Lua, `08 0D`) | the payload is copied into a VLA of its length, then the terminating zero is written one past its end | A stack write one byte past the buffer on every Lua line sent over SysEx; what it overwrites depends on the frame layout | ASan (`tests/sysex.sim`) | fixed `1cfeff6` |
| B6 | `apps/controller/src/Model/Presets.cpp:264–268`, `Presets::reset` | `preset.reset()` frees the control values, then `parameterMap.clear()` walks their `nextDestination` chains (`LookupEntry::removeAllDestinations`), reading and writing freed memory | On every preset load after the first: reads and nullptr writes into freed heap blocks, which `preset.reset()`'s own later allocations (e.g. `luaFunctions`) may already reuse: heap corruption | ASan (preset switch after an upload, `tests/alsa.sh`) | fixed `2e288ad` |

## Portability

| # | Where | Problem | Found by | Status |
| --- | --- | --- | --- | --- |
| P1 | `apps/controller/src/Midi/Midi.h:4` | `#include <String>` resolves only on a case-insensitive file system (macOS), where it is `<string>` | host survey | fixed `893c7b8` |
| P2 | `bsp/compat.h:167` | `#include "String.h"`, the same case problem (167 files fail on Linux) | host survey | open (the host BSP replaces `compat.h`; upstream would rename the include) |
| P3 | `src/Components/Component.cpp` | `std::find` without `#include <algorithm>`; it came in transitively with the ARM toolchain's headers | host survey | fixed `351026b` |
| P4 | `lib/lua/loadlib.c` | `lua_compat_exists()` used without a declaration; an implicit function declaration is an error from GCC 14 on | host survey | fixed `0e1769a` |
| P5 | `src/Lua/luabridge.cpp` / `luaBridge.cpp` (and `.h`) | the same content tracked twice under names that differ only in case (since `9ea5f82`). A case-insensitive checkout keeps one; a case-sensitive one gets both, and the Makefile's wildcard compiles both (duplicate symbols). The host CMake drops `luaBridge.cpp` | phase 1 | open |

## Cosmetic

| # | Where | Problem | Status |
| --- | --- | --- | --- |
| C1 | `Snapshots.cpp:485–490` | "snaphot" typo in a log message; "directory created" is logged at `LOG_ERROR` | open |
