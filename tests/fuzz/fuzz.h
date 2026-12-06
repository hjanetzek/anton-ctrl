/*
 * fuzz.h - what the fuzz harnesses share (docs/fuzzing.md).
 *
 * A harness is one source file with one FUZZ_TARGET(name). Built with
 * -DFUZZ=ON (clang) it is a libFuzzer executable, build-fuzz/fuzz_NAME; in
 * the other builds every harness is linked into build/fuzz_replay
 * (FUZZ_REPLAY), which runs given inputs through a named target once each
 * (tests/fuzz_replay.sh: the regression inputs in tests/fuzz/regressions).
 *
 * The runtime harnesses (load, midi, sysexapi, api) share one anton_runtime
 * (fuzz_common.cpp: one per process, as the library allows), each with its
 * own presets in its own slots, the Lua watchdog on (a script's endless
 * loop is a Lua error, not a hang) and every call bounded by a timeout: a
 * call that times out is a hang of the firmware outside Lua and aborts,
 * as does a runtime that died (the firmware asked for a reset).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>

#ifdef FUZZ_REPLAY
typedef int (*FuzzEntry)(const uint8_t *data, size_t size);
struct FuzzRegistration {
    FuzzRegistration(const char *name, FuzzEntry entry);
};
#define FUZZ_TARGET(NAME)                                                                     \
    static int fuzz_##NAME(const uint8_t *, size_t);                                         \
    static FuzzRegistration fuzzRegistration_##NAME(#NAME, fuzz_##NAME);                     \
    static int fuzz_##NAME
#else
#define FUZZ_TARGET(NAME) extern "C" int LLVMFuzzerTestOneInput
#endif

struct anton_runtime;

namespace fuzz
{

/* the runtime (made at the first call; aborts when it cannot be) */
anton_runtime *runtime(void);
/* a scratch directory of this process (made once) */
const std::string &scratch(void);
/* a file of the repository (FUZZ_SOURCE_DIR) */
std::string source(const std::string &relative);
bool exists(const std::string &path);
bool writeFile(const std::string &path, const uint8_t *data, size_t size);
/* a preset into slot (0-71), checked: aborts when a file is there and does
 * not load; false when the file is not there (data/ is a link to the
 * presets, not in a fresh checkout) */
bool loadFixture(int slot, const std::string &epr, const std::string &lua = "");
/* a call's result checked: a timeout or a dead runtime aborts */
int check(int result, const char *call);
/* the rings emptied (the log printed with FUZZ_VERBOSE=1) */
void drain(void);
/* bytes into a source's input as one JACK event would bring them
 * (midiFromOutsideTagged: running status, SysEx assembled across events);
 * port 0, 1, 3 or 4; tag the slot + 1, 0 every source */
void midiEvent(int port, const uint8_t *bytes, size_t length, int tag);
/* until the firmware has taken everything in and run its callbacks; the
 * SysEx assemblies of the tags ended (an unterminated one dropped) */
void midiSettle(const int *tags, int count, int slot);
/* every call's timeout (ms) */
const int timeoutMs = 20000;

} // namespace fuzz
