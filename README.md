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
Makefile for its source lists) and Python 3.

```sh
cmake -S . -B build -G Ninja
cmake --build build --target firmware   # the firmware's objects
```

Options: `-DSANITIZE=ON` (ASan + UBSan, use a separate build directory such as
`build-asan`), `-DZERO_MALLOC=OFF` (no zeroed allocations).

## Run

Not yet: phase 2 of PLAN.md links and boots the firmware. Phase 1 compiles it
(`cmake --build build --target firmware`).

## The survey

```sh
tools/survey.sh                     # every firmware source, -fsyntax-only, the build's flags
tools/survey.sh --baseline          # the firmware against its own bsp/ (the starting point)
```

Run it with bash. It writes `build/survey/summary.txt`; the committed results are in
`survey/`. Run it after each bump of the submodule.
