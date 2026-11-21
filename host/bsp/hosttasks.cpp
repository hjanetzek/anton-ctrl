/*
 * hosttasks.cpp - counts the runs of the firmware's tasks and timer
 * callbacks, for the control port's "tasks" and the check that no task
 * stalls (PLAN.md 6, phase 2).
 *
 * Without touching the firmware: each task function is wrapped at the link
 * (--wrap for its mangled name, as SystemTasks.cpp refers to it; the list
 * is in CMakeLists.txt and comes in as hosttasks.inc). The wrapper counts
 * and calls the real function.
 */
#include "Arduino.h"
#include "hostapi.h"

#include <stdio.h>
#include <string>

struct TaskCount {
    const char *name;
    uint64_t runs;
    uint32_t lastRunMs;
    uint32_t longestUs;
};

#define HOST_TASK(name) { #name, 0, 0, 0 },
static TaskCount counts[] = {
#include "hosttasks.inc"
};
#undef HOST_TASK

enum {
#define HOST_TASK(name) index_##name,
#include "hosttasks.inc"
#undef HOST_TASK
};

/* the wrappers: void name(void), mangled _Z<length><name>v */
#define HOST_TASK(name)                                                        \
    extern void __real_##name(void) __asm__("__real__Z" HOST_TASK_LEN_##name #name "v"); \
    extern "C" void __wrap_##name(void) __asm__("__wrap__Z" HOST_TASK_LEN_##name #name "v"); \
    void __wrap_##name(void)                                                   \
    {                                                                          \
        TaskCount &c = counts[index_##name];                                   \
        uint32_t start = micros();                                             \
        __real_##name();                                                       \
        uint32_t took = micros() - start;                                      \
        c.runs++;                                                              \
        c.lastRunMs = millis();                                                \
        if (took > c.longestUs) {                                              \
            c.longestUs = took;                                                \
        }                                                                      \
    }
#include "hosttasks.inc"
#undef HOST_TASK

std::string hostTaskReport(void)
{
    std::string report;
    uint32_t now = millis();
    for (const TaskCount &c : counts) {
        char line[160];
        if (c.runs) {
            snprintf(line,
                     sizeof line,
                     "%s runs=%llu last=%ums ago longest=%uus\n",
                     c.name,
                     (unsigned long long)c.runs,
                     (unsigned)(now - c.lastRunMs),
                     (unsigned)c.longestUs);
        } else {
            snprintf(line, sizeof line, "%s runs=0\n", c.name);
        }
        report += line;
    }
    return report;
}

/* --- the firmware's log (src/System/Logger.cpp, ELECTRA_HOST) --- */

#include <deque>
#include <mutex>

static std::mutex logLock;
static std::deque<std::string> logLines;

void host_log(uint8_t level, const char *message)
{
    static const char *const names[] = { "error", "warning", "info", "trace", "lua" };
    uint32_t ms = millis();
    fprintf(stderr,
            "%6u.%03u %-7s %s\n",
            (unsigned)(ms / 1000),
            (unsigned)(ms % 1000),
            level < 5 ? names[level] : "?",
            message);
    /* the host's memory, not the firmware's: kept out of the RAM model
     * (the 5000 lines kept were counted as a preset's heap) */
    HostHeapUncounted host;
    std::lock_guard<std::mutex> guard(logLock);
    logLines.push_back(message);
    if (logLines.size() > 5000) {
        logLines.pop_front();
    }
}

void hostLogHost(const char *message)
{
    host_log(0, message);
}

std::string hostLogTail(size_t lines)
{
    HostHeapUncounted host;
    std::lock_guard<std::mutex> guard(logLock);
    std::string out;
    size_t start = logLines.size() > lines ? logLines.size() - lines : 0;
    for (size_t i = start; i < logLines.size(); i++) {
        out += logLines[i] + "\n";
    }
    return out;
}
