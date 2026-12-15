# Fuzzing libanton

zynthian runs Anton's core as a library inside its own process (`libanton.so`,
`docs/zynthian-inprocess-plan.md` §2, §8 answer 2): no process fallback, so a crash in the core
or the firmware takes the zynthian UI down. Crash isolation is replaced by sanitizer and fuzz
runs before release. This page is how the fuzz harnesses are built and run, what they cover,
and what they found (§18 of the plan has the summary).

## Long runs: in CI

The fuzz runs are CI's, not a local step: `.github/workflows/long.yml` (README "Long runs")
runs every target in a job of its own for 15 minutes (2 processes each). Start it with the
label **`long-ci` on a pull request** to main (every push re-runs it while the label is on), or
by hand (Actions → Long runs → Run workflow; `gh workflow run long.yml --ref BRANCH -f
fuzz_seconds=3600 -f fuzz_targets="load sysexapi"`); a weekly run on main fuzzes 20 minutes
per target. The corpora live in the Actions cache (`fuzz-corpus-TARGET-RUNID`; a run starts
from its pull request's newest, else main's, adds the seeds, and saves the minimized result),
so they grow from run to run. Before a release: a run by hand with an hour or more per target.
Locally only `tests/fuzz_replay.sh` (the regressions, in every CI run too) is routine.

### Findings from CI

A target that finds a crash, a leak, a timeout or an out-of-memory fails its job. Its summary
(the run's page, below the jobs) lists each input (`artifacts/TARGET/crash-SHA1`, ...), the
sanitizers' `SUMMARY` lines and the harness's own words (a hang outside Lua, a dead runtime), and
the commands to reproduce; the inputs and every process's log are the artifact
`fuzz-findings-TARGET` (30 days). Slow inputs (`slow-unit-*`, over 30 s) are in the logs only and
do not fail the job. To reproduce:

```sh
gh run download RUN_ID -R hjanetzek/anton-ctrl -n fuzz-findings-load -D /tmp/fuzz-load
build-asan/fuzz_replay load /tmp/fuzz-load/artifacts/load/crash-...   # any build's fuzz_replay
build-fuzz/fuzz_load /tmp/fuzz-load/artifacts/load/crash-...          # libFuzzer's, as in CI
FUZZ_VERBOSE=1 build-asan/fuzz_replay load FILE                       # with the runtime's log
```

The logs (`logs/TARGET-N.log`) hold the stack of each finding. Once fixed, the input goes to
`tests/fuzz/regressions/TARGET/` under a name that says what it was ("Regressions" below).

## Build (by hand)

clang with libFuzzer, in its own build directory (the normal builds are unaffected):

```sh
cmake -S . -B build-fuzz -G Ninja -DFUZZ=ON -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build build-fuzz            # -> build-fuzz/fuzz_{staging,load,midi,sysexapi,api,display}
tests/fuzz/seeds.sh                 # seed corpora and dictionaries (build-fuzz/corpus, dict)
tests/fuzz/run.sh api 60            # a target for a minute (the long runs are CI's)
```

`-DFUZZ=ON` builds everything (the firmware, the core, the harnesses) with
`-fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined`, so a UBSan
report is a crash too, and only the harnesses (no `anton`, no library, no widget module).
The other builds get `build/fuzz_replay` instead (`FUZZ_REPLAY`, on with `LIBRARY`): the same
harnesses with a `main` that runs given inputs once each, any compiler, under the build's
sanitizers.

`tests/fuzz/run.sh TARGET [SECONDS [JOBS]]` runs `JOBS` processes side by side on
`build-fuzz/corpus/TARGET` (new inputs are added to it) with the target's dictionary and
limits, each started again after a crash, a timeout or an out-of-memory until the time is up;
findings go to `build-fuzz/artifacts/TARGET/`, logs to `build-fuzz/logs/TARGET-N.log`. Not
libFuzzer's `-fork`: its parent crashes (clang 23) after a child's crash. LeakSanitizer is on
(per input: a leak in a loop is a crash), with Qt's font caches suppressed
(`tests/fuzz/lsan.supp`).

## The targets

All in `tests/fuzz/`. The runtime targets share one `anton_runtime` per process
(`fuzz_common.cpp`; the library allows one, created once), each with its own presets in its own
slots, `ANTON_TRANSPORT_INTERNAL`, no JACK clients.

| target | what | input |
| --- | --- | --- |
| `staging` | `presetFilesLoad` / `presetFilesRestore` (`host/linux/presetfiles.cpp`, `eproj.cpp`, `pyjson.cpp`): what `anton_source_load` and `anton_state_set` run on the caller's thread, into a temp card; then pyjson's round trip (a document read back from what was written must be written the same) | a kind byte (.epr with optional .lua, .eproj, a state into a slot or whole, an .epr named .json), the file, `\n--LUA--\n` and a script |
| `load` | a preset loaded the library's way: `anton_source_load` (staging, then `Presets::parseInto`, the script's main chunk and `onReady`) or `anton_state_set` (preset, script, Lua data, performance, values); then pages, page views, `anton_state_get`, on screen (the firmware draws it), its widgets painted; unloaded. Slot 40 | a mode byte, the file, the script |
| `midi` | arbitrary MIDI into two sources' inputs as their JACK clients hand it over (`midiFromOutsideTagged`: events of any size, running status, SysEx assembled across events, partial and malformed messages; the tagged rings, the MIDI interrupt, the router, `processMidi`, the SysEx handlers, the devices' patch responses, every `midi.on*` callback). `tests/fuzz/presets/midi` (slot 50) and `tests/fixtures/inputs` (51) | per event a header byte (port, tag, length class), the bytes |
| `sysexapi` | the firmware's SysEx dispatcher: Electra SysEx into a source's Port 1/2, let through to the SysEx API (the library drops it there; the standalone's CTRL port and the unit take it): uploads, requests, removals, Lua execution, surface calls, runtime updates. The reboot and update-mode system calls are left out | per message a length byte (and the port), the bytes after `F0 00 21 45` |
| `api` | the C API as a caller could use it: up to 48 calls chosen by the input (`FuzzedDataProvider`): `anton_page_view`/`anton_pages` with any page, `anton_set_value`/`anton_step_value`/`anton_reset_value` with any control, value id and display value (NaN, infinities, huge), `anton_turn_pot`/`anton_touch_pot`, active values, `anton_touch_control`/`anton_pot_control` with any coordinates, events and pots, `anton_request_paint`/`anton_widget_watch`/`anton_widget_frame`, foreground switches, the rings with odd sizes, `anton_lanes`, `anton_stats`, state round trips, null pointers; any slot, queued (timeout 0) now and then. Sources: Euclidean 1.2, CARTESIAN 1.0, Send LFO (`data/`; without it, as in CI, `tests/fixtures/stepgrid`, `presets/Sequencer/Step_Seq.eproj`, `tests/fixtures/lanelfo`), the widget fixtures `widgets` and `text`, `groups`, `surface-view` | structured |
| `display` | the C++ display-list replayer (`host/widget/AntonReplay`, the AntonWidget item's) into a QImage, no QQuickItem (QGuiApplication on the offscreen platform) | a byte choosing the target rect, the list |

`tests/fuzz/display_py_random.py` does the same for the Python decoder and replayer
(`zynlibs/anton/anton_widget.py`): random and mutated lists (seeds: recorded frames,
the regression inputs), decoded and painted with PySide6; only `DisplayListError` may come out.

**Hangs.** Every call has a timeout (20 s, loads 60 s); one that times out is a hang outside
Lua and aborts (as does a runtime that died, `ANTON_EDEAD`). A script's endless loop is not a hang:
the harnesses turn on the **Lua watchdog** (`hostSetLuaWatchdog(250)`,
`host/bsp/hostluawatch.cpp`): once a main loop pass has spent 250 ms in Lua, the call under
way gets a Lua error, and so does every further call of that pass, also behind a script's own
`pcall` and in coroutines (past the deadline the count hook fires at every instruction of the
thread and its state's main thread). A budget per pass, not per call: callbacks each cut at
the limit but called many times a pass held the firmware thread for minutes. It is off in the library and the
standalone (an open decision: see "Not covered").

**JSON-aware mutations.** `load` and `staging` take half their mutations from
`tests/fuzz/json_mutator.h` (`LLVMFuzzerCustomMutator`): the document parsed, its tree changed
(numbers to extremes, strings, types, elements removed, doubled, moved, members with the
parsers' keys added, subtrees copied; a state's `"epr"` mutated inside) and written again.
Byte mutations alone mostly break the JSON, and the staging refuses broken JSON before the
firmware's parser sees it.

## Corpora and dictionaries

`tests/fuzz/seeds.sh [BUILD]` fills `BUILD/corpus/TARGET` (kept across runs) from the presets
in `data/` (when there; CI has none), the shipped presets (`presets/`) and the test fixtures (.epr with their .lua, .eproj), the states `anton_state_get`
writes for the `api` target's sources and the display lists their widgets record (`fuzz_api`
with `FUZZ_SEED_DIR`), MIDI and Electra SysEx made there (notes, controllers, running status,
NRPN, a SysEx split across events, the fixture's patch response; the SysEx API's requests, a
Lua command, a small preset upload, the surface calls), and the regression inputs. The
dictionaries (`tests/fuzz/dict/`): JSON keys and values of presets, projects and states (from
the parsers' key names), the Lua API's names and some syntax, SysEx headers and commands.

## Regressions

One file per bug in `tests/fuzz/regressions/TARGET/`. `tests/fuzz_replay.sh` runs them all
through `build-asan/fuzz_replay` (else `build/fuzz_replay`; `FUZZ_REPLAY=...` for another),
and the display lists through the Python decoder too; PASS/FAIL per target, about 20 s.

## Results (2026-12-03)

Two rounds on a 48-core desktop (at most ~22 cores): an hour per target first, then every
target again with all fixes for 45-100 minutes (§18 of `docs/zynthian-inprocess-plan.md` has
the table of runs, executions and coverage). **20 bugs fixed**, each with its input in
`tests/fuzz/regressions/`:

- in the zynthian process, on a preset or state: `map()` of an empty range (division by zero),
  the preset parser (`registerFunction` on a non-string name and its endless loop past 255
  names, colours that are not strings, `"bounds": []`, a Custom control's value ids, a MIDI
  range beyond int16, a list's overlay index, a stored parameter's message type), drawing (a
  knob's ring off screen, a list bar of one item, a control without inputs), Lua
  (`control:getValue` of a value a control does not have, damaged bytecode loaded by a
  script, `commands.run("reboot")`/`"sleep"` ending or stalling the runtime), the library (a
  command in hand at a reset never answered), and the staging on the caller's thread
  (`pyjson::floatRepr` of an infinity reading past its buffer);
- in the SysEx API (not reachable through the library): a short file upload overflowing a
  global buffer;
- in the display-list replayers: the Python decoder's stray exceptions, unbounded font sizes.

staging, api, midi and display plateaued; load found bugs in the firmware's model and drawing
code until its last fix, then ran 25 minutes on 8 jobs without one, so it wants more runs
before a release (as do the timeouts the sysexapi harness met twice, which the harness now
reports with the firmware thread's stack).
What is not covered is listed in §18 and TODO.md.
