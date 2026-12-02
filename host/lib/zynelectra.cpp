/*
 * zynelectra.cpp - the C API of libzynelectra.so (include/zynelectra.h) on
 * the core (host/core/runtime.h), L1: one source.
 *
 * Threads:
 *   - the firmware thread (runtimeRunFirmware): the firmware, and the
 *     commands the calls queue, run between two main loop passes
 *     (RuntimeHooks::betweenPasses, never from inside delay()). A command
 *     either finishes at once or keeps a poll that runs at every pass until
 *     it does (a load: until the preset has run its onReady; a state
 *     restore). The caller waits on the command's condition variable, at
 *     most timeout_ms; a command whose caller stopped waiting still runs,
 *     its answer is dropped (commands are shared_ptrs).
 *   - the JACK client's threads (host/linux/jackmidi.cpp), as in M3.
 *   - the callers: any thread. They never touch the firmware's state; they
 *     read the rings and the lane table, which have their own locks (the
 *     firmware thread holds them only to copy an entry in or out; the JACK
 *     process thread never takes them).
 * Events: the firmware's 7E 60-7E 63 on its control port (CTRL), which the
 * runtime subscribes to at the boot (hostSurfaceSubscribe), are taken from
 * what the firmware sends (a MIDI output tap) into the value and view
 * rings; they also go out of the JACK client's CTRL out, as on the unit.
 */
#include "zynelectra.h"

#include "hostapi.h"
#include "load.h"
#include "midi.h"
#include "runtime.h"
#include "state.h"
#ifdef HOST_WITH_JACK
#include "jackmidi.h"
#endif

#include <atomic>
#include <condition_variable>
#include <ctype.h>
#include <deque>
#include <dlfcn.h>
#include <errno.h>
#include <functional>
#include <math.h>
#include <memory>
#include <mutex>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

#ifndef ZE_BUILD_DESCRIPTION
#define ZE_BUILD_DESCRIPTION "unknown"
#endif

#define ZE_EXPORT extern "C" __attribute__((visibility("default")))

namespace
{

/* --- errors --- */

thread_local std::string lastError;

int fail(int code, const std::string &message)
{
    lastError = message;
    return code;
}

uint64_t monotonicMillis(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* --- the rings: fixed size, the oldest entry dropped when full (the
 * overflow flag is set) --- */

template <typename T, size_t N> class EventRing
{
public:
    void push(const T &entry)
    {
        std::lock_guard<std::mutex> guard(lock);
        if (count == N) {
            head = (head + 1) % N;
            count--;
            overflow = true;
            overflows++;
        }
        entries[(head + count) % N] = entry;
        count++;
    }

    int read(T *out, int max, int *overflowed)
    {
        std::lock_guard<std::mutex> guard(lock);
        int n = 0;
        while (n < max && count > 0) {
            out[n++] = entries[head];
            head = (head + 1) % N;
            count--;
        }
        if (overflowed) {
            *overflowed = overflow ? 1 : 0;
            overflow = false;
        }
        return n;
    }

    void figures(size_t *queued, uint64_t *lost)
    {
        std::lock_guard<std::mutex> guard(lock);
        *queued = count;
        *lost = overflows;
    }

private:
    std::mutex lock;
    T entries[N];
    size_t head = 0;
    size_t count = 0;
    bool overflow = false;
    uint64_t overflows = 0;
};

void copyText(char *to, size_t size, const char *from)
{
    snprintf(to, size, "%s", from ? from : "");
}

/* --- commands --- */

const int pending = 1;

struct Command {
    /* firmware thread: ZE_OK, an error, or pending (then poll runs at every
     * pass until it answers otherwise) */
    std::function<int(Command &)> start;
    std::function<int(Command &)> poll;
    /* firmware thread, once, with the answer (the busy flag released) */
    std::function<void(int)> done;

    std::mutex lock;
    std::condition_variable answered;
    bool finished = false;
    int result = ZE_OK;
    std::string error;
    std::string output;

    /* what the poll keeps */
    unsigned loadsBefore = 0;
    uint64_t startedMs = 0;
    int slot = 0;

    int failWith(int code, const std::string &message)
    {
        error = message;
        return code;
    }

    void finish(int code)
    {
        if (done) {
            done(code);
        }
        {
            std::lock_guard<std::mutex> guard(lock);
            finished = true;
            result = code;
        }
        answered.notify_all();
    }
};
typedef std::shared_ptr<Command> CommandPtr;

struct LaneEntry {
    bool used = false;
    uint8_t bank = 0, bankSlot = 0;
    char name[64] = "";
    float latest = 0;
    bool fresh = false;
    float min = 0, max = 0;
    uint64_t samples = 0;
    float published = 0;
    uint64_t seq = 0;
    uint64_t readSeq = 0;
};
const int maxLanes = 64;

struct Source {
    bool loaded = false;
    int slot = -1;
    std::string jackname;
    int jackOut = 0;
};

} // namespace

struct ze_runtime {
    std::string dir, card, eeprom;
    int transport = ZE_TRANSPORT_JACK;
    int laneRate = 200;
    int clockPort = ZE_PORT_DIN1;
    bool logTrace = false;
    uint64_t createdMs = 0;

    std::thread firmware;
    std::atomic<bool> booted{ false };
    std::atomic<bool> dead{ false };
    std::atomic<bool> threadEnded{ false };
    std::mutex bootLock;
    std::condition_variable bootChanged;

    /* the commands queued, and the ones polled (firmware thread's) */
    std::mutex queueLock;
    std::deque<CommandPtr> queue;
    std::vector<CommandPtr> polled;

    /* a load, an unload or a state restore under way */
    std::atomic<bool> busy{ false };

    std::mutex sourceLock;
    Source source;

    EventRing<ze_value_event, 1024> values;
    EventRing<ze_view_event, 256> view;
    EventRing<ze_log_line, 256> log;

    std::mutex lanesLock;
    LaneEntry lanes[maxLanes];
    bool lanesOverflow = false;
    uint64_t lanesOverflows = 0;

    /* the firmware thread's */
    bool subscribed = false;
    uint64_t nextLaneFlushUs = 0;
    uint64_t nextHashMs = 0;
    uint32_t structureHash = 0;
    int lastViewPage = -1;
    std::atomic<int> foregroundSlot{ 0 }; /* 1-72, 0: none */
};

namespace
{

std::atomic<ze_runtime *> current{ nullptr };
std::atomic<bool> everCreated{ false };

uint64_t monotonicMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* --- the log ring (the host's log sink: any thread) --- */

void logSink(int level, const char *text)
{
    ze_runtime *rt = current;
    if (!rt || (level == ZE_LOG_TRACE && !rt->logTrace)) {
        return;
    }
    ze_log_line line;
    line.level = level;
    line.time_ms = (uint32_t)(monotonicMillis() - rt->createdMs);
    copyText(line.text, sizeof line.text, text);
    rt->log.push(line);
}

/* after ze_destroy: nowhere (never stderr) */
void dropLog(int, const char *)
{
}

/* --- the lanes (a tap of the runtime's: firmware thread) --- */

void pipeTap(uint8_t bank, uint8_t bankSlot, const char *name, float value, uint32_t)
{
    ze_runtime *rt = current;
    if (!rt) {
        return;
    }
    std::lock_guard<std::mutex> guard(rt->lanesLock);
    LaneEntry *free = nullptr;
    for (LaneEntry &lane : rt->lanes) {
        if (lane.used && lane.bank == bank && lane.bankSlot == bankSlot
            && strncmp(lane.name, name, sizeof lane.name - 1) == 0) {
            lane.latest = value;
            lane.fresh = true;
            lane.min = value < lane.min ? value : lane.min;
            lane.max = value > lane.max ? value : lane.max;
            lane.samples++;
            return;
        }
        if (!lane.used && !free) {
            free = &lane;
        }
    }
    if (!free) {
        if (!rt->lanesOverflow) {
            rt->lanesOverflows++;
        }
        rt->lanesOverflow = true;
        return;
    }
    *free = LaneEntry();
    free->used = true;
    free->bank = bank;
    free->bankSlot = bankSlot;
    copyText(free->name, sizeof free->name, name);
    free->latest = free->min = free->max = value;
    free->fresh = true;
    free->samples = 1;
}

/* the fresh samples published, at most laneRate times a second */
void flushLanes(ze_runtime *rt)
{
    const uint64_t now = monotonicMicros();
    if (now < rt->nextLaneFlushUs) {
        return;
    }
    const uint64_t period = 1000000 / (uint64_t)rt->laneRate;
    rt->nextLaneFlushUs =
        rt->nextLaneFlushUs + period > now ? rt->nextLaneFlushUs + period : now + period;
    std::lock_guard<std::mutex> guard(rt->lanesLock);
    for (LaneEntry &lane : rt->lanes) {
        if (lane.used && lane.fresh) {
            lane.fresh = false;
            lane.published = lane.latest;
            lane.seq++;
        }
    }
}

/* --- the events: what the firmware sends on its control port (a MIDI
 * output tap: firmware thread, also from the output timer inside a
 * repaint, so nothing of the firmware's is touched here) --- */

/* the raw value after "key": in a flat JSON object, or "" */
std::string jsonRaw(const std::string &json, const char *key)
{
    std::string needle = std::string("\"") + key + "\":";
    size_t at = json.find(needle);
    if (at == std::string::npos) {
        return "";
    }
    at += needle.size();
    if (at < json.size() && json[at] == '"') {
        size_t end = at + 1;
        while (end < json.size() && json[end] != '"') {
            end += json[end] == '\\' ? 2 : 1;
        }
        return json.substr(at, end + 1 - at);
    }
    size_t end = json.find_first_of(",}", at);
    return json.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

std::string jsonUnquote(const std::string &raw)
{
    if (raw.size() < 2 || raw[0] != '"') {
        return "";
    }
    std::string out;
    for (size_t i = 1; i + 1 < raw.size(); i++) {
        char c = raw[i];
        if (c == '\\' && i + 2 < raw.size()) {
            char e = raw[++i];
            if (e == 'n') {
                out += '\n';
            } else if (e == 't') {
                out += '\t';
            } else if (e == 'u' && i + 4 < raw.size()) {
                unsigned code = (unsigned)strtoul(raw.substr(i + 1, 4).c_str(), nullptr, 16);
                out += code < 0x80 ? (char)code : '?';
                i += 4;
            } else {
                out += e;
            }
        } else {
            out += c;
        }
    }
    return out;
}

int originOf(const std::string &name)
{
    if (name == "midi") {
        return ZE_ORIGIN_MIDI;
    }
    if (name == "lua") {
        return ZE_ORIGIN_LUA;
    }
    if (name == "modulation") {
        return ZE_ORIGIN_MODULATION;
    }
    if (name == "file") {
        return ZE_ORIGIN_FILE;
    }
    return ZE_ORIGIN_INTERNAL;
}

void pushView(ze_runtime *rt, int kind, int page, int arg)
{
    ze_view_event event;
    event.slot = rt->foregroundSlot - 1;
    event.kind = kind;
    event.page = page;
    event.arg = arg;
    rt->view.push(event);
}

void outputTap(int port, int cable, const uint8_t *message, size_t length)
{
    ze_runtime *rt = current;
    if (!rt || port != 2 || length < 8 || message[0] != 0xF0 || message[1] != 0x00
        || message[2] != 0x21 || message[3] != 0x45 || message[4] != 0x7E
        || message[length - 1] != 0xF7) {
        return;
    }
    const uint8_t kind = message[5];
    if (kind == 0x63) {
        std::string json((const char *)message + 6, length - 7);
        ze_value_event event = {};
        event.slot = rt->foregroundSlot - 1;
        event.control = atoi(jsonRaw(json, "controlId").c_str());
        event.value = atof(jsonRaw(json, "value").c_str());
        std::string midi = jsonRaw(json, "midiValue");
        event.midi_value = (midi.empty() || midi == "null") ? -1 : atoi(midi.c_str());
        event.origin = originOf(jsonUnquote(jsonRaw(json, "origin")));
        copyText(event.value_id, sizeof event.value_id,
                 jsonUnquote(jsonRaw(json, "valueId")).c_str());
        copyText(event.text, sizeof event.text, jsonUnquote(jsonRaw(json, "text")).c_str());
        rt->values.push(event);
    } else if (kind == 0x62) {
        const int page = message[6];
        if (page != rt->lastViewPage) {
            if (rt->lastViewPage >= 0) {
                pushView(rt, ZE_VIEW_PAGE_SWITCHED, page, 0);
            }
            rt->lastViewPage = page;
        }
        pushView(rt, ZE_VIEW_CHANGED, page, 0);
    } else if (kind == 0x60) {
        pushView(rt, ZE_VIEW_ROW_CHANGED, rt->lastViewPage > 0 ? rt->lastViewPage : 0,
                 message[6]);
    } else if (kind == 0x61 && length >= 9) {
        pushView(rt, ZE_VIEW_SELECTION, rt->lastViewPage > 0 ? rt->lastViewPage : 0,
                 message[6] | (message[7] << 7));
    }
    (void)cable;
}

/* --- the firmware thread's hooks --- */

void failAll(ze_runtime *rt, int code, const char *message)
{
    std::deque<CommandPtr> queued;
    std::vector<CommandPtr> polled;
    {
        std::lock_guard<std::mutex> guard(rt->queueLock);
        queued.swap(rt->queue);
        polled.swap(rt->polled);
    }
    for (CommandPtr &command : queued) {
        command->error = message;
        command->finish(code);
    }
    for (CommandPtr &command : polled) {
        command->error = message;
        command->finish(code);
    }
}

void betweenPasses(void)
{
    ze_runtime *rt = current;
    if (!rt) {
        return;
    }
    if (!rt->subscribed) {
        rt->subscribed = hostSurfaceSubscribe();
    }
    rt->foregroundSlot = hostForegroundSlot();

    /* the commands under way, then the new ones */
    std::vector<CommandPtr> polled;
    {
        std::lock_guard<std::mutex> guard(rt->queueLock);
        polled.swap(rt->polled);
    }
    std::vector<CommandPtr> still;
    for (CommandPtr &command : polled) {
        int result = command->poll ? command->poll(*command) : ZE_OK;
        if (result == pending) {
            still.push_back(command);
        } else {
            command->finish(result);
        }
    }
    std::deque<CommandPtr> queued;
    {
        std::lock_guard<std::mutex> guard(rt->queueLock);
        queued.swap(rt->queue);
    }
    for (CommandPtr &command : queued) {
        int result = command->start(*command);
        if (result == pending) {
            still.push_back(command);
        } else {
            command->finish(result);
        }
    }
    if (!still.empty()) {
        std::lock_guard<std::mutex> guard(rt->queueLock);
        rt->polled.insert(rt->polled.end(), still.begin(), still.end());
    }

    flushLanes(rt);

    /* the controls' structure, ten times a second: "controls changed" */
    const uint64_t now = monotonicMillis();
    if (now >= rt->nextHashMs) {
        rt->nextHashMs = now + 100;
        const uint32_t hash = hostStructureHash();
        if (hash != rt->structureHash) {
            rt->structureHash = hash;
            pushView(rt, ZE_VIEW_CONTROLS_CHANGED, 0, 0);
        }
    }
}

void onReady(void)
{
    ze_runtime *rt = current;
    if (!rt) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(rt->bootLock);
        rt->booted = true;
    }
    rt->bootChanged.notify_all();
}

/* a reset of the MCU (the firmware asked for one): the library must not
 * exec its host process; the firmware thread parks until the process ends */
void onRestart(void)
{
    ze_runtime *rt = current;
    hostLogf("host: the firmware asked for a reset: the runtime stops (ZE_EDEAD)");
    if (rt) {
        rt->dead = true;
        failAll(rt, ZE_EDEAD, "the firmware asked for a reset: the runtime has stopped");
        rt->bootChanged.notify_all();
    }
    for (;;) {
        pause();
    }
}

void firmwareThread(ze_runtime *rt)
{
    RuntimeHooks hooks;
    hooks.betweenPasses = betweenPasses;
    hooks.ready = onReady;
    runtimeRunFirmware(hooks);
    rt->threadEnded = true;
    rt->bootChanged.notify_all();
}

/* --- calls --- */

int submit(ze_runtime *rt, const CommandPtr &command, int timeoutMs)
{
    if (rt->dead || quitRequested) {
        if (command->done) {
            command->done(ZE_EDEAD);
        }
        return fail(ZE_EDEAD, "the runtime has stopped");
    }
    {
        std::lock_guard<std::mutex> guard(rt->queueLock);
        rt->queue.push_back(command);
    }
    if (timeoutMs == 0) {
        return ZE_OK;
    }
    std::unique_lock<std::mutex> guard(command->lock);
    auto answered = [&] { return command->finished; };
    if (timeoutMs < 0) {
        command->answered.wait(guard, answered);
    } else if (!command->answered.wait_for(guard, std::chrono::milliseconds(timeoutMs),
                                           answered)) {
        return fail(ZE_ETIMEDOUT, "no answer within " + std::to_string(timeoutMs) + " ms");
    }
    if (command->result < 0) {
        lastError = command->error.empty() ? "failed" : command->error;
    }
    return command->result;
}

CommandPtr command(std::function<int(Command &)> start)
{
    CommandPtr c = std::make_shared<Command>();
    c->start = std::move(start);
    return c;
}

int checkRuntime(ze_runtime *rt)
{
    if (!rt || rt != current.load()) {
        return fail(ZE_EINVAL, "no runtime");
    }
    if (rt->dead) {
        return fail(ZE_EDEAD, "the runtime has stopped");
    }
    return ZE_OK;
}

int checkSource(ze_runtime *rt, int slot)
{
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (slot < 0 || slot > 71) {
        return fail(ZE_EINVAL, "slots are 0-71");
    }
    std::lock_guard<std::mutex> guard(rt->sourceLock);
    if (!rt->source.loaded || rt->source.slot != slot) {
        return fail(ZE_ENOSOURCE, "no source in slot " + std::to_string(slot));
    }
    return ZE_OK;
}

char *duplicate(const std::string &text)
{
    char *copy = (char *)malloc(text.size() + 1);
    if (copy) {
        memcpy(copy, text.c_str(), text.size() + 1);
    }
    return copy;
}

/* a call that hands back data: waits (timeout 0 is refused), the output in
 * *json */
int withOutput(ze_runtime *rt, const CommandPtr &c, char **json, int timeoutMs)
{
    if (!json) {
        return fail(ZE_EINVAL, "no place for the result");
    }
    *json = nullptr;
    if (timeoutMs == 0) {
        return fail(ZE_EINVAL, "a call that hands back data waits: timeout_ms 0 is refused");
    }
    int result = submit(rt, c, timeoutMs);
    if (result != ZE_OK) {
        return result;
    }
    std::lock_guard<std::mutex> guard(c->lock);
    *json = duplicate(c->output);
    return *json ? ZE_OK : fail(ZE_ENOMEM, "out of memory");
}

std::string slotFileStem(int slot)
{
    char name[32];
    snprintf(name, sizeof name, "ctrlv2/p%03d", slot);
    return name;
}

#ifdef HOST_WITH_JACK
/* firmware thread: the source's JACK client as asked (none for an empty
 * name); "" when done, or what went wrong */
std::string setJackClient(ze_runtime *rt, const std::string &jackname, int jackOut, bool force)
{
    const JackMidiStats running = jackMidiStats();
    if (!force && running.running == !jackname.empty() && jackMidiClientName() == jackname) {
        /* the same client; jack_out may differ */
        std::lock_guard<std::mutex> guard(rt->sourceLock);
        if (rt->source.jackOut == jackOut || jackname.empty()) {
            return "";
        }
    }
    if (running.running) {
        jackMidiStop();
        midiJack = false;
        hostSetTransportClock(0, rt->clockPort);
    }
    if (jackname.empty()) {
        return "";
    }
    JackMidiOptions options;
    options.clientName = jackname;
    options.transport = rt->transport == ZE_TRANSPORT_JACK;
    options.clockPort = rt->clockPort;
    options.mainOut = jackOut;
    if (!jackMidiStart(options)) {
        return "the JACK client \"" + jackname
               + "\" could not be made (no JACK server, or the name is taken; see the log)";
    }
    midiJack = true;
    return "";
}
#endif

std::string toolsDirectory(const char *asked)
{
    if (asked && asked[0]) {
        return asked;
    }
    if (const char *tools = getenv("ELECTRA_TOOLS")) {
        return tools;
    }
    Dl_info info;
    if (dladdr((void *)&ze_api_version, &info) && info.dli_fname) {
        std::string dir(info.dli_fname);
        size_t slash = dir.rfind('/');
        dir = slash == std::string::npos ? "." : dir.substr(0, slash);
        std::string beside = dir + "/../tools";
        struct stat st;
        if (stat((beside + "/load_preset.py").c_str(), &st) == 0) {
            return beside;
        }
    }
    return "/usr/share/electra-one/tools";
}

} // namespace

/* ------------------------------------------------------------------------ */

ZE_EXPORT void ze_options_init(ze_options *options)
{
    if (!options) {
        return;
    }
    memset(options, 0, sizeof *options);
    options->struct_size = sizeof *options;
    options->transport = ZE_TRANSPORT_JACK;
    options->lane_rate = 200;
    options->model = "mk2";
    options->clock_port = ZE_PORT_DIN1;
    options->timeout_ms = 30000;
}

ZE_EXPORT int ze_api_version(void)
{
    return ZE_API_VERSION;
}

ZE_EXPORT const char *ze_version(void)
{
    return "0.1.0 (" ZE_BUILD_DESCRIPTION ")";
}

ZE_EXPORT int ze_last_error(ze_runtime *, char *buf, int len)
{
    if (buf && len > 0) {
        snprintf(buf, (size_t)len, "%s", lastError.c_str());
    }
    return (int)lastError.size();
}

ZE_EXPORT void ze_free(void *p)
{
    free(p);
}

ZE_EXPORT ze_runtime *ze_create(const ze_options *given)
{
    ze_options options;
    ze_options_init(&options);
    if (!given || given->struct_size < (int)(offsetof(ze_options, dir) + sizeof(char *)) || !given->dir || !given->dir[0]) {
        fail(ZE_EINVAL, "ze_create needs options with struct_size and dir");
        return nullptr;
    }
    memcpy(&options, given,
           (size_t)given->struct_size < sizeof options ? (size_t)given->struct_size
                                                       : sizeof options);
    if (options.transport < ZE_TRANSPORT_INTERNAL || options.transport > ZE_TRANSPORT_MIDI) {
        fail(ZE_EINVAL, "transport: ZE_TRANSPORT_INTERNAL, _JACK or _MIDI");
        return nullptr;
    }
    if (options.lane_rate == 0) {
        options.lane_rate = 200;
    }
    if (options.lane_rate < 1 || options.lane_rate > 2000) {
        fail(ZE_EINVAL, "lane_rate: 1-2000");
        return nullptr;
    }
    if (options.clock_port < 0 || options.clock_port > 4) {
        fail(ZE_EINVAL, "clock_port: ZE_PORT_PORT1 .. ZE_PORT_DIN2");
        return nullptr;
    }
    int model = 2;
    if (options.model && strcmp(options.model, "mk1") == 0) {
        model = 1;
    } else if (options.model && options.model[0] && strcmp(options.model, "mk2") != 0) {
        fail(ZE_EINVAL, "model: mk1 or mk2");
        return nullptr;
    }
    if (options.timeout_ms == 0) {
        options.timeout_ms = 30000;
    }
    bool never = false;
    if (!everCreated.compare_exchange_strong(never, true)) {
        fail(ZE_EBUSY, "one runtime per process, created once (the firmware is global state)");
        return nullptr;
    }

    ze_runtime *rt = new ze_runtime;
    rt->dir = options.dir;
    while (rt->dir.size() > 1 && rt->dir.back() == '/') {
        rt->dir.pop_back();
    }
    if (mkdir(rt->dir.c_str(), 0755) != 0 && errno != EEXIST) {
        fail(ZE_EIO, rt->dir + ": " + strerror(errno));
        delete rt;
        return nullptr;
    }
    rt->card = rt->dir + "/card";
    rt->eeprom = rt->card + ".eeprom";
    rt->transport = options.transport;
    rt->laneRate = options.lane_rate;
    rt->clockPort = options.clock_port;
    rt->logTrace = options.log_trace != 0;
    rt->createdMs = monotonicMillis();

    current = rt;
    hostSetLogSink(logSink);
    runToolSetDirectory(toolsDirectory(options.tools_dir));
    hostCardSetRoot(rt->card.c_str());
    hostEepromSetFile(rt->eeprom.c_str());
    hostSetRamModel(HostRamModel::Unlimited);
    hostSetControllerModel(model);
    hostSetRestartHandler(onRestart);
    midiDropClockIn = options.transport != ZE_TRANSPORT_MIDI;
    hostMidiStart();
    midiAddOutputTap(outputTap);
    runtimeAddPipeTap(pipeTap);
    hostLogf("host: zynelectra %s: card %s, eeprom %s", ze_version(), rt->card.c_str(),
             rt->eeprom.c_str());

    rt->firmware = std::thread(firmwareThread, rt);

    std::unique_lock<std::mutex> guard(rt->bootLock);
    bool up = rt->bootChanged.wait_for(guard, std::chrono::milliseconds(options.timeout_ms > 0
                                                                            ? options.timeout_ms
                                                                            : 1 << 30),
                                       [&] { return rt->booted || rt->dead || rt->threadEnded; });
    guard.unlock();
    if (!up || !rt->booted) {
        fail(rt->dead ? ZE_EDEAD : ZE_ETIMEDOUT,
             rt->dead ? "the firmware asked for a reset during the boot"
                      : "the firmware did not boot within " + std::to_string(options.timeout_ms)
                            + " ms");
        quitRequested = true;
        if (rt->dead) {
            rt->firmware.detach();
        } else {
            rt->firmware.join();
        }
        hostSetLogSink(dropLog);
        current = nullptr;
        delete rt;
        return nullptr;
    }
    return rt;
}

ZE_EXPORT void ze_destroy(ze_runtime *rt)
{
    if (!rt || rt != current.load()) {
        return;
    }
#ifdef HOST_WITH_JACK
    /* the JACK client first, on the firmware thread (its sink sends to it) */
    if (!rt->dead) {
        CommandPtr c = command([rt](Command &) {
            setJackClient(rt, "", 0, true);
            return ZE_OK;
        });
        submit(rt, c, 5000);
    }
#endif
    quitRequested = true;
    if (rt->dead) {
        rt->firmware.detach();
    } else {
        rt->firmware.join();
    }
#ifdef HOST_WITH_JACK
    if (!rt->dead) {
        jackMidiStop();
    }
#endif
    failAll(rt, ZE_EDEAD, "the runtime has been destroyed");
    hostSetLogSink(dropLog);
    current = nullptr;
    /* a parked firmware thread (a reset) may still read it: kept */
    if (!rt->dead) {
        delete rt;
    }
}

/* --- sources --- */

ZE_EXPORT int ze_source_load(ze_runtime *rt, int slot, const char *epr_path,
                             const char *lua_path, const char *jackname, int jack_out,
                             int timeout_ms)
{
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (slot < 0 || slot > 71 || !epr_path || !epr_path[0]) {
        return fail(ZE_EINVAL, "ze_source_load: slot 0-71 and a preset");
    }
    if (jack_out < ZE_JACK_OUT_MERGE || jack_out > ZE_PORT_DIN2) {
        return fail(ZE_EINVAL, "jack_out: ZE_PORT_* or ZE_JACK_OUT_MERGE");
    }
#ifndef HOST_WITH_JACK
    if (jackname && jackname[0]) {
        return fail(ZE_EJACK, "built without JACK");
    }
#endif
    bool idle = false;
    if (!rt->busy.compare_exchange_strong(idle, true)) {
        return fail(ZE_EBUSY, "a load, an unload or a state restore is under way");
    }
    {
        std::lock_guard<std::mutex> guard(rt->sourceLock);
        if (rt->source.loaded && rt->source.slot != slot) {
            rt->busy = false;
            return fail(ZE_EBUSY, "one source at a time in this version (L1): slot "
                                      + std::to_string(rt->source.slot) + " has it");
        }
    }
    /* the files into the card, checked (tools/load_preset.py), here on the
     * caller's thread: the firmware reads them at the switch below */
    std::string problemText =
        loadPreset(epr_path, slot + 1, lua_path ? lua_path : "", rt->card, "");
    if (!problemText.empty()) {
        rt->busy = false;
        return fail(ZE_EIO, problemText);
    }
    const std::string name = jackname ? jackname : "";
    CommandPtr c = command([rt, slot, name, jack_out](Command &self) {
#ifdef HOST_WITH_JACK
        std::string jack = setJackClient(rt, name, jack_out, false);
        if (!jack.empty()) {
            return self.failWith(ZE_EJACK, jack);
        }
#endif
        {
            std::lock_guard<std::mutex> guard(rt->sourceLock);
            rt->source.jackname = name;
            rt->source.jackOut = jack_out;
        }
        hostSlotReplaced(slot + 1);
        self.slot = slot + 1;
        self.loadsBefore = hostPresetLoads(slot + 1);
        self.startedMs = monotonicMillis();
        if (!hostSwitchPreset(slot + 1)) {
            return self.failWith(ZE_EIO, "the firmware cannot switch presets yet");
        }
        return pending;
    });
    c->poll = [rt](Command &self) {
        int foreground = 0;
        const bool settled = hostPresetsSettled(&foreground);
        const unsigned loads = hostPresetLoads(self.slot);
        const uint64_t elapsed = monotonicMillis() - self.startedMs;
        if (settled && foreground == self.slot && loads != self.loadsBefore) {
            std::lock_guard<std::mutex> guard(rt->sourceLock);
            rt->source.loaded = true;
            rt->source.slot = self.slot - 1;
            return ZE_OK;
        }
        if ((settled && loads == self.loadsBefore && elapsed > 5000) || elapsed > 60000) {
            return self.failWith(ZE_EIO, "the preset did not load (see the log)");
        }
        return pending;
    };
    c->done = [rt](int) { rt->busy = false; };
    return submit(rt, c, timeout_ms);
}

ZE_EXPORT int ze_source_unload(ze_runtime *rt, int slot, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    bool idle = false;
    if (!rt->busy.compare_exchange_strong(idle, true)) {
        return fail(ZE_EBUSY, "a load, an unload or a state restore is under way");
    }
    CommandPtr c = command([rt, slot](Command &self) {
#ifdef HOST_WITH_JACK
        setJackClient(rt, "", 0, true);
#endif
        {
            std::lock_guard<std::mutex> guard(rt->sourceLock);
            rt->source = Source();
        }
        const std::string stem = rt->card + "/" + slotFileStem(slot);
        for (const char *extension : { ".epr", ".lua", ".json", ".prf" }) {
            unlink((stem + extension).c_str());
        }
        hostRequestMapRestore(slot + 1, "");
        hostSlotReplaced(slot + 1);
        self.slot = slot + 1;
        self.startedMs = monotonicMillis();
        if (!hostSwitchPreset(slot + 1)) {
            return self.failWith(ZE_EIO, "the firmware cannot switch presets yet");
        }
        return pending;
    });
    c->poll = [](Command &self) {
        int foreground = 0;
        const bool settled = hostPresetsSettled(&foreground);
        const uint64_t elapsed = monotonicMillis() - self.startedMs;
        if (settled && foreground != self.slot && elapsed > 50) {
            return ZE_OK;
        }
        if (elapsed > 30000) {
            return self.failWith(ZE_EIO, "the slot did not empty (see the log)");
        }
        return pending;
    };
    c->done = [rt](int) { rt->busy = false; };
    return submit(rt, c, timeout_ms);
}

ZE_EXPORT int ze_source_foreground(ze_runtime *rt, int slot, int timeout_ms)
{
    (void)timeout_ms;
    return checkSource(rt, slot);
}

/* --- page views and input --- */

ZE_EXPORT int ze_page_view(ze_runtime *rt, int slot, int page, char **json, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (page < 0 || page > 255) {
        return fail(ZE_EINVAL, "page: 0 (the current one) or 1-255");
    }
    CommandPtr c = command([page](Command &self) {
        std::string view;
        if (!hostPageView(page, &view)) {
            return self.failWith(ZE_EREFUSED, page ? "no page " + std::to_string(page)
                                                   : std::string("no preset on screen"));
        }
        std::lock_guard<std::mutex> guard(self.lock);
        self.output = view;
        return ZE_OK;
    });
    return withOutput(rt, c, json, timeout_ms);
}

ZE_EXPORT int ze_pages(ze_runtime *rt, int slot, char **json, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    CommandPtr c = command([](Command &self) {
        std::string pages;
        if (!hostPages(&pages)) {
            return self.failWith(ZE_EREFUSED, "no preset on screen");
        }
        std::lock_guard<std::mutex> guard(self.lock);
        self.output = pages;
        return ZE_OK;
    });
    return withOutput(rt, c, json, timeout_ms);
}

static int valueChange(ze_runtime *rt, int slot, int control, const char *value_id, int kind,
                       int amount, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control <= 0 || control >= 0x4000) {
        return fail(ZE_EINVAL, "control ids are 1-16383");
    }
    const std::string valueId = value_id ? value_id : "";
    CommandPtr c = command([control, valueId, kind, amount](Command &self) {
        if (!hostSurfaceSetValue(control, valueId.empty() ? nullptr : valueId.c_str(), kind,
                                 amount)) {
            const std::string what = "control " + std::to_string(control)
                                     + (valueId.empty() ? "" : " value " + valueId);
            hostLogf("host: zynelectra: %s refused", what.c_str());
            return self.failWith(ZE_EREFUSED,
                                 what + ": no such control or value, or the change means "
                                        "nothing to it");
        }
        return ZE_OK;
    });
    return submit(rt, c, timeout_ms);
}

ZE_EXPORT int ze_set_value(ze_runtime *rt, int slot, int control, const char *value_id,
                           double display_value, int timeout_ms)
{
    if (!isfinite(display_value) || fabs(display_value) > 2e9) {
        return fail(ZE_EINVAL, "display_value out of range");
    }
    return valueChange(rt, slot, control, value_id, 0, (int)lround(display_value), timeout_ms);
}

ZE_EXPORT int ze_step_value(ze_runtime *rt, int slot, int control, const char *value_id,
                            int steps, int timeout_ms)
{
    return valueChange(rt, slot, control, value_id, 1, steps, timeout_ms);
}

ZE_EXPORT int ze_reset_value(ze_runtime *rt, int slot, int control, const char *value_id,
                             int timeout_ms)
{
    return valueChange(rt, slot, control, value_id, 2, 0, timeout_ms);
}

ZE_EXPORT int ze_turn_pot(ze_runtime *rt, int slot, int pot, int delta, int flags,
                          int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (pot < 1 || pot > 12 || delta < -8192 || delta > 8191 || (flags & ~3)) {
        return fail(ZE_EINVAL, "pot 1-12, delta -8192..8191, flags ZE_POT_*");
    }
    CommandPtr c = command([pot, delta, flags](Command &self) {
        if (!hostSurfaceTurnPot(pot - 1, delta, flags & ZE_POT_FINE, flags & ZE_POT_WITH_TOUCH)) {
            return self.failWith(ZE_EREFUSED, "the turn was refused");
        }
        return ZE_OK;
    });
    return submit(rt, c, timeout_ms);
}

ZE_EXPORT int ze_touch_pot(ze_runtime *rt, int slot, int pot, int on, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (pot < 1 || pot > 12) {
        return fail(ZE_EINVAL, "pot 1-12");
    }
    CommandPtr c = command([pot, on](Command &self) {
        if (!hostSurfaceTouchPot(pot - 1, on != 0)) {
            return self.failWith(ZE_EREFUSED, "the touch was refused");
        }
        return ZE_OK;
    });
    return submit(rt, c, timeout_ms);
}

ZE_EXPORT int ze_set_active_value(ze_runtime *rt, int slot, int control, const char *value_id,
                                  int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control <= 0 || control >= 0x4000 || !value_id || !value_id[0]) {
        return fail(ZE_EINVAL, "control 1-16383 and a value id");
    }
    const std::string valueId = value_id;
    CommandPtr c = command([control, valueId](Command &self) {
        if (!hostSurfaceSetActiveValue(control, valueId.c_str())) {
            return self.failWith(ZE_EREFUSED, "control " + std::to_string(control) + " value "
                                                  + valueId
                                                  + ": not one of the current page's handles");
        }
        return ZE_OK;
    });
    return submit(rt, c, timeout_ms);
}

ZE_EXPORT int ze_step_active_value(ze_runtime *rt, int slot, int control, int direction,
                                   int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control <= 0 || control >= 0x4000 || direction == 0) {
        return fail(ZE_EINVAL, "control 1-16383 and a direction");
    }
    CommandPtr c = command([control, direction](Command &self) {
        if (!hostSurfaceStepActiveValue(control, direction)) {
            return self.failWith(ZE_EREFUSED, "control " + std::to_string(control)
                                                  + ": not a multi-value control of the "
                                                    "current page");
        }
        return ZE_OK;
    });
    return submit(rt, c, timeout_ms);
}

/* --- rings --- */

ZE_EXPORT int ze_read_values(ze_runtime *rt, ze_value_event *events, int max, int *overflow)
{
    if (!rt || rt != current.load() || (!events && max > 0) || max < 0) {
        return fail(ZE_EINVAL, "ze_read_values: a runtime and room");
    }
    return rt->values.read(events, max, overflow);
}

ZE_EXPORT int ze_read_view(ze_runtime *rt, ze_view_event *events, int max, int *overflow)
{
    if (!rt || rt != current.load() || (!events && max > 0) || max < 0) {
        return fail(ZE_EINVAL, "ze_read_view: a runtime and room");
    }
    return rt->view.read(events, max, overflow);
}

ZE_EXPORT int ze_read_log(ze_runtime *rt, ze_log_line *lines, int max, int *overflow)
{
    if (!rt || rt != current.load() || (!lines && max > 0) || max < 0) {
        return fail(ZE_EINVAL, "ze_read_log: a runtime and room");
    }
    return rt->log.read(lines, max, overflow);
}

ZE_EXPORT int ze_read_lanes(ze_runtime *rt, ze_lane_sample *lanes, int max, int *overflow)
{
    if (!rt || rt != current.load() || (!lanes && max > 0) || max < 0) {
        return fail(ZE_EINVAL, "ze_read_lanes: a runtime and room");
    }
    std::lock_guard<std::mutex> guard(rt->lanesLock);
    int n = 0;
    for (LaneEntry &lane : rt->lanes) {
        if (n >= max) {
            break;
        }
        if (!lane.used || lane.seq == lane.readSeq) {
            continue;
        }
        lane.readSeq = lane.seq;
        ze_lane_sample &out = lanes[n++];
        out.seq = lane.seq;
        out.slot = (lane.bank - 1) * 12 + (lane.bankSlot - 1);
        out.value = lane.published;
        copyText(out.name, sizeof out.name, lane.name);
    }
    if (overflow) {
        *overflow = rt->lanesOverflow ? 1 : 0;
        rt->lanesOverflow = false;
    }
    return n;
}

namespace
{

std::string jsonText(const std::string &text)
{
    std::string out = "\"";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += (char)c;
        } else if (c < 0x20) {
            char escaped[8];
            snprintf(escaped, sizeof escaped, "\\u%04x", c);
            out += escaped;
        } else {
            out += (char)c;
        }
    }
    return out + "\"";
}

std::string jsonNumber(double value)
{
    char text[32];
    snprintf(text, sizeof text, "%.9g", value);
    return text;
}

std::string unescapeName(const std::string &in)
{
    std::string out;
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == '%' && i + 2 < in.size() && isxdigit((unsigned char)in[i + 1])
            && isxdigit((unsigned char)in[i + 2])) {
            out += (char)strtoul(in.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else {
            out += in[i];
        }
    }
    return out;
}

} // namespace

ZE_EXPORT int ze_lanes(ze_runtime *rt, int slot, char **json, int timeout_ms)
{
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (slot < -1 || slot > 71) {
        return fail(ZE_EINVAL, "slot: -1 (all) or 0-71");
    }
    CommandPtr c = command([rt, slot](Command &self) {
        /* every pipe acquired ("lane BANK SLOT NAME sent N"), with what the
         * lane table has seen of it */
        const std::string lines = hostDescribeLanes();
        std::string out = "[";
        size_t start = 0;
        while (start < lines.size()) {
            size_t end = lines.find('\n', start);
            if (end == std::string::npos) {
                end = lines.size();
            }
            const std::string line = lines.substr(start, end - start);
            start = end + 1;
            unsigned bank = 0, bankSlot = 0;
            char escaped[200] = "";
            if (sscanf(line.c_str(), "lane %u %u %199s", &bank, &bankSlot, escaped) != 3
                || bank < 1 || bankSlot < 1) {
                continue;
            }
            const int laneSlot = (int)((bank - 1) * 12 + (bankSlot - 1));
            if (slot >= 0 && laneSlot != slot) {
                continue;
            }
            const std::string name = unescapeName(escaped);
            uint64_t samples = 0;
            float min = 0, max = 0;
            {
                std::lock_guard<std::mutex> guard(rt->lanesLock);
                for (const LaneEntry &lane : rt->lanes) {
                    if (lane.used && lane.bank == bank && lane.bankSlot == bankSlot
                        && name.compare(0, sizeof lane.name - 1, lane.name) == 0) {
                        samples = lane.samples;
                        min = lane.min;
                        max = lane.max;
                    }
                }
            }
            const char *range = samples == 0                 ? "unknown"
                                : (min >= 0 && max <= 1)     ? "0..1"
                                : (min >= -1 && max <= 1)    ? "-1..1"
                                                             : "raw";
            out += (out.size() > 1 ? "," : "");
            out += "{\"slot\":" + std::to_string(laneSlot) + ",\"bank\":" + std::to_string(bank)
                   + ",\"bankSlot\":" + std::to_string(bankSlot) + ",\"name\":" + jsonText(name)
                   + ",\"samples\":" + std::to_string(samples)
                   + ",\"min\":" + (samples ? jsonNumber(min) : "null")
                   + ",\"max\":" + (samples ? jsonNumber(max) : "null") + ",\"range\":\""
                   + range + "\"}";
        }
        out += "]";
        std::lock_guard<std::mutex> guard(self.lock);
        self.output = out;
        return ZE_OK;
    });
    return withOutput(rt, c, json, timeout_ms);
}

/* --- state --- */

ZE_EXPORT int ze_state_get(ze_runtime *rt, int slot, const char *path, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (!path || !path[0]) {
        return fail(ZE_EINVAL, "ze_state_get: a file");
    }
    const std::string file = path;
    CommandPtr c = command([slot, file](Command &self) {
        std::string json;
        std::string problemText = stateCollect(&json, slot + 1);
        if (!problemText.empty()) {
            return self.failWith(ZE_EIO, problemText);
        }
        FILE *out = fopen(file.c_str(), "wb");
        bool written = out && fwrite(json.data(), 1, json.size(), out) == json.size();
        if (out && fclose(out) != 0) {
            written = false;
        }
        if (!written) {
            return self.failWith(ZE_EIO, "cannot write " + file);
        }
        return ZE_OK;
    });
    return submit(rt, c, timeout_ms);
}

ZE_EXPORT int ze_state_set(ze_runtime *rt, int slot, const char *path, int timeout_ms)
{
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (slot < 0 || slot > 71 || !path || !path[0]) {
        return fail(ZE_EINVAL, "ze_state_set: slot 0-71 and a file");
    }
    bool idle = false;
    if (!rt->busy.compare_exchange_strong(idle, true)) {
        return fail(ZE_EBUSY, "a load, an unload or a state restore is under way");
    }
    {
        std::lock_guard<std::mutex> guard(rt->sourceLock);
        if (rt->source.loaded && rt->source.slot != slot) {
            rt->busy = false;
            return fail(ZE_EBUSY, "one source at a time in this version (L1): slot "
                                      + std::to_string(rt->source.slot) + " has it");
        }
    }
    const std::string file = path;
    CommandPtr c = command([slot, file](Command &self) {
        std::string problemText = stateRestoreBegin(file, slot + 1);
        if (!problemText.empty()) {
            return self.failWith(ZE_EIO, problemText);
        }
        return pending;
    });
    c->poll = [rt, slot](Command &self) {
        std::string reply;
        int state = stateRestorePoll(&reply);
        if (state == 0) {
            return pending;
        }
        if (state < 0) {
            return self.failWith(ZE_EIO, reply);
        }
        std::lock_guard<std::mutex> guard(rt->sourceLock);
        rt->source.loaded = true;
        rt->source.slot = slot;
        return ZE_OK;
    };
    c->done = [rt](int) { rt->busy = false; };
    return submit(rt, c, timeout_ms);
}

/* --- statistics --- */

ZE_EXPORT int ze_stats(ze_runtime *rt, char **json)
{
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    CommandPtr c = command([rt](Command &self) {
        std::string out = "{\"api\":" + std::to_string(ZE_API_VERSION)
                          + ",\"version\":" + jsonText(ze_version());
        char text[256];
        snprintf(text, sizeof text,
                 ",\"firmware\":{\"running\":true,\"passes\":%llu,\"longestPassUs\":%u,"
                 "\"load\":%.3f}",
                 (unsigned long long)loopStats.passes, loopStats.longestPassUs, runtimeLoad());
        out += text;
        size_t queued;
        uint64_t lost;
        rt->values.figures(&queued, &lost);
        out += ",\"rings\":{\"values\":{\"queued\":" + std::to_string(queued)
               + ",\"overflows\":" + std::to_string(lost) + "}";
        rt->view.figures(&queued, &lost);
        out += ",\"view\":{\"queued\":" + std::to_string(queued)
               + ",\"overflows\":" + std::to_string(lost) + "}";
        rt->log.figures(&queued, &lost);
        out += ",\"log\":{\"queued\":" + std::to_string(queued)
               + ",\"overflows\":" + std::to_string(lost) + "}";
        {
            std::lock_guard<std::mutex> guard(rt->lanesLock);
            int count = 0;
            for (const LaneEntry &lane : rt->lanes) {
                count += lane.used ? 1 : 0;
            }
            out += ",\"lanes\":{\"count\":" + std::to_string(count)
                   + ",\"overflows\":" + std::to_string(rt->lanesOverflows) + "}}";
        }
#ifdef HOST_WITH_JACK
        const JackMidiStats jack = jackMidiStats();
        snprintf(text, sizeof text,
                 ",\"jack\":{\"running\":%s,\"shutDown\":%s,\"xruns\":%llu,\"cycles\":%llu,"
                 "\"eventsIn\":%llu,\"eventsOut\":%llu,\"droppedIn\":%llu,\"droppedOut\":%llu,"
                 "\"bpm\":%.3f,\"rolling\":%s,\"client\":",
                 jack.running ? "true" : "false", jack.shutDown ? "true" : "false",
                 (unsigned long long)jack.xruns, (unsigned long long)jack.cycles,
                 (unsigned long long)jack.eventsIn, (unsigned long long)jack.eventsOut,
                 (unsigned long long)jack.droppedIn, (unsigned long long)jack.droppedOut,
                 (double)jack.bpm, jack.rolling ? "true" : "false");
        out += text + jsonText(jackMidiClientName()) + "}";
#else
        out += ",\"jack\":{\"running\":false}";
#endif
        {
            std::lock_guard<std::mutex> guard(rt->sourceLock);
            out += ",\"sources\":[";
            if (rt->source.loaded) {
                out += "{\"slot\":" + std::to_string(rt->source.slot)
                       + ",\"jackname\":" + jsonText(rt->source.jackname) + "}";
            }
            out += "]}";
        }
        std::lock_guard<std::mutex> guard(self.lock);
        self.output = out;
        return ZE_OK;
    });
    return withOutput(rt, c, json, 5000);
}

/* --- Lua widgets: L3 --- */

ZE_EXPORT int ze_request_paint(ze_runtime *, int, int)
{
    return fail(ZE_ENOTIMPL, "Lua widgets come with L3");
}

ZE_EXPORT int ze_widget_frame(ze_runtime *, int, int, const void **ops, int *len,
                              uint32_t *generation)
{
    if (ops) {
        *ops = nullptr;
    }
    if (len) {
        *len = 0;
    }
    if (generation) {
        *generation = 0;
    }
    return fail(ZE_ENOTIMPL, "Lua widgets come with L3");
}

ZE_EXPORT int ze_touch_control(ze_runtime *, int, int, int, float, float, int)
{
    return fail(ZE_ENOTIMPL, "Lua widgets come with L3");
}

ZE_EXPORT int ze_pot_control(ze_runtime *, int, int, int, int)
{
    return fail(ZE_ENOTIMPL, "Lua widgets come with L3");
}
