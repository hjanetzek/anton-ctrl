# Electra One mk1 firmware on Linux

The Electra One mk1 firmware (`firmware-mk1/`, the MIDI Controller app) built for the
Linux desktop against a host board layer (`host/`). The plan, its state and its findings are
in [PLAN.md](PLAN.md).

## Checkout

```sh
git clone … electra-one && cd electra-one
git submodule update --init
```

The submodule is on a local branch `electra-host`: upstream (github.com/electraone/firmware-mk1
at 93ad374) plus small `ELECTRA_HOST` changes, one commit each (PLAN.md §3.9). They can be
exported for upstream with `git -C firmware-mk1 format-patch 93ad374..electra-host`.

## Build

Needs CMake, Ninja, a C++17 compiler (GCC 14+ or Clang), GNU make (CMake asks the firmware's
Makefile for its source lists), zlib, SDL2 (optional: without it the build is headless only)
and Python 3.

```sh
cmake -S . -B build -G Ninja
cmake --build build                 # -> build/electra
```

Options: `-DSANITIZE=ON` (ASan + UBSan, use a separate build directory, e.g.
`cmake -S . -B build-asan -G Ninja -DSANITIZE=ON -DZERO_MALLOC=OFF`), `-DZERO_MALLOC=OFF` (no
zeroed allocations). Run the ASan build with `ASAN_OPTIONS=detect_leaks=0`.

## Run

```sh
tools/mkcard.sh /tmp/card                # a card with the compat preset in slot 1
build/electra --card /tmp/card           # the window
build/electra --card /tmp/card --scale 0.75
build/electra --headless --card /tmp/card
```

The window (SDL2): the screen with 12 knobs in two rows under it and the 6 buttons at its
sides.

| Input | Does |
| --- | --- |
| left mouse button on the screen | touch (hold for a long touch: the detail view) |
| left mouse button on a knob | knob touch while held; drag up/down to turn |
| mouse wheel over a knob | turn it, 1/64 turn a click |
| left mouse button on a button | press while held |
| `1`-`6`, `Q` `W` `E` `R` `T` `Y` (or `Z`) | select knob 1-6 (top row), 7-12 (bottom row); touched while held |
| arrow keys, wheel elsewhere | turn the selected knob |
| Shift with wheel, arrows or drag | fine steps (1/8) |
| `F1` `F2` `F3` | left top, middle, bottom button (control sets 1, 2, 3) |
| `F4` `F5` `F6` | right top (request patches), middle (snapshots), bottom (pages) |
| `F12` | `window-N.png` |
| `Ctrl+Q` or closing the window | quit |

- `--card DIR`: the SD card (a directory; created and laid out by the firmware on its first
  boot). Default `./card`.
- `--headless`: no window (no display needed; the screen is rendered in software either way).
- `--scale F`: the window's size, times 1304 × 870.
- `--port N`: the UDP control port on 127.0.0.1 (default 5000, 0 = none).
- `--eeprom FILE`: the EEPROM (default `DIR.eeprom` next to the card).
- `--ram-model teensy|unlimited`: the free-RAM figure the firmware sees (default `teensy`).

The firmware's log goes to stderr.

The control port takes one text command per datagram and answers each:

```sh
tools/electra_ctl.py ping           # pong
tools/electra_ctl.py uptime         # seconds, main loop passes, timer calls, longest pass, heap
tools/electra_ctl.py tasks          # each firmware task: runs, last run, longest run
tools/electra_ctl.py log 20         # the last lines of the firmware log
tools/electra_ctl.py screenshot /tmp/screen.png   # a PNG of the panel
tools/electra_ctl.py pixel 40 60    # one pixel of the panel, RRGGBB
tools/electra_ctl.py pot 1 10       # turn knob 1 by 10 steps of 1/64 turn
tools/electra_ctl.py potTouch 1 1   # touch knob 1 (0: release)
tools/electra_ctl.py touch 92 67 800    # a touch of 800 ms at 92, 67
tools/electra_ctl.py button rightBottom # leftTop ... rightBottom, [down|up]
tools/electra_ctl.py quit
```

## Cards and tests

```sh
tools/mkcard.sh /tmp/card           # a card with the compat presets in slots 1-4 (compat in slot 1)
build/electra --headless --card /tmp/card
tests/run.sh                        # every tests/*.sim on a fresh card: PASS/FAIL
ELECTRA=build-asan/electra tests/run.sh
```

A `.sim` script holds control-port commands, `wait MS` and expectations
(`expect pixel X Y RRGGBB [TOL]`, `expect log REGEX`, `expect reply CMD = REGEX`); see
`tools/electra_sim.py`.

## The survey

```sh
tools/survey.sh                     # every firmware source, -fsyntax-only, the build's flags
tools/survey.sh --baseline          # the firmware against its own bsp/ (the starting point)
```

Run it with bash. It writes `build/survey/summary.txt`; the committed results are in
`survey/`. Run it after each bump of the submodule.
