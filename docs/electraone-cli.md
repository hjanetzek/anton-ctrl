# Using electraone-cli with the host build

`cli/` is the vendor's command-line client and C++ library for the Electra One SysEx
protocol (github.com/electraone/electraone-cli, GPL-3.0, submodule at 1a528ac). It is the
most complete independent implementation of the protocol we have. A firmware that answers
it the way a unit does is a strong fidelity test.

Status: notes from reading the sources (2026-11-21), checked against the host build in
phase 5 (`tests/alsa.sh`). **Verified** = read in the code, **assumed** = still to test.

## Build

Out of tree, with `cli/` left unmodified:

```bash
cmake -S cli -B build/cli -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DELECTRAONE_BUILD_EXAMPLES=OFF
cmake --build build/cli
ctest --test-dir build/cli          # the cli's own unit tests (no device needed)
```

- The result is `build/cli/electraone` (CLI) and `build/cli/libelectraone.a` (library,
  CMake target `electraone_api`).
- RtMidi, CLI11, ArduinoJson (v7) and doctest are taken from the system, or else fetched
  with FetchContent. The fetch needs network access on the first configure.
- RtMidi needs the ALSA headers at configure time, or it builds without a MIDI backend.
  If ALSA was missing, delete `build/cli` and configure again.
- Possible later step: a `tools/build-cli.sh`, or an `ExternalProject` in the top-level
  CMake behind an option (`-DANTON_WITH_CLI=ON`), so the tests can rely on the binary.

## How it talks to the controller (verified)

- **Transport:** RtMidi, one output and one input port. `MidiTransport::open()` matches a
  case-insensitive substring of the port name, `CTRL` by default. It must match exactly one
  output and exactly one input port, or the command fails with the list of candidates.
- **Our names:** the host client is `Electra Controller` with the port `Electra CTRL`, so
  ALSA (and RtMidi) show `Electra Controller:Electra CTRL …`. `CTRL` matches it, and
  `Controller` does not contain `ctrl`. So the default works with no `--port` option
  (**verified**, phase 5).
- **Collisions:** with a real Electra One plugged in as well, or two host instances, `CTRL`
  matches twice and the cli refuses. Use `--port CLIENT:2` (the ALSA client number from
  `aconnect -l`, port 2 = CTRL), or `--port-index N` (from `electraone list-ports`).
  `tests/alsa.sh` finds its own client by pid. Global options (`--port`, `--pretty`,
  `--timeout`) go before the subcommand. Proposal: a host option `--client-name NAME` so that
  several instances can run side by side (e.g. parallel tests).
- **One request at a time:** the cli sends one SysEx and waits for the parsed reply
  (`--timeout`, default 3000 ms). Exit codes: 0 ACK, 1 NACK, 2 timeout or transport
  error, 3 usage error. Scripts and tests can rely on them.

## What maps to the mk1 firmware

From `firmware-mk1/SYSEX-API.md` and PLAN.md §1:

| cli group | On the mk1 firmware | Notes |
| --- | --- | --- |
| `info`, `runtime-info` | answered | `02 7F` → `01 7F`; `--model mk2` changes `model` here |
| `preset get/list/slot-info/switch/set-slot/reload/remove` | answered | `preset list` is the `02 04` check of phase 5 |
| `preset upload FILE` | answered | `01 01` with the whole preset as **one** SysEx, into the current slot (choose it first with `preset set-slot -b B -s S`). **Limit about 16 KB** (verified: 15 KB works, 17 KB fails): RtMidi's ALSA backend sends each SysEx as one event through alsa-lib's 16 KB output buffer and fails with "MidiOutAlsa::sendMessage: error sending MIDI message to port", then times out. This is on the sending side, so a real unit over USB would hit it too. Larger presets go through `files upload`. `preset upload` replaces the slot's script, so upload the Lua after the preset |
| `lua get/upload/remove/exec` | answered | `lua upload` like `preset upload`: one message, current slot, the same 16 KB limit |
| `config get/upload/remove` | answered | |
| `snapshot …` | answered except bank names | |
| `control update/override-text`, `ui …`, `events …`, `logger …`, `window …`, `midi-learn …`, `usb-devices list` | answered | `logger listen` shows the firmware log over SysEx, interleaved with events: a second log channel next to stderr |
| `files upload --location slots --type preset/lua`, `files upload --location root --type config` | answered | the staged transaction `01 2D/2E/2F`, `04 2D` with MD5. This writes a slot other than the current one, and a preset and its Lua as one commit. Chunks must be 7-bit (text only). **Verified** with stress-mixed (150 KB) plus its Lua into slot 9: loaded and byte-identical. Send the Lua with `--id 2` after a preset sent with id 1 |
| `files list/remove` (the managing half) | only the `tmp` location and the `screenshot` type | `files list --location slots` is NACKed on mk1. The staged upload to `slots` still works, because SYSEX-API.md refuses that location only for the managing half |
| `screenshot` | answered (`7F 76`) | the firmware's own `ScreenCapture`, fetched with `02 35`. On the host it runs on the emulated RA8876, so it can be compared with our `screenshot` command |
| `capture …`, `overrides`, `persisted`, `performance`, `parameter-map list`, `debug …`, `preset load-preloaded`, other `files` locations | NACKed | mk2-only features. The expected answer is a clean NACK (exit code 1), not a timeout |
| `reboot` | answered | the host restarts the process (`Reset.h`, phase 2). Check that the cli then gets a clean reply or times out cleanly |

## How we can use it

1. **Smoke test by hand** (phase 5):
   ```bash
   build/anton --card /tmp/card &              # ALSA on
   build/cli/electraone list-ports
   build/cli/electraone --pretty info
   build/cli/electraone --human preset list
   build/cli/electraone preset upload firmware-mk1/tools/compat/presets/compat.epr
   build/cli/electraone lua upload firmware-mk1/tools/compat/presets/compat.lua
   build/cli/electraone logger listen --duration 10
   ```

2. **An ALSA test suite** (`tests/cli/*.sh`, or `.sim` lines that call the cli). For each
   test: a fresh card, the host with ALSA (no `--no-alsa`), then cli commands checked by
   exit code and output, plus our `screenshot`/`pixel`/`logsearch` on the control port:
   - `info` contains `versionText` v5.0.6; `--model mk2` gives `"model":"mk2"`;
   - `preset upload` + `lua upload` of each compat and stress preset → ACK, the log shows
     the load, a screenshot shows it, and `preset get` returns the same JSON (round trip);
   - `files upload --location slots --bank 0 --slot 5` → the slot fills without switching;
     `preset switch` to it loads it;
   - every mk2-only group → exit code 1 (NACK), never 2 (timeout);
   - `events listen --pots --touch` while the control port injects `pot`/`touch` → the
     events arrive with the right ids;
   - `screenshot` → the firmware's capture, compared with our own PNG of the same frame.

   It needs the ALSA sequencer (`/dev/snd/seq`, the `snd-seq` kernel module), but no sound
   hardware. Where that is missing, the suite is skipped, as `tests/run.sh` does for SDL.

3. **The C++ library as a test driver** (later, optional). `electraone::Client` offers
   every command as a method returning `std::optional<Response>`, so a C++ test tool could
   use it instead of shelling out. It is tied to RtMidi (`MidiTransport` is concrete, not
   an interface), so it needs ALSA too, and it cannot drive the `--no-alsa` virtual
   cables. A `vmidi` transport for the library would need a change in `cli/`. Only if the
   user wants that.

4. **Fidelity against the compat baselines** (phase 7). The cli covers the request/reply
   side. `firmware-mk1/tools/compat/` covers the MIDI on the wire. Together they cover
   what a host application sees.

## Open points

- ~~Does a 100 KB+ `preset upload` arrive intact?~~ The cli can't send one (the 16 KB limit
  above). A 150 KB `01 01` sent in 256-byte sequencer events (`tests/tools/seqsysex.c`)
  arrives intact and is ACKed after about 3 s.
- A sequencer client can buffer only about 46 KB of input (the kernel's 2000-cell
  maximum), and there is no flow control between clients. A sender that bursts more
  without handling errors loses data (PLAN.md §3.5).
- `reboot` on the host: process restart vs. what the cli expects.
- Whether to build the cli from the top-level CMake (option) or keep a separate script.

## The web editor (app.electra.one)

**Verified 2026-11-21 by the owner:** the web editor's connect page finds the emulator and
uploads a preset to it.

- The page does not match port names. It sends a query to every MIDI output in turn
  ("Asking port 0 of 1 - Midi Through Port-0") and takes whatever answers like an Electra One.
- The browser saw only `Midi Through`, not the `Electra Controller` client or the other
  ALSA ports on the machine. The reason is not known: the browser's sandbox, the browser's
  Web MIDI backend, or a filter on the page.
- **Workaround:** connect the emulator's CTRL port both ways to Midi Through:
  ```bash
  aconnect "Electra Controller:2" "Midi Through:0"
  aconnect "Midi Through:0" "Electra Controller:2"
  ```
  Midi Through then carries the editor's queries to the firmware and its replies back.
  Anything else connected to Midi Through sees that traffic too.
- Proposal: a host option `--through` that makes these two connections at start-up.
