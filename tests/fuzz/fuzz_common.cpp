/*
 * fuzz_common.cpp - the runtime the harnesses share (fuzz.h).
 */
#include "fuzz.h"
#include "anton.h"

#include "hostapi.h"
#include "midi.h"

#include <dirent.h>
#include <mutex>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

/* the sanitizers' (weak: the replay build may have none) */
extern "C" void __sanitizer_print_stack_trace(void) __attribute__((weak));

#ifndef FUZZ_SOURCE_DIR
#define FUZZ_SOURCE_DIR "."
#endif

namespace fuzz
{

const std::string &scratch(void)
{
    static std::string dir;
    if (dir.empty()) {
        const char *tmp = getenv("TMPDIR");
        std::string pattern = std::string(tmp && tmp[0] ? tmp : "/tmp") + "/anton-fuzz-XXXXXX";
        char *made = mkdtemp(&pattern[0]);
        if (!made) {
            perror("fuzz: mkdtemp");
            abort();
        }
        dir = made;
    }
    return dir;
}

std::string source(const std::string &relative)
{
    return std::string(FUZZ_SOURCE_DIR) + "/" + relative;
}

bool exists(const std::string &path)
{
    struct stat info;
    return stat(path.c_str(), &info) == 0;
}

bool writeFile(const std::string &path, const uint8_t *data, size_t size)
{
    FILE *out = fopen(path.c_str(), "wb");
    if (!out) {
        return false;
    }
    bool ok = fwrite(data, 1, size, out) == size;
    return fclose(out) == 0 && ok;
}

static bool verbose(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("FUZZ_VERBOSE");
        on = v && v[0] == '1';
    }
    return on;
}

anton_runtime *runtime(void)
{
    static anton_runtime *rt = nullptr;
    static std::once_flag once;
    std::call_once(once, [] {
        /* a script's call into Lua that runs longer than this is cut short
         * (host/bsp/hostluawatch.cpp): an endless loop is not a hang */
        hostSetLuaWatchdog(250);
        anton_options options;
        anton_options_init(&options);
        const std::string dir = scratch() + "/instance";
        options.dir = dir.c_str();
        options.transport = ANTON_TRANSPORT_INTERNAL;
        options.timeout_ms = 60000;
        rt = anton_create(&options);
        if (!rt) {
            char why[256];
            anton_last_error(nullptr, why, sizeof why);
            fprintf(stderr, "fuzz: anton_create: %s\n", why);
            abort();
        }
        /* at exit: the firmware thread ended before the static destructors
         * run (it would use what they free), then out without them: the
         * firmware's state is not torn down (anton.h anton_destroy), and
         * the leak check at exit would report all of it */
        atexit([] {
            anton_destroy(rt);
            fflush(stdout);
            fflush(stderr);
            _exit(0);
        });
    });
    return rt;
}

/* a hang: the firmware thread's stack, printed by itself (SIGUSR2 to the
 * thread named anton-fw) */
static void printStack(int)
{
    if (__sanitizer_print_stack_trace) {
        __sanitizer_print_stack_trace();
    }
}

static void firmwareStack(void)
{
    signal(SIGUSR2, printStack);
    DIR *tasks = opendir("/proc/self/task");
    while (dirent *task = tasks ? readdir(tasks) : nullptr) {
        char path[64], name[32] = "";
        snprintf(path, sizeof path, "/proc/self/task/%s/comm", task->d_name);
        FILE *comm = fopen(path, "r");
        if (!comm) {
            continue;
        }
        if (fgets(name, sizeof name, comm) && strncmp(name, "anton-fw", 10) == 0) {
            fprintf(stderr, "fuzz: the firmware thread (%s):\n", task->d_name);
            syscall(SYS_tgkill, getpid(), atoi(task->d_name), SIGUSR2);
            usleep(500000);
        }
        fclose(comm);
    }
    if (tasks) {
        closedir(tasks);
    }
}

int check(int result, const char *call)
{
    if (result == ANTON_ETIMEDOUT) {
        firmwareStack();
        char why[256];
        anton_last_error(runtime(), why, sizeof why);
        fprintf(stderr, "fuzz: %s timed out (%s): the firmware hangs outside Lua\n", call, why);
        drain();
        abort();
    }
    if (result == ANTON_EDEAD || anton_alive(runtime()) != 1) {
        fprintf(stderr, "fuzz: %s: the runtime died (the firmware asked for a reset)\n", call);
        drain();
        abort();
    }
    return result;
}

bool loadFixture(int slot, const std::string &epr, const std::string &lua)
{
    const std::string path = source(epr);
    if (!exists(path)) {
        if (verbose()) {
            fprintf(stderr, "fuzz: %s is not there, slot %d stays empty\n", path.c_str(), slot);
        }
        return false;
    }
    const std::string luaPath = lua.empty() ? "" : source(lua);
    int result = check(anton_source_load(runtime(), slot, path.c_str(),
                                      luaPath.empty() ? nullptr : luaPath.c_str(), nullptr,
                                      ANTON_PORT_PORT1, 60000),
                       "anton_source_load (fixture)");
    if (result != ANTON_OK) {
        char why[512];
        anton_last_error(runtime(), why, sizeof why);
        fprintf(stderr, "fuzz: the fixture %s does not load: %s\n", path.c_str(), why);
        drain();
        abort();
    }
    return true;
}

void drain(void)
{
    anton_runtime *rt = runtime();
    int overflow = 0;
    anton_value_event values[64];
    while (anton_read_values(rt, values, 64, &overflow) > 0) {
    }
    anton_view_event views[64];
    while (anton_read_view(rt, views, 64, &overflow) > 0) {
    }
    anton_lane_sample lanes[64];
    anton_read_lanes(rt, lanes, 64, &overflow);
    anton_log_line lines[64];
    int n;
    while ((n = anton_read_log(rt, lines, 64, &overflow)) > 0) {
        if (verbose()) {
            for (int i = 0; i < n; i++) {
                fprintf(stderr, "log %d: %s\n", lines[i].level, lines[i].text);
            }
        }
    }
}

void midiEvent(int port, const uint8_t *bytes, size_t length, int tag)
{
    midiFromOutsideTagged(port, bytes, length, tag, "fuzz");
}

void midiSettle(const int *tags, int count, int slot)
{
    /* F4 (undefined, no data) ends an unterminated SysEx and is nothing
     * itself */
    const uint8_t end = 0xF4;
    for (int i = 0; i < count; i++) {
        for (int port : { 0, 1, 3, 4 }) {
            midiFromOutsideTagged(port, &end, 1, tags[i], "fuzz");
        }
    }
    anton_runtime *rt = runtime();
    /* a call is answered between two main loop passes: the MIDI interrupt
     * and processMidi have run in between */
    for (int round = 0; round < 2000; round++) {
        const bool idle = hostMidiTaggedPending() == 0;
        char *json = nullptr;
        if (check(anton_pages(rt, slot, &json, timeoutMs), "anton_pages") == ANTON_OK) {
            anton_free(json);
        }
        if (idle && round >= 2) {
            return;
        }
    }
    fprintf(stderr, "fuzz: the firmware does not take its MIDI input\n");
    abort();
}

} // namespace fuzz
