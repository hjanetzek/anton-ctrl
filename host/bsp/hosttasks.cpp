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
#include <string.h>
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

#include <atomic>
#include <deque>
#include <mutex>
#include <stdarg.h>

static std::mutex logLock;
static std::deque<std::string> logLines;

static std::atomic<HostLogSink> logSink{ nullptr };

void hostSetLogSink(HostLogSink sink)
{
    logSink = sink;
}

static int hostLogLevel(const char *message);

void hostLogf(const char *format, ...)
{
    char text[1024];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(text, sizeof text, format, arguments);
    va_end(arguments);
    if (HostLogSink sink = logSink) {
        sink(hostLogLevel(text), text);
    } else {
        fprintf(stderr, "%s\n", text);
    }
}

/* The level a firmware line goes to the log sink with. The firmware writes
 * nearly everything at LOG_ERROR - its logger shows that level whenever it
 * is on, so "error" there means "always", not "wrong" (a Euclidean load:
 * about 500 lines, "getControl: control does not exist" as its script probes
 * for controls). For the sink, a LOG_ERROR line is an error only when it
 * says so (failed, cannot, invalid, refused, a Lua error, ...), a warning
 * when it reports something missing or ignored, else debug (6). A LOG_LUA
 * line is Lua's (4), but the firmware's report of a script's error (it
 * writes those at LOG_LUA too) is an error. The other levels stay. */
static bool says(const char *message, const char *const *words)
{
    for (; *words; words++) {
        if (strcasestr(message, *words)) {
            return true;
        }
    }
    return false;
}

static int firmwareLogLevel(uint8_t level, const char *message);

/* the host's own lines (hostLogf): an error when a child failed or the line
 * says so, a warning when something was missing or ignored, else debug
 * (clients made, a child exiting with 0) */
static int hostLogLevel(const char *message)
{
    if (strstr(message, "killed by signal") || strstr(message, " ended (status")
        || (strstr(message, "exited with ") && !strstr(message, "exited with 0 "))) {
        return 0;
    }
    return firmwareLogLevel(0, message);
}

static int firmwareLogLevel(uint8_t level, const char *message)
{
    static const char *const errors[] = { "error",       "fail",         "cannot",
                                          "can't",       "could not",    "unable",
                                          "invalid",     "not valid",    "refused",
                                          "broken",      "corrupt",      "no room",
                                          "too long",    "too large",    "is full",
                                          "out of memory", "exceeds",    "overflow",
                                          "***",         "denied",       nullptr };
    static const char *const warnings[] = { "not found",       "no such",     "unknown",
                                            "not implemented", "not available",
                                            "not supported",   "dropped",     "ignored",
                                            "still busy",      "not present", nullptr };
    /* expected on a fresh card, not a failure */
    static const char *const routine[] = { "cannot open setup file", nullptr };
    if (level == 4) {
        /* LOG_LUA: the scripts' own lines ("lua: ...", print and
         * logger.write) stay Lua's whatever they say; the firmware's about a
         * script (its errors: "error running function 'onReady': ...") are
         * sorted as below */
        if (strncmp(message, "lua: ", 5) == 0 || !says(message, errors)) {
            return 4;
        }
        return 0;
    }
    if (says(message, routine)) {
        return 6;
    }
    if (level != 0 && level != 2) {
        return level < 5 ? level : 0;
    }
    /* LOG_ERROR and LOG_INFO: sorted by what they say; routine info (a
     * preset loaded, "lua: transport enabled") is debug like the rest */
    if (says(message, errors)) {
        return 0;
    }
    if (says(message, warnings)) {
        return 1;
    }
    return 6;
}

/* the firmware log kept for hostLogTail and logsearch */
static void keepLine(const char *message)
{
    /* the host's memory, not the firmware's: kept out of the RAM model
     * (the 5000 lines kept were counted as a preset's heap) */
    HostHeapUncounted host;
    std::lock_guard<std::mutex> guard(logLock);
    logLines.push_back(message);
    if (logLines.size() > 5000) {
        logLines.pop_front();
    }
}

void host_log(uint8_t level, const char *message)
{
    static const char *const names[] = { "error", "warning", "info", "trace", "lua" };
    uint32_t ms = millis();
    if (HostLogSink sink = logSink) {
        sink(firmwareLogLevel(level, message), message);
    } else {
        fprintf(stderr,
                "%6u.%03u %-7s %s\n",
                (unsigned)(ms / 1000),
                (unsigned)(ms % 1000),
                level < 5 ? names[level] : "?",
                message);
    }
    keepLine(message);
}

void hostLogHost(const char *message)
{
    /* the host's own errors: an error for the sink as they are */
    if (HostLogSink sink = logSink) {
        sink(0, message);
        keepLine(message);
        return;
    }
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

/* --- Lua's own writes (hostcompat.h): a line at a time into the log --- */

static std::mutex luaLineLock;
static std::string luaLine;

extern "C" void host_lua_write(const char *text, unsigned long length)
{
    HostHeapUncounted host;
    std::string done;
    {
        std::lock_guard<std::mutex> guard(luaLineLock);
        for (unsigned long i = 0; i < length; i++) {
            if (text[i] == '\n') {
                done += (done.empty() ? "" : "\n") + luaLine;
                luaLine.clear();
            } else {
                luaLine += text[i];
            }
        }
    }
    size_t start = 0;
    while (!done.empty() && start <= done.size()) {
        size_t end = done.find('\n', start);
        if (end == std::string::npos) {
            end = done.size();
        }
        const std::string line = "lua: " + done.substr(start, end - start);
        /* Lua's own writes are Lua's, as its print() is (LOG_LUA) */
        if (HostLogSink sink = logSink) {
            sink(4, line.c_str());
        } else {
            fprintf(stderr, "%s\n", line.c_str());
        }
        start = end + 1;
    }
}

extern "C" void host_lua_writef(const char *format, const char *argument)
{
    char text[512];
    snprintf(text, sizeof text, format, argument);
    host_lua_write(text, strlen(text));
}
