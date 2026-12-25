/*
 * anton.cpp - the C API of libanton.so (include/anton.h) on
 * the core (host/core/runtime.h), L2: several sources in one runtime.
 *
 * Sources: each a preset in a slot of the runtime's card, loaded as a
 * pinned preset context in the background (the firmware keeps up to 16
 * presets live, docs/per-preset-contexts.md). The firmware's screen stays
 * on an empty slot (the "park") unless anton_source_foreground brings a
 * source forward; a load into the slot on screen first moves the screen to
 * the park. Every call's slot selects that source's context
 * (host/bsp/hostsurface.cpp): the one on screen through the window, the
 * others through their models.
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
 *   - the JACK clients' threads (host/linux/jackmidi.cpp): one client per
 *     source, the transport follower in one of them.
 *   - the callers: any thread. They never touch the firmware's state; they
 *     read the rings and the lane table, which have their own locks (the
 *     firmware thread holds them only to copy an entry in or out; the JACK
 *     process threads never take them). A load's and a state restore's
 *     files are checked and written on the caller's thread, into a staging
 *     card (host/linux/presetfiles.cpp, in-process: no child process); the
 *     firmware thread only moves the files.
 * Events: the firmware's 7E 63 (every context's, each sent for its context:
 * the MIDI output's owner tag says whose, hostMidiOutputOwner) and the
 * screen's 7E 60-7E 62 (the window's, for the source on screen) are taken
 * from what the firmware sends on its control port (a MIDI output tap)
 * into the value and view rings; the other view events, and "controls
 * changed" of every source, come from hashes of their page views: looked
 * at right after a pass whose setters marked the source (the view hook,
 * hostSetViewMark: pushViewChanges), and polled ten times a second as the
 * catch-all.
 * MIDI out: the same tap sends each message to the JACK client of the
 * source that sent it (its owner tag), filtered by that client's jack_out;
 * the firmware's own (no owner) goes to the client of the source on
 * screen, if any.
 * Lua widgets (L3): recorded on the firmware thread (host/bsp/hostwidgets.cpp)
 * into a frame per widget, a shared_ptr the firmware thread replaces and
 * never changes (widgetsLock held only to swap it); the caller's
 * anton_widget_frame takes the newest and keeps it until its next call. The
 * watched widgets' dirty marks come from the value events of their controls
 * (the tap) and from control:repaint() (the firmware's hook); they are
 * re-recorded between passes at most widget_rate times a second.
 */
#include "anton.h"
#include "anton_hostio.h"

#include "hostapi.h"
#include "hostio.h"
#include "hostlocale.h"
#include "hostnumber.h"
#include "hosttransport.h"
#include "lanering.h"
#include "load.h"
#include "midi.h"
#include "midicycle.h"
#include "runtime.h"
#include "state.h"
#include "portmap.h"
#include "hostnotes.h"
/* zynthian's ring, vendored (anton_source_note_rings checks a ring by it) */
#include "../../third_party/zynring/zynring.h"
#ifdef HOST_WITH_JACK
#include "jackmidi.h"
#endif

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <ctype.h>
#include <deque>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <functional>
#include <map>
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

#ifndef ANTON_BUILD_DESCRIPTION
#define ANTON_BUILD_DESCRIPTION "unknown"
#endif

#define ANTON_EXPORT extern "C" __attribute__((visibility("default")))

#ifndef HOST_WITH_JACK
/* without JACK: nothing to send to, no transport */
class JackMidiClient
{
public:
    void send(int, const uint8_t *, size_t)
    {
    }
    void sendRouted(int, const uint8_t *, size_t, bool, bool, uint64_t = 0, double = -1,
                    uint32_t = 0, uint64_t = 0)
    {
    }
    uint32_t periodUs(void) const
    {
        return 0;
    }
};
#endif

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

uint64_t monotonicMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* --- the rings: fixed size, the oldest entry dropped when full (the
 * overflow flag is set); the lock is held to copy an entry in or out --- */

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
    /* firmware thread: ANTON_OK, an error, or pending (then poll runs at every
     * pass until it answers otherwise) */
    std::function<int(Command &)> start;
    std::function<int(Command &)> poll;
    /* firmware thread, once, with the answer (the busy flag released) */
    std::function<void(int)> done;

    std::mutex lock;
    std::condition_variable answered;
    bool finished = false;
    int result = ANTON_OK;
    std::string error;
    std::string output;

    /* what the poll keeps */
    int phase = 0;
    unsigned loadsBefore = 0;
    uint64_t startedMs = 0;
    uint64_t phaseMs = 0;
    int slot = 0;       /* 0-71 */
    int park = 0;       /* 1-72: where the screen goes */
    std::string mapFile;

    int failWith(int code, const std::string &message)
    {
        error = message;
        return code;
    }

    void finish(int code)
    {
        /* once: a reset (failAll) may answer a command the firmware thread
         * had in hand */
        {
            std::lock_guard<std::mutex> guard(lock);
            if (finished) {
                return;
            }
        }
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
    /* the lane's id in the timestamped samples (anton_read_lane_samples):
     * 1, 2, ... in the order lanes appear, never used again in the runtime */
    uint32_t id = 0;
    uint8_t bank = 0, bankSlot = 0;
    char name[64] = "";
    float latest = 0;
    bool fresh = false;
    float min = 0, max = 0;
    uint64_t samples = 0;
    float published = 0;
    uint64_t seq = 0;
    uint64_t readSeq = 0;
    /* the timing of the samples since the last anton_lanes (its "timing"):
     * the intervals between their arrivals in the tap (host clock) and
     * between their own stamps (the sender's time), the largest step */
    struct Timing {
        uint64_t intervals = 0;
        double sum = 0, sumSquares = 0, longest = 0;
        double stampSum = 0, stampSumSquares = 0, stampLongest = 0;
        float maxStep = 0;
    } timing;
    uint64_t lastArrivalUs = 0;
    uint32_t lastStampUs = 0;
    /* API next (lane lookahead): the records the lane put into the ring
     * (its lane_seq: samples and markers), its revision (one more with each
     * marker), and whether the table has had a sample (a lane a record made
     * has none yet) */
    uint64_t records = 0;
    uint32_t rev = 0;
    bool valueSeen = false;
    /* its records' senders: the engine, pipe.send (both: logged once) */
    bool fromEngine = false, fromSend = false, mixLogged = false;
};
const int maxLanes = 64;
/* API next: the most a lane reader's horizon (and the engine's lookahead) */
const int maxLaneHorizonUs = 100000;
/* a reader's records held until they come into its horizon */
const int pendingCapacity = 4096;

/* the lane table's ids, slots and names for the readers without its lock
 * (API next: anton_lane_reader_try_read takes none): an entry per table
 * index, a seqlock of atomics written under lanesLock, read by anyone */
struct LaneDirEntry {
    std::atomic<uint32_t> version{ 0 }; /* odd while written */
    std::atomic<uint32_t> id{ 0 };      /* 0: none */
    std::atomic<int32_t> slot{ -1 };
    std::atomic<uint64_t> name[8] = {};
};

/* a lane's directory entry, as one copy */
struct LaneDirView {
    uint32_t id = 0;
    int32_t slot = -1;
    char name[64] = "";
};
const int maxLaneRules = 64;
/* the lane readers: the default one (anton_read_lane_samples) and up to
 * four opened (anton_lane_reader_open) */
const int maxLaneReaders = 5;

/* a reader's own of a lane (API 14), by the lane table's index: the
 * lane_seq it expects next, whether a sample was lost since the last one
 * handed out, its rule (resolved once per set of rules, -1: left out) and
 * the decimation's grid (the next point, the lane's last interval) */
struct ReaderLane {
    uint32_t laneId = 0; /* whose: another id there is a new lane */
    int32_t slot = -1;   /* the lane's (from the directory) */
    char name[64] = "";
    uint64_t nextLaneSeq = 0;
    bool lostPending = false;
    uint64_t ruleGen = 0;
    int rule = -1;
    bool gridKnown = false;
    uint64_t nextGridUs = 0;
    uint64_t lastTimeUs = 0;
    uint64_t lastIntervalUs = 0;
    /* the decimation across a marker: the last sample handed out, and
     * whether a marker came since (its grid starts again, but never
     * closer than the rule's period to that sample) */
    uint64_t lastHandedUs = 0;
    bool afterMarker = false;
};

/* a record held by a reader until its time comes into the reader's
 * horizon (API next), with its lane's table index */
struct PendingRecord {
    LaneRingSample sample;
    int lane;
};

} // namespace

/* a reader of the timestamped samples (API 14): its own read position in
 * the ring, its rules, its lanes' state; lock for all of it (its reads,
 * rules, opening and closing are serialised) */
struct anton_lane_reader {
    anton_runtime *rt = nullptr;
    std::mutex lock;
    bool open = false;
    LaneSampleRing::Cursor cursor;
    uint64_t noLaneSeen = 0; /* anton_runtime::samplesNoLane at its last read */
    /* none: every lane's every sample */
    anton_lane_rule rules[maxLaneRules];
    int ruleCount = 0;
    uint64_t rulesGen = 1;
    ReaderLane lanes[maxLanes];
    /* API next: how far ahead of now it takes samples (us); the records
     * beyond it held here, in the order read, until they come into it */
    std::atomic<int> horizonUs{ 0 };
    std::unique_ptr<PendingRecord[]> pending;
    int pendingCount = 0;
    /* its figures for anton_stats, without its lock */
    std::atomic<uint64_t> statQueuedPos{ 0 }, statLost{ 0 }, statHeld{ 0 };
    std::atomic<int> statRules{ 0 };
    std::atomic<uint64_t> busy{ 0 }; /* try_read's ANTON_EBUSY answers */
};

/* a host-I/O port (anton_hostio_open) */
struct anton_hostio {
    anton_runtime *rt = nullptr;
    int slot = -1;
    HostIo io;
};

namespace
{

/* the firmware's limit of presets in memory (Presets::MaxContexts) */
const int maxSources = 16;

/* a source, as the callers see it (sourceLock) */
struct Source {
    bool used = false;   /* in the table: loading or loaded */
    bool loaded = false; /* loaded: has run its onReady */
    int slot = -1;       /* 0-71 */
    std::string jackname;
    int jackOut = 0;
};

/* a widget's frames, as the callers see them (widgetsLock): the newest
 * published and the one the caller holds (until its next anton_widget_frame) */
struct WidgetFrame {
    std::shared_ptr<const std::string> published;
    std::shared_ptr<const std::string> handed;
    uint32_t generation = 0;
    uint32_t handedGeneration = 0;
};

/* a widget, as the firmware thread keeps it */
struct WidgetState {
    bool watched = false;
    bool dirty = false;
    uint64_t lastMs = 0;
    unsigned loads = 0; /* the slot's preset loads when it was last recorded */
};

typedef std::pair<int, int> WidgetKey; /* slot 0-71, control */

/* a slot, as the firmware thread keeps it */
struct SlotState {
    bool source = false;
    JackMidiClient *jack = nullptr;
    /* the slot's host-I/O port (anton_hostio_open): it outlives the
     * sources loaded into the slot */
    anton_hostio *hostio = nullptr;
    /* the port map: the host's, the routes in force (the host's or the
     * default from jackOut and the devices' ports), the outputs dropped by
     * a null route */
    PortMap map;
    int jackOut = ANTON_PORT_PORT1;
    int devicePorts = -2; /* hostPresetDevicePorts when the default was made */
    int route[hostPortCount] = { HostRoutePort, HostRoutePort, HostRoutePort, HostRoutePort,
                                 HostRoutePort, HostRoutePort, HostRoutePort };
    uint64_t mapDropped = 0;
    /* the note rings zynthian gave (anton_source_note_rings, API 22): the
     * slot's, kept across loads (forgetSource) until replaced */
    void *noteOutRing = nullptr;
    void *noteInRing = nullptr;
    /* the view events polled */
    uint32_t structureHash = 0;
    uint32_t viewHash = 0;
    int viewPage = -1;
    bool wasShown = false;
    /* every page's (hostViewState's looks and actives), as the last poll
     * saw them; pagesKnown false: none seen yet (a source new, loaded,
     * restored), and activesKnown false also after a move on or off the
     * screen (the active values are the window's there) */
    uint32_t pageLooks[hostViewPages] = {};
    uint32_t pageActives[hostViewPages] = {};
    bool pagesKnown = false;
    bool activesKnown = false;
    /* the current page last reported (PAGE_SWITCHED), -1 none yet; the
     * preset loads it was taken for (a load sets it again, silently) */
    int reportedPage = -1;
    unsigned pageLoads = 0;
    /* the detail page last reported open (ANTON_VIEW_OVERLAY), 0 none */
    int reportedDetail = 0;
    /* the coalescing (view_coalesce_ms): when each page's CHANGED, and
     * CONTROLS_CHANGED, may be pushed again */
    uint64_t pageOpenUs[hostViewPages] = {};
    uint64_t structureOpenUs = 0;
    /* the loads seen to have run their onReady (the transport's joins) */
    unsigned readyLoads = 0;
};

} // namespace

struct anton_runtime {
    std::string dir, card, eeprom, stage;
    int transport = ANTON_TRANSPORT_JACK;
    int laneRate = 200;
    int clockPort = ANTON_PORT_DIN1;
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
    /* the ones betweenPasses has taken out of both and is running: a reset
     * in the middle of one (a script's) answers them too (failAll) */
    std::vector<CommandPtr> inHand;

    /* a load, an unload or a state restore under way */
    std::atomic<bool> busy{ false };
    /* anton_source_layout: each slot's layout for an .eproj (0 auto, 1 mk2,
     * 2 mini); any thread */
    std::atomic<int> layouts[72] = {};
    /* the firmware thread's: the stalls while one was under way (hostcore.cpp
     * hostStallWindow*: the longest gap between two chances for the MIDI
     * interrupt, the other sources' clocks, to run) */
    bool stallWindow = false;
    uint32_t lastLoadBlockUs = 0, longestLoadBlockUs = 0;
    uint64_t loadsMeasured = 0;

    std::mutex sourceLock;
    Source sources[maxSources];

    EventRing<anton_value_event, 1024> values;
    EventRing<anton_view_event, 256> view;
    EventRing<anton_log_line, 256> log;

    std::mutex lanesLock;
    LaneEntry lanes[maxLanes];
    LaneDirEntry laneDir[maxLanes]; /* written under lanesLock (API next) */
    uint64_t laneFrameJumps = 0;    /* the firmware thread's (jackMidiFrameJumps seen) */
    bool lanesOverflow = false;
    uint64_t lanesOverflows = 0;
    uint32_t lastLaneId = 0; /* lanesLock */

    /* the timestamped samples (anton_read_lane_samples): the ring's
     * producer is the pipe tap (firmware thread, lock-free), its consumers
     * the readers, each with its own cursor under its own lock */
    LaneSampleRing laneSamples;
    LaneClock laneClock; /* the pipe tap's */
    std::atomic<uint64_t> samplesNoLane{ 0 }; /* samples of a 65th lane, not kept */
    /* the readers (API 14): [0] the default, always open; readersLock for
     * opening and closing */
    std::mutex readersLock;
    anton_lane_reader readers[maxLaneReaders];

    /* the firmware thread's */
    SlotState slots[72];
    bool subscribed = false;
    uint64_t nextLaneFlushUs = 0;
    uint64_t nextHashMs = 0;
    std::atomic<int> foregroundSlot{ 0 }; /* 1-72, 0: none */
    /* the view hook's marks (hostSetViewMark), a slot's: viewStructure,
     * viewLook(page), viewForced(page); set by the setters (fetch_or),
     * taken by pushViewChanges (exchange); the firmware thread's both, but
     * atomic: a setter may run on another thread one day */
    std::atomic<uint32_t> viewMarks[72] = {};
    uint64_t viewCoalesceUs = 5000;
    uint64_t viewHookLooks = 0, viewHookEvents = 0;

    /* the Lua widgets: the frames (widgetsLock) and, the firmware thread's,
     * the watched and dirty ones */
    std::mutex widgetsLock;
    std::map<WidgetKey, WidgetFrame> frames;
    std::map<WidgetKey, WidgetState> widgets;
    int widgetOpCap = 4096;
    int widgetIntervalMs = 33;
    uint64_t widgetFramesMade = 0;
    uint64_t widgetBitmaps = 0;
    int widgetLargestOps = 0;
};

namespace
{

std::atomic<anton_runtime *> current{ nullptr };
std::atomic<bool> everCreated{ false };

/* --- the source table (sourceLock held) --- */

Source *findSource(anton_runtime *rt, int slot)
{
    for (Source &source : rt->sources) {
        if (source.used && source.slot == slot) {
            return &source;
        }
    }
    return nullptr;
}

/* the screen's park: the highest slot that is no source's and not avoid */
int parkSlot(anton_runtime *rt, int avoid)
{
    std::lock_guard<std::mutex> guard(rt->sourceLock);
    for (int slot = 71; slot >= 0; slot--) {
        if (slot != avoid && !findSource(rt, slot)) {
            return slot + 1;
        }
    }
    return 0;
}

/* --- the log ring (the host's log sink: any thread) --- */

void logSink(int level, const char *text)
{
    anton_runtime *rt = current;
    if (!rt || (level == ANTON_LOG_TRACE && !rt->logTrace)) {
        return;
    }
    anton_log_line line;
    line.level = level;
    line.time_ms = (uint32_t)(monotonicMillis() - rt->createdMs);
    copyText(line.text, sizeof line.text, text);
    rt->log.push(line);
}

/* after anton_destroy: nowhere (never stderr) */
void dropLog(int, const char *)
{
}

/* --- the lanes (a tap of the runtime's: firmware thread) --- */

void noteLaneTiming(LaneEntry &lane, float value, uint32_t stampUs, uint64_t nowUs)
{
    LaneEntry::Timing &t = lane.timing;
    if (lane.lastArrivalUs != 0) {
        const double interval = (double)(nowUs - lane.lastArrivalUs);
        const double stamp = (double)(uint32_t)(stampUs - lane.lastStampUs);
        t.intervals++;
        t.sum += interval;
        t.sumSquares += interval * interval;
        t.longest = std::max(t.longest, interval);
        t.stampSum += stamp;
        t.stampSumSquares += stamp * stamp;
        t.stampLongest = std::max(t.stampLongest, stamp);
        t.maxStep = std::max(t.maxStep, fabsf(value - lane.latest));
    }
    lane.lastArrivalUs = nowUs;
    lane.lastStampUs = stampUs;
}

/* the directory entry of table index l (lanesLock held: the only writer) */
void writeLaneDir(anton_runtime *rt, int l)
{
    LaneDirEntry &d = rt->laneDir[l];
    const LaneEntry &lane = rt->lanes[l];
    const uint32_t v = d.version.load(std::memory_order_relaxed);
    d.version.store(v + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    d.id.store(lane.used ? lane.id : 0, std::memory_order_relaxed);
    d.slot.store(lane.used ? (lane.bank - 1) * 12 + (lane.bankSlot - 1) : -1,
                 std::memory_order_relaxed);
    uint64_t words[8] = {};
    memcpy(words, lane.name, sizeof words < sizeof lane.name ? sizeof words : sizeof lane.name);
    for (int i = 0; i < 8; i++) {
        d.name[i].store(lane.used ? words[i] : 0, std::memory_order_relaxed);
    }
    d.version.store(v + 2, std::memory_order_release);
}

/* the directory entry of table index l as one copy (any thread, no lock);
 * with @p name the name too. False while it is being written (a lane made
 * or dropped this very moment: tried again a few times first) */
bool readLaneDir(const anton_runtime *rt, int l, LaneDirView &out, bool name)
{
    const LaneDirEntry &d = rt->laneDir[l];
    for (int tries = 0; tries < 256; tries++) {
        const uint32_t v1 = d.version.load(std::memory_order_acquire);
        if (v1 & 1) {
            continue;
        }
        out.id = d.id.load(std::memory_order_relaxed);
        out.slot = d.slot.load(std::memory_order_relaxed);
        uint64_t words[8];
        if (name) {
            for (int i = 0; i < 8; i++) {
                words[i] = d.name[i].load(std::memory_order_relaxed);
            }
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (d.version.load(std::memory_order_relaxed) == v1) {
            if (name) {
                memcpy(out.name, words, sizeof out.name);
                out.name[sizeof out.name - 1] = 0;
            }
            return true;
        }
    }
    return false;
}

/* the lane of (bank, bankSlot, name) in the table, made when it is not
 * there (lanesLock held): its index, -1 when the table is full */
int laneIndexOf(anton_runtime *rt, uint8_t bank, uint8_t bankSlot, const char *name, uint64_t nowUs,
                uint32_t stampUs)
{
    int free = -1;
    for (int l = 0; l < maxLanes; l++) {
        LaneEntry &lane = rt->lanes[l];
        if (lane.used && lane.bank == bank && lane.bankSlot == bankSlot
            && strncmp(lane.name, name, sizeof lane.name - 1) == 0) {
            return l;
        }
        if (!lane.used && free < 0) {
            free = l;
        }
    }
    if (free < 0) {
        if (!rt->lanesOverflow) {
            rt->lanesOverflows++;
        }
        rt->lanesOverflow = true;
        return -1;
    }
    LaneEntry &lane = rt->lanes[free];
    lane = LaneEntry();
    lane.used = true;
    lane.bank = bank;
    lane.bankSlot = bankSlot;
    copyText(lane.name, sizeof lane.name, name);
    lane.lastArrivalUs = nowUs;
    lane.lastStampUs = stampUs;
    lane.id = ++rt->lastLaneId;
    writeLaneDir(rt, free);
    return free;
}

/* the latest-value table's tap (pipe.send, the engine's sample at its
 * tick; the timestamped samples are the record tap's, below) */
void pipeTap(uint8_t bank, uint8_t bankSlot, const char *name, float value, uint32_t stampUs)
{
    anton_runtime *rt = current;
    if (!rt) {
        return;
    }
    const uint64_t nowUs = monotonicMicros();
    std::lock_guard<std::mutex> guard(rt->lanesLock);
    const int l = laneIndexOf(rt, bank, bankSlot, name, nowUs, stampUs);
    if (l < 0) {
        return;
    }
    LaneEntry &lane = rt->lanes[l];
    if (lane.valueSeen) {
        noteLaneTiming(lane, value, stampUs, nowUs);
        lane.min = value < lane.min ? value : lane.min;
        lane.max = value > lane.max ? value : lane.max;
    } else {
        lane.valueSeen = true;
        lane.min = lane.max = value;
        lane.lastArrivalUs = nowUs;
        lane.lastStampUs = stampUs;
    }
    lane.latest = value;
    lane.fresh = true;
    lane.samples++;
}

/* the timestamped lanes' tap (API 13; API next: the records): a sample
 * (pipe.send's at its call, the engine's at its grid time, ahead of it
 * while a lookahead is asked for) or a revision marker, into the ring
 * with its lane's id, count and revision. The firmware thread (the
 * engine's from its timer interrupt): the ring's producer. */
void recordTap(uint8_t bank, uint8_t bankSlot, const char *name, float value, uint32_t stampUs,
               int kind)
{
    anton_runtime *rt = current;
    if (!rt) {
        return;
    }
#ifdef HOST_WITH_JACK
    /* the JACK frame mapping jumped (an xrun's DLL reset, a server
     * restart): the frames handed out for samples ahead are off, so every
     * lane made ahead is revised from now (the engine's next tick) */
    const uint64_t jumps = jackMidiFrameJumps();
    if (jumps != rt->laneFrameJumps) {
        rt->laneFrameJumps = jumps;
        runtimeReviseLanes();
    }
#endif
    const uint64_t nowUs = monotonicMicros();
    const uint64_t timeUs = rt->laneClock.monotonicOf(stampUs);
    uint32_t id = 0, rev = 0;
    uint64_t laneSeq = 0;
    bool mixed = false;
    {
        std::lock_guard<std::mutex> guard(rt->lanesLock);
        const int l = laneIndexOf(rt, bank, bankSlot, name, nowUs, stampUs);
        if (l >= 0) {
            LaneEntry &lane = rt->lanes[l];
            id = lane.id;
            laneSeq = lane.records++;
            if (kind == HOST_PIPE_SENT) {
                lane.fromSend = true;
            } else {
                lane.fromEngine = true;
            }
            /* (logged from pipe.send's record, on the main loop: never from
             * the engine's interrupt) */
            if (kind == HOST_PIPE_SENT && lane.fromEngine && !lane.mixLogged) {
                lane.mixLogged = true;
                mixed = true;
            }
            if (kind == HOST_PIPE_MARKER) {
                lane.rev++;
            }
            rev = lane.rev;
        }
    }
    if (!id) {
        rt->samplesNoLane.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (mixed) {
        hostLogf("host: lane %u (slot %d, \"%s\"): pipe.send and a native modulation both send "
                 "on it: its records are in the order they were sent, not by time (once per lane)",
                 id, (bank - 1) * 12 + (bankSlot - 1), name);
    }
    const uint32_t flags = kind == HOST_PIPE_MARKER ? ANTON_LANE_MARKER
                           : timeUs > nowUs         ? ANTON_LANE_AHEAD
                                                    : ANTON_LANE_LIVE;
    rt->laneSamples.push(id, laneSeq, kind == HOST_PIPE_MARKER ? 0.0f : value, timeUs, rev, flags);
}

/* the fresh samples published, at most laneRate times a second */
void flushLanes(anton_runtime *rt)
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

/* a source gone: its lanes leave the table */
void dropLanes(anton_runtime *rt, int slot)
{
    std::lock_guard<std::mutex> guard(rt->lanesLock);
    for (int l = 0; l < maxLanes; l++) {
        LaneEntry &lane = rt->lanes[l];
        if (lane.used && (lane.bank - 1) * 12 + (lane.bankSlot - 1) == slot) {
            lane = LaneEntry();
            writeLaneDir(rt, l);
        }
    }
}

/* --- the events and the MIDI out: what the firmware sends (a MIDI output
 * tap: firmware thread, also from the output timer inside a repaint, so
 * nothing of the firmware's is touched here) --- */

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
        return ANTON_ORIGIN_MIDI;
    }
    if (name == "lua") {
        return ANTON_ORIGIN_LUA;
    }
    if (name == "modulation") {
        return ANTON_ORIGIN_MODULATION;
    }
    if (name == "file") {
        return ANTON_ORIGIN_FILE;
    }
    return ANTON_ORIGIN_INTERNAL;
}

void pushView(anton_runtime *rt, int slot, int kind, int page, int arg)
{
    anton_view_event event;
    event.slot = slot;
    event.kind = kind;
    event.page = page;
    event.arg = arg;
    rt->view.push(event);
}

/* the view hook's marks (anton_runtime::viewMarks) */
const uint32_t viewStructure = 1u;
inline uint32_t viewLook(int page)
{
    return (page >= 1 && page < 16) ? 1u << page : 0;
}
inline uint32_t viewForced(int page)
{
    return (page >= 1 && page < 16) ? 1u << (16 + page) : 0;
}

/* firmware thread (hostSetViewMark): a setter changed what a page view of
 * the slot (1-72) shows */
void viewMark(int slot, int page, int what)
{
    anton_runtime *rt = current;
    if (!rt || slot < 1 || slot > 72) {
        return;
    }
    uint32_t marks = viewLook(page);
    if (what == 1) {
        marks |= viewStructure;
    } else if (what == 2) {
        marks |= viewForced(page);
    }
    rt->viewMarks[slot - 1].fetch_or(marks, std::memory_order_relaxed);
}

/* --- the Lua widgets (firmware thread) --- */

/* a watched widget has something new to show */
void markWidgetDirty(anton_runtime *rt, int slot, int control)
{
    auto found = rt->widgets.find(WidgetKey(slot, control));
    if (found != rt->widgets.end()) {
        found->second.dirty = true;
    }
}

/* the firmware's control:repaint() (any context) */
void widgetRepaintHook(int slot, int controlId)
{
    anton_runtime *rt = current;
    if (rt && slot >= 1 && slot <= 72) {
        markWidgetDirty(rt, slot - 1, controlId);
    }
}

/* the widget's paint recorded and published, a FRAME_READY queued */
int recordWidget(anton_runtime *rt, int slot, int control, std::string *error)
{
    HostWidgetFrame frame;
    WidgetState &state = rt->widgets[WidgetKey(slot, control)];
    /* a repaint() from inside its own paint makes it dirty again */
    state.dirty = false;
    const int result = hostWidgetRecord(slot + 1, control, rt->widgetOpCap, &frame);
    if (result != 0) {
        if (!state.watched) {
            rt->widgets.erase(WidgetKey(slot, control));
        }
        *error = "control " + std::to_string(control)
                 + (result == -1 ? ": no such control in slot " + std::to_string(slot)
                                 : std::string(": it has no paint callback"));
        return ANTON_EREFUSED;
    }
    state.lastMs = monotonicMillis();
    state.loads = hostPresetLoads(slot + 1);
    rt->widgetFramesMade++;
    rt->widgetBitmaps += frame.bitmap ? 1 : 0;
    rt->widgetLargestOps = std::max(rt->widgetLargestOps, frame.ops);
    auto list = std::make_shared<const std::string>(std::move(frame.list));
    {
        std::lock_guard<std::mutex> guard(rt->widgetsLock);
        WidgetFrame &entry = rt->frames[WidgetKey(slot, control)];
        entry.published = std::move(list);
        entry.generation++;
    }
    pushView(rt, slot, ANTON_VIEW_FRAME_READY, frame.page, control);
    if (!state.watched) {
        rt->widgets.erase(WidgetKey(slot, control));
    }
    return ANTON_OK;
}

/* every pass: the watched widgets that are dirty (or whose slot was loaded
 * again), at most at the rate */
void pollWidgets(anton_runtime *rt)
{
    if (rt->widgets.empty()) {
        return;
    }
    const uint64_t now = monotonicMillis();
    std::vector<WidgetKey> due;
    for (auto &entry : rt->widgets) {
        WidgetState &state = entry.second;
        if (!state.watched) {
            continue;
        }
        if (hostPresetLoads(entry.first.first + 1) != state.loads) {
            state.dirty = true;
        }
        if (state.dirty && now - state.lastMs >= (uint64_t)rt->widgetIntervalMs) {
            due.push_back(entry.first);
        }
    }
    for (const WidgetKey &key : due) {
        std::string error;
        if (recordWidget(rt, key.first, key.second, &error) != ANTON_OK) {
            /* gone with a reload: kept watched, tried again when dirty */
            WidgetState &state = rt->widgets[key];
            state.lastMs = now;
            state.loads = hostPresetLoads(key.first + 1);
        }
    }
}

/* a source's widgets gone (its unload); the frames the caller holds stay */
void dropWidgets(anton_runtime *rt, int slot)
{
    for (auto it = rt->widgets.begin(); it != rt->widgets.end();) {
        it = it->first.first == slot ? rt->widgets.erase(it) : std::next(it);
    }
    std::lock_guard<std::mutex> guard(rt->widgetsLock);
    for (auto &entry : rt->frames) {
        if (entry.first.first == slot) {
            entry.second.published.reset();
        }
    }
}

/* --- the port map (anton_source_ports; docs/port-map-plan.md) --- */

/* firmware thread: the slot's cycles (its JACK client's, its host-I/O
 * port's) told the outputs' encodings and the note rings (API 22) */
void syncNotes(SlotState &state)
{
    MidiCycle *cores[2] = {
#ifdef HOST_WITH_JACK
        state.jack ? &state.jack->core() : nullptr,
#else
        nullptr,
#endif
        state.hostio ? &state.hostio->io.core : nullptr
    };
    for (MidiCycle *core : cores) {
        if (!core) {
            continue;
        }
        for (int i = 0; i < hostPortCount; i++) {
            core->setEncoding(i, state.map.given ? state.map.encoding[i] : 0);
            /* MPE (API 24): the output's zone, the input's decoding */
            core->setMpeOut(i, state.map.given ? state.map.mpeOut[i] : 0);
            if (i < hostMidiPorts) {
                core->setMpeIn(i, state.map.given ? state.map.mpeIn[i] : 0);
            }
        }
        /* (returns at once when the ring written is the same) */
        core->setNoteRings(state.noteOutRing, state.noteInRing);
    }
}

/* firmware thread: the slot's routes made (the host's map, else the
 * default) and handed to the firmware's side with the labels (Lua's
 * midi.portName/portRoute, the overlays relabelled) */
void applyPortMap(anton_runtime *rt, int slot)
{
    SlotState &state = rt->slots[slot];
    int route[hostPortCount];
    if (state.map.given) {
        memcpy(route, state.map.route, sizeof route);
    } else {
        state.devicePorts = hostPresetDevicePorts(slot + 1);
        defaultPortRoutes(state.jackOut, state.devicePorts, route);
    }
    memcpy(state.route, route, sizeof route);
    const HostPortMap map = hostPortMapOf(state.map, route);
    hostSetPortMap(slot + 1, &map);
    syncNotes(state);
}

/* firmware thread, ten times a second: a default map follows the preset's
 * devices (a script's device:setPort, Acid Machine's PORT list) */
void refreshDefaultMap(anton_runtime *rt, int slot)
{
    SlotState &state = rt->slots[slot];
    if (state.map.given) {
        return;
    }
    const int ports = hostPresetDevicePorts(slot + 1);
    if (ports == state.devicePorts || ports < 0) {
        return;
    }
    applyPortMap(rt, slot);
    hostLogf("host: slot %d: the default port map follows its devices (ports 0x%x): %s", slot,
             (unsigned)ports, describePortRoutes(state.route).c_str());
}

/* firmware thread: the current page of the source in slot is page, as the
 * window (7E 62) or the poll sees it; PAGE_SWITCHED once for each change,
 * whichever of the two sees it first, on screen or not (none for the first
 * sight of a preset: a load) */
void notePage(anton_runtime *rt, int slot, int page)
{
    SlotState &state = rt->slots[slot];
    if (state.reportedPage >= 0 && page != state.reportedPage) {
        pushView(rt, slot, ANTON_VIEW_PAGE_SWITCHED, page, 0);
    }
    state.reportedPage = page;
}

/* firmware thread: the detail page shown over the source's current page
 * (pages.showDetail), as the window's event (7E 62) or the poll sees it:
 * ANTON_VIEW_OVERLAY once for each change, a close (arg 0, page the one
 * closed) before an open (arg 1) */
void noteDetail(anton_runtime *rt, int slot)
{
    const int detail = hostDetailPage(slot + 1);
    SlotState &state = rt->slots[slot];
    if (detail < 0 || detail == state.reportedDetail) {
        return;
    }
    if (state.reportedDetail > 0) {
        pushView(rt, slot, ANTON_VIEW_OVERLAY, state.reportedDetail, 0);
    }
    if (detail > 0) {
        pushView(rt, slot, ANTON_VIEW_OVERLAY, detail, 1);
    }
    state.reportedDetail = detail;
}

/* firmware thread: whether the source with tag has a JACK client (which
 * places a pattern's notes at their frame: midiSetTimedTap) */
bool timedTap(int tag)
{
    anton_runtime *rt = current;
    return rt && tag >= 1 && tag <= 72
           && (rt->slots[tag - 1].jack != nullptr || rt->slots[tag - 1].hostio != nullptr);
}

/* firmware thread: whether the preset in bank/slot has the outputs of a
 * host-I/O port (anton.lv2's CV outputs: its {output = N} targets feed
 * them; without, they are inert) */
bool slotOutputs(uint8_t bank, uint8_t bankSlot)
{
    anton_runtime *rt = current;
    const int slot = (bank - 1) * 12 + (bankSlot - 1);
    return rt && bank >= 1 && bankSlot >= 1 && slot < 72 && rt->slots[slot].hostio != nullptr;
}

/* firmware thread: that client's period (the engine's patterns on MIDI
 * clock: midiSetTimedTap) */
uint32_t timedPeriodTap(int tag)
{
    anton_runtime *rt = current;
    if (!rt || tag < 1 || tag > 72) {
        return 0;
    }
    const SlotState &state = rt->slots[tag - 1];
    return state.hostio ? state.hostio->io.core.periodUs()
           : state.jack ? state.jack->periodUs()
                        : 0;
}

/* firmware thread: a note's expression (hostNoteExpression) to the cycle
 * of the source that sent it, as its port map routes the note's output */
void expressionTap(int port, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind, float value)
{
    anton_runtime *rt = current;
    if (!rt || port < 0) {
        return;
    }
    const int owner = hostMidiOutputOwner();
    const int output = hostPortOfSinkPort(port);
    if (output < 0 || owner < 1 || owner > 72) {
        return;
    }
    SlotState &state = rt->slots[owner - 1];
    const int route = state.route[output];
    if (route == HostRouteOff) {
        return;
    }
    if (state.hostio) {
        if (route == HostRouteChain) {
            state.hostio->io.core.sendExpressionRouted(output, id, channel, key, kind, value,
                                                       false, true, hostMidiOutputTime(),
                                                       hostMidiOutputAhead());
        }
    }
#ifdef HOST_WITH_JACK
    else if (state.jack) {
        state.jack->core().sendExpressionRouted(output, id, channel, key, kind, value, true,
                                                route == HostRouteChain, hostMidiOutputTime(),
                                                hostMidiOutputAhead());
    }
#endif
}

void outputTap(int port, int cable, const uint8_t *message, size_t length)
{
    anton_runtime *rt = current;
    if (!rt || port < 0) {
        return;
    }
    const int owner = hostMidiOutputOwner(); /* 1-72, 0: the firmware's own */
    /* the slot on screen now (the window's events come while it changes) */
    const int shown = hostShownSlot();

    /* the music and the events to the JACK client of the source that sent
     * them, as its port map routes them (its own port, midi_out, nowhere);
     * the firmware's own to the screen's source */
    const int output = hostPortOfSinkPort(port);
    if (output >= 0) {
        const int to = owner ? owner : shown;
        if (to >= 1 && to <= 72) {
            SlotState &state = rt->slots[to - 1];
            const int route = state.route[output];
            if (route == HostRouteOff) {
                if (state.source) {
                    state.mapDropped++;
                }
            } else if (state.hostio) {
                /* the host-I/O port's one output is the chain's */
                if (route == HostRouteChain) {
                    double beats = -1;
                    const uint32_t gen = hostMidiOutputBeat(&beats);
                    state.hostio->io.core.sendRouted(output, message, length, false, true,
                                                     hostMidiOutputTime(), beats, gen,
                                                     hostMidiOutputAhead());
                }
            } else if (state.jack) {
                /* a pattern's note stamped ahead goes at its frame (on the
                 * host's transport: where it reaches the note's beat) */
                double beats = -1;
                const uint32_t gen = hostMidiOutputBeat(&beats);
                state.jack->sendRouted(output, message, length, true, route == HostRouteChain,
                                       hostMidiOutputTime(), beats, gen, hostMidiOutputAhead());
            }
        }
    }

    if (port != 2 || length < 8 || message[0] != 0xF0 || message[1] != 0x00
        || message[2] != 0x21 || message[3] != 0x45 || message[4] != 0x7E
        || message[length - 1] != 0xF7) {
        return;
    }
    const uint8_t kind = message[5];
    if (kind == 0x63) {
        /* a value of the context it was sent for */
        const int from = owner ? owner : shown;
        if (from < 1 || from > 72 || !rt->slots[from - 1].source) {
            return;
        }
        std::string json((const char *)message + 6, length - 7);
        anton_value_event event = {};
        event.slot = from - 1;
        event.control = atoi(jsonRaw(json, "controlId").c_str());
        event.value = hostParseDouble(jsonRaw(json, "value"));
        std::string midi = jsonRaw(json, "midiValue");
        event.midi_value = (midi.empty() || midi == "null") ? -1 : atoi(midi.c_str());
        event.origin = originOf(jsonUnquote(jsonRaw(json, "origin")));
        copyText(event.value_id, sizeof event.value_id,
                 jsonUnquote(jsonRaw(json, "valueId")).c_str());
        copyText(event.text, sizeof event.text, jsonUnquote(jsonRaw(json, "text")).c_str());
        rt->values.push(event);
        markWidgetDirty(rt, event.slot, event.control);
        return;
    }
    /* the window's: the source on screen's */
    if (shown < 1 || !rt->slots[shown - 1].source) {
        return;
    }
    const int shownPage = std::max(0, rt->slots[shown - 1].reportedPage);
    if (kind == 0x62) {
        const int page = message[6];
        noteDetail(rt, shown - 1);
        notePage(rt, shown - 1, page);
        pushView(rt, shown - 1, ANTON_VIEW_CHANGED, page, 0);
    } else if (kind == 0x60) {
        pushView(rt, shown - 1, ANTON_VIEW_ROW_CHANGED, shownPage, message[6]);
    } else if (kind == 0x61 && length >= 9) {
        pushView(rt, shown - 1, ANTON_VIEW_SELECTION, shownPage, message[6] | (message[7] << 7));
    }
    (void)cable;
}

/* one source's view events, from what its page views show now against what
 * was last reported (one set of hashes for both callers, so neither repeats
 * the other's event):
 *   - the poll (marks 0), ten times a second: the controls ("controls
 *     changed"); in the background what the page view of the current page
 *     shows (the window tells the screen's, 7E 62); on screen too what the
 *     page views of the other pages show (a script recolouring the controls
 *     of a page not shown: CHANGED for that page);
 *   - the view hook's marks (pushViewChanges), right after the pass a
 *     setter ran in: the same, the structure only when marked, and on
 *     screen also the current page's looks and a forced page (an active
 *     value on screen, which the hashes leave to the window). Nothing
 *     before the poll has seen a load (its CONTROLS_CHANGED says it all).
 * The coalescing (view_coalesce_ms): a page is reported at most once per
 * window (CONTROLS_CHANGED likewise); a change inside its window is held
 * (its hash kept, its mark set again) and reported when the window ends,
 * so the last change always is. */
void viewSlot(anton_runtime *rt, int slot, uint32_t marks, uint64_t now)
{
    SlotState &state = rt->slots[slot];
    const int shown = rt->foregroundSlot;
    const bool hooked = marks != 0;
    /* a load or a restore (of the same preset too: its controls are the
     * file's again): CONTROLS_CHANGED says it all */
    const unsigned loads = hostPresetLoads(slot + 1);
    const bool loaded = loads != state.pageLoads;
    if (hooked && (loaded || !state.pagesKnown)) {
        return;
    }
    if (!hooked) {
        refreshDefaultMap(rt, slot);
    }
    uint32_t held = 0; /* the marks set again: changes inside their window */
    uint32_t structure = state.structureHash;
    if (hooked && (marks & viewStructure) && now < state.structureOpenUs) {
        held |= viewStructure;
    } else if (!hooked || (marks & viewStructure)) {
        structure = hostStructureHash(slot + 1);
        if (structure != state.structureHash || (loaded && structure)) {
            /* overlays made or changed (a script's overlays.create, a
             * load): those in the unit's port vocabulary relabelled */
            if (hostRelabelOverlays(slot + 1) > 0) {
                structure = hostStructureHash(slot + 1);
            }
            state.structureHash = structure;
            if (structure) {
                pushView(rt, slot, ANTON_VIEW_CONTROLS_CHANGED, 0, 0);
                state.structureOpenUs = now + rt->viewCoalesceUs;
            }
        }
    }
    if (loaded) {
        /* no PAGE_SWITCHED, no CHANGED for it: the hashes taken again */
        state.pageLoads = loads;
        state.reportedPage = -1;
        state.pagesKnown = false;
        state.viewPage = -1;
    }
    const bool isShown = shown == slot + 1;
    if (isShown != state.wasShown) {
        state.wasShown = isShown;
        state.viewHash = 0;
        state.viewPage = -1;
        state.activesKnown = false;
    }
    uint32_t hash = 0;
    int page = 0;
    uint32_t looks[hostViewPages];
    uint32_t actives[hostViewPages];
    if (!hostViewState(slot + 1, structure, &hash, &page, looks, actives)) {
        return;
    }
    /* the current page, on screen too (the window's 7E 62 may come
     * later, or have come while the slot moved on or off the screen) */
    noteDetail(rt, slot);
    notePage(rt, slot, page);
    /* the pages, after the PAGE_SWITCHED: one CHANGED per page whose view
     * changed (the current page's: on screen the window's and the hook's,
     * in the background the hash's) */
    const bool known = state.pagesKnown;
    for (int other = 1; other < hostViewPages; other++) {
        const bool lookChanged = looks[other] != state.pageLooks[other];
        const bool activeChanged = state.activesKnown && actives[other] != state.pageActives[other];
        const bool forced = hooked && isShown && (marks & viewForced(other));
        bool changed = false;
        if (other != page) {
            changed = lookChanged || activeChanged || forced;
        } else if (isShown) {
            changed = hooked && (lookChanged || forced);
        } else {
            changed = hash != state.viewHash && state.viewPage >= 0;
        }
        if (known && changed) {
            if (now < state.pageOpenUs[other]) {
                /* inside its window: reported when it ends */
                held |= viewLook(other) | (forced ? viewForced(other) : 0);
                continue;
            }
            pushView(rt, slot, ANTON_VIEW_CHANGED, other, 0);
            state.pageOpenUs[other] = now + rt->viewCoalesceUs;
            if (hooked) {
                rt->viewHookEvents++;
            }
        }
        state.pageLooks[other] = looks[other];
        state.pageActives[other] = actives[other];
        if (other == page && !isShown) {
            state.viewHash = hash;
            state.viewPage = page;
        }
    }
    state.pagesKnown = true;
    state.activesKnown = true;
    if (held) {
        rt->viewMarks[slot].fetch_or(held, std::memory_order_relaxed);
    }
}

/* ten times a second: every source's view events, from its hashes (the
 * catch-all: a SysEx change, the window's, whatever has no hook) */
void pollViews(anton_runtime *rt)
{
    const uint64_t now = monotonicMicros();
    for (int slot = 0; slot < 72; slot++) {
        if (rt->slots[slot].source) {
            viewSlot(rt, slot, 0, now);
        }
    }
}

/* every pass (the engine's tick, 1 kHz and more): the sources the view hook
 * marked looked at, so a setter's change is reported right after the pass
 * it ran in; a page at most once per view_coalesce_ms (a change inside its
 * window waits for its end: the last change is always reported) */
void pushViewChanges(anton_runtime *rt)
{
    uint64_t now = 0;
    for (int slot = 0; slot < 72; slot++) {
        uint32_t marks = rt->viewMarks[slot].load(std::memory_order_relaxed);
        if (!marks) {
            continue;
        }
        SlotState &state = rt->slots[slot];
        if (!now) {
            now = monotonicMicros();
        }
        /* a look when one of the marked has its window open */
        bool due = (marks & viewStructure) && now >= state.structureOpenUs;
        for (int page = 1; page < hostViewPages && !due; page++) {
            due = (marks & (viewLook(page) | viewForced(page))) && now >= state.pageOpenUs[page];
        }
        if (!due) {
            continue;
        }
        marks = rt->viewMarks[slot].exchange(0, std::memory_order_acquire);
        if (!marks || !state.source) {
            continue;
        }
        rt->viewHookLooks++;
        viewSlot(rt, slot, marks, now);
    }
}

/* every pass: a source that has (again) run its onReady joins a rolling
 * transport (Song Position and Continue for it alone) */
void pollJoins(anton_runtime *rt)
{
    for (int slot = 0; slot < 72; slot++) {
        SlotState &state = rt->slots[slot];
        if (!state.source) {
            continue;
        }
        const unsigned loads = hostPresetLoads(slot + 1);
        if (loads != state.readyLoads && hostSlotRunning(slot + 1)) {
            state.readyLoads = loads;
            if (rt->transport == ANTON_TRANSPORT_JACK) {
                midiCycleTransportJoin(slot + 1);
            }
        }
    }
}

/* --- the firmware thread's hooks --- */

void failAll(anton_runtime *rt, int code, const char *message)
{
    std::deque<CommandPtr> queued;
    std::vector<CommandPtr> polled;
    {
        std::lock_guard<std::mutex> guard(rt->queueLock);
        queued.swap(rt->queue);
        polled.swap(rt->polled);
        /* what the firmware thread was running when it reset (it never
         * comes back to them) */
        polled.insert(polled.end(), rt->inHand.begin(), rt->inHand.end());
        rt->inHand.clear();
    }
    auto answer = [&](CommandPtr &command) {
        {
            std::lock_guard<std::mutex> guard(command->lock);
            if (command->finished) {
                return;
            }
        }
        command->error = message;
        command->finish(code);
    };
    for (CommandPtr &command : queued) {
        answer(command);
    }
    for (CommandPtr &command : polled) {
        answer(command);
    }
}

void betweenPasses(void)
{
    anton_runtime *rt = current;
    if (!rt) {
        return;
    }
    if (!rt->subscribed) {
        rt->subscribed = hostSurfaceSubscribe();
    }
    rt->foregroundSlot = hostForegroundSlot();

    /* a load, an unload or a restore: the longest stall while it is under
     * way (opened here once the caller has set busy, closed below once its
     * command has released it) */
    if (!rt->stallWindow && rt->busy.load()) {
        hostStallWindowBegin();
        rt->stallWindow = true;
    }

    /* the commands under way, then the new ones */
    std::vector<CommandPtr> polled;
    {
        std::lock_guard<std::mutex> guard(rt->queueLock);
        polled.swap(rt->polled);
        rt->inHand = polled;
    }
    std::vector<CommandPtr> still;
    for (CommandPtr &command : polled) {
        int result = command->poll ? command->poll(*command) : ANTON_OK;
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
        rt->inHand.insert(rt->inHand.end(), queued.begin(), queued.end());
    }
    for (CommandPtr &command : queued) {
        int result = command->start(*command);
        if (result == pending) {
            still.push_back(command);
        } else {
            command->finish(result);
        }
    }
    {
        std::lock_guard<std::mutex> guard(rt->queueLock);
        rt->polled.insert(rt->polled.end(), still.begin(), still.end());
        rt->inHand.clear();
    }

    if (rt->stallWindow && !rt->busy.load()) {
        rt->stallWindow = false;
        rt->lastLoadBlockUs = hostStallWindowEnd();
        rt->longestLoadBlockUs = std::max(rt->longestLoadBlockUs, rt->lastLoadBlockUs);
        rt->loadsMeasured++;
    }

    flushLanes(rt);
    pollJoins(rt);
    pollWidgets(rt);

    pushViewChanges(rt);
    const uint64_t now = monotonicMillis();
    if (now >= rt->nextHashMs) {
        rt->nextHashMs = now + 100;
        pollViews(rt);
    }
}

void onReady(void)
{
    anton_runtime *rt = current;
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
    anton_runtime *rt = current;
    hostLogf("host: the firmware asked for a reset: the runtime stops (ANTON_EDEAD)");
    if (rt) {
        rt->dead = true;
        failAll(rt, ANTON_EDEAD, "the firmware asked for a reset: the runtime has stopped");
        rt->bootChanged.notify_all();
    }
    for (;;) {
        pause();
    }
}

void firmwareThread(anton_runtime *rt)
{
    RuntimeHooks hooks;
    hooks.betweenPasses = betweenPasses;
    hooks.ready = onReady;
    runtimeRunFirmware(hooks);
    rt->threadEnded = true;
    rt->bootChanged.notify_all();
}

/* --- calls --- */

int submit(anton_runtime *rt, const CommandPtr &command, int timeoutMs)
{
    /* a call that waits for the firmware thread: never from a real-time
     * thread (a JACK process callback, an LV2 run(): T0) */
    hostRealtimeGuard("a library call into the firmware");
    if (rt->dead || quitRequested) {
        if (command->done) {
            command->done(ANTON_EDEAD);
        }
        return fail(ANTON_EDEAD, "the runtime has stopped");
    }
    {
        std::lock_guard<std::mutex> guard(rt->queueLock);
        rt->queue.push_back(command);
    }
    if (timeoutMs == 0) {
        return ANTON_OK;
    }
    std::unique_lock<std::mutex> guard(command->lock);
    auto answered = [&] { return command->finished; };
    if (timeoutMs < 0) {
        command->answered.wait(guard, answered);
    } else if (!command->answered.wait_for(guard, std::chrono::milliseconds(timeoutMs),
                                           answered)) {
        return fail(ANTON_ETIMEDOUT, "no answer within " + std::to_string(timeoutMs) + " ms");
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

int checkRuntime(anton_runtime *rt)
{
    if (!rt || rt != current.load()) {
        return fail(ANTON_EINVAL, "no runtime");
    }
    if (rt->dead) {
        return fail(ANTON_EDEAD, "the runtime has stopped");
    }
    return ANTON_OK;
}

int checkSource(anton_runtime *rt, int slot)
{
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (slot < 0 || slot > 71) {
        return fail(ANTON_EINVAL, "slots are 0-71");
    }
    std::lock_guard<std::mutex> guard(rt->sourceLock);
    Source *source = findSource(rt, slot);
    if (!source || !source->loaded) {
        return fail(ANTON_ENOSOURCE, "no source in slot " + std::to_string(slot));
    }
    return ANTON_OK;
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
int withOutput(anton_runtime *rt, const CommandPtr &c, char **json, int timeoutMs)
{
    if (!json) {
        return fail(ANTON_EINVAL, "no place for the result");
    }
    *json = nullptr;
    if (timeoutMs == 0) {
        return fail(ANTON_EINVAL, "a call that hands back data waits: timeout_ms 0 is refused");
    }
    int result = submit(rt, c, timeoutMs);
    if (result != ANTON_OK) {
        return result;
    }
    std::lock_guard<std::mutex> guard(c->lock);
    *json = duplicate(c->output);
    return *json ? ANTON_OK : fail(ANTON_ENOMEM, "out of memory");
}

std::string slotFileStem(int slot)
{
    char name[32];
    snprintf(name, sizeof name, "ctrlv2/p%03d", slot);
    return name;
}

const char *const presetExtensions[] = { ".epr", ".lua", ".json", ".prf" };

/* the staging card (anton_source_load's and anton_state_set's files, written
 * on the caller's thread before the slot's old context ends): emptied */
void clearStage(anton_runtime *rt)
{
    const std::string dir = rt->stage + "/ctrlv2";
    for (const std::string &sub : { dir + "/host", dir }) {
        if (DIR *d = opendir(sub.c_str())) {
            while (dirent *entry = readdir(d)) {
                if (entry->d_name[0] != '.') {
                    unlink((sub + "/" + entry->d_name).c_str());
                }
            }
            closedir(d);
        }
    }
    mkdir(rt->stage.c_str(), 0755);
    mkdir(dir.c_str(), 0755);
}

/* firmware thread: the staged files of slot into the card (its old context
 * has ended). everything: a state's (a file it has not is removed from the
 * card, its values file kept for the load: *mapFile); else a load's (the
 * preset and its script; the slot's data and performance stay) */
void installStaged(anton_runtime *rt, int slot, bool everything, std::string *mapFile)
{
    const std::string stem = slotFileStem(slot);
    for (const char *extension : presetExtensions) {
        const bool data = strcmp(extension, ".json") == 0 || strcmp(extension, ".prf") == 0;
        const std::string from = rt->stage + "/" + stem + extension;
        const std::string to = rt->card + "/" + stem + extension;
        struct stat info;
        if (stat(from.c_str(), &info) == 0) {
            rename(from.c_str(), to.c_str());
        } else if (everything || !data) {
            unlink(to.c_str());
        }
    }
    if (mapFile) {
        mapFile->clear();
        char name[64];
        snprintf(name, sizeof name, "ctrlv2/host/restore-p%03d.map", slot);
        const std::string from = rt->stage + "/" + name;
        const std::string hostDir = rt->card + "/ctrlv2/host";
        mkdir(hostDir.c_str(), 0755);
        struct stat info;
        if (stat(from.c_str(), &info) == 0 && rename(from.c_str(), (rt->card + "/" + name).c_str()) == 0) {
            *mapFile = name;
        }
    }
}

#ifdef HOST_WITH_JACK
/* firmware thread: the JACK client of slot as asked (none for an empty
 * name); "" when done, or what went wrong. The routing (slots[].jack) is
 * changed before a client stops and after one has started. */
std::string setJackClient(anton_runtime *rt, int slot, const std::string &jackname, int jackOut)
{
    SlotState &state = rt->slots[slot];
    if (state.jack && state.jack->running() && state.jack->name() == jackname
        && state.jack->options().mainOut == jackOut) {
        return "";
    }
    if (JackMidiClient *old = state.jack) {
        state.jack = nullptr;
        old->stop();
        delete old;
    }
    if (jackname.empty()) {
        return "";
    }
    if (state.hostio) {
        return "slot " + std::to_string(slot) + " has a host-I/O port (anton_hostio_open)";
    }
    if (rt->transport == ANTON_TRANSPORT_JACK) {
        for (const SlotState &other : rt->slots) {
            if (other.hostio) {
                return "host-I/O ports follow the host's transport: a JACK client following "
                       "JACK's too would be a second transport";
            }
        }
    }
    JackMidiOptions options;
    options.clientName = jackname;
    options.transport = rt->transport == ANTON_TRANSPORT_JACK;
    options.clockPort = rt->clockPort;
    options.mainOut = jackOut;
    options.tagged = true;
    options.tag = slot + 1;
    options.ctrlIn = false;
    JackMidiClient *client = new JackMidiClient;
    if (!client->start(options)) {
        delete client;
        return "the JACK client \"" + jackname
               + "\" could not be made (no JACK server, or the name is taken; see the log)";
    }
    state.jack = client;
    syncNotes(state);
    return "";
}
#endif

/* firmware thread: a source's record and routing gone */
void forgetSource(anton_runtime *rt, int slot)
{
#ifdef HOST_WITH_JACK
    setJackClient(rt, slot, "", 0);
#endif
    /* a detail shown is closed with its source */
    if (rt->slots[slot].reportedDetail > 0) {
        pushView(rt, slot, ANTON_VIEW_OVERLAY, rt->slots[slot].reportedDetail, 0);
    }
    anton_hostio *hostio = rt->slots[slot].hostio;
    void *noteOutRing = rt->slots[slot].noteOutRing;
    void *noteInRing = rt->slots[slot].noteInRing;
    rt->slots[slot] = SlotState();
    rt->slots[slot].hostio = hostio;
    rt->slots[slot].noteOutRing = noteOutRing;
    rt->slots[slot].noteInRing = noteInRing;
    syncNotes(rt->slots[slot]);
    hostSetPortMap(slot + 1, nullptr);
    dropWidgets(rt, slot);
    {
        std::lock_guard<std::mutex> guard(rt->sourceLock);
        if (Source *source = findSource(rt, slot)) {
            *source = Source();
        }
    }
    dropLanes(rt, slot);
}

/* firmware thread: a load or restore that failed leaves no source in the
 * slot: its preset ends, its files leave the card */
void abandonSlot(anton_runtime *rt, int slot)
{
    hostRequestMapRestore(slot + 1, "");
    if (hostShownSlot() != slot + 1) {
        hostSlotReplaced(slot + 1);
    }
    const std::string stem = rt->card + "/" + slotFileStem(slot);
    for (const char *extension : presetExtensions) {
        unlink((stem + extension).c_str());
    }
    hostSlotReplaced(slot + 1);
    forgetSource(rt, slot);
}

/* the phases of a command that changes what a slot holds: the screen moved
 * off the slot first (to the park), the slot's old context ended, then the
 * command's own step */
enum Phase { phaseStart = 0, phaseParking, phaseLoading, phaseSettling };

/* firmware thread: true when the screen is off the slot (or is moving off:
 * then the command polls until it is) */
bool screenOffSlot(Command &self)
{
    if (hostShownSlot() != self.slot + 1) {
        return true;
    }
    if (self.phase != phaseParking) {
        self.phase = phaseParking;
        self.phaseMs = monotonicMillis();
        hostSwitchPreset(self.park);
    }
    return false;
}

/* firmware thread: the slot loaded as a pinned context (its old context
 * ended first); false when refused */
bool pinSlot(Command &self)
{
    hostSlotReplaced(self.slot + 1);
    self.loadsBefore = hostPresetLoads(self.slot + 1);
    /* the shared transport's clock waits for its join (or the next Start
     * or Continue that reaches every context) */
    anton_runtime *rt = current;
    if (rt && rt->transport == ANTON_TRANSPORT_JACK) {
        hostMidiInWaitForTransport(self.slot + 1);
    }
    self.phase = phaseLoading;
    self.phaseMs = monotonicMillis();
    return hostPin(self.slot + 1);
}

/* firmware thread: the pinned load has run its onReady (ANTON_OK), is still
 * coming (pending), or failed */
int loaded(Command &self, anton_runtime *rt)
{
    const unsigned loads = hostPresetLoads(self.slot + 1);
    const uint64_t elapsed = monotonicMillis() - self.phaseMs;
    if (loads != self.loadsBefore && hostSlotRunning(self.slot + 1)) {
        return ANTON_OK;
    }
    if ((loads == self.loadsBefore && elapsed > 5000) || elapsed > 60000) {
        return self.failWith(ANTON_EIO, "the preset did not load (see the log)");
    }
    return pending;
}

/* the card's presets of an earlier life of the instance: gone (the sources
 * are loaded each time; the firmware's screen comes up on an empty slot) */
void clearCardPresets(const std::string &card)
{
    const std::string dir = card + "/ctrlv2";
    DIR *d = opendir(dir.c_str());
    if (!d) {
        return;
    }
    while (dirent *entry = readdir(d)) {
        const char *name = entry->d_name;
        const size_t length = strlen(name);
        if (name[0] == 'p' && length >= 6 && isdigit((unsigned char)name[1])
            && isdigit((unsigned char)name[2]) && isdigit((unsigned char)name[3])
            && name[4] == '.') {
            unlink((dir + "/" + name).c_str());
        }
    }
    closedir(d);
}

} // namespace

/* ------------------------------------------------------------------------ */

ANTON_EXPORT void anton_options_init(anton_options *options)
{
    if (!options) {
        return;
    }
    memset(options, 0, sizeof *options);
    options->struct_size = sizeof *options;
    options->transport = ANTON_TRANSPORT_JACK;
    options->lane_rate = 200;
    options->model = "mk2";
    options->clock_port = ANTON_PORT_DIN1;
    options->timeout_ms = 30000;
    options->widget_op_cap = 4096;
    options->widget_rate = 30;
    options->paint_purity = ANTON_PAINT_PURITY_WARN;
    options->lua_watchdog_ms = 250;
    options->view_coalesce_ms = 5;
}

ANTON_EXPORT int anton_api_version(void)
{
    return ANTON_API_VERSION;
}

ANTON_EXPORT int anton_abi_version(void)
{
    return ANTON_ABI_VERSION;
}

ANTON_EXPORT const char *anton_version(void)
{
    return "0.3.0 (" ANTON_BUILD_DESCRIPTION ")";
}

ANTON_EXPORT int anton_last_error(anton_runtime *, char *buf, int len)
{
    if (buf && len > 0) {
        snprintf(buf, (size_t)len, "%s", lastError.c_str());
    }
    return (int)lastError.size();
}

ANTON_EXPORT void anton_free(void *p)
{
    free(p);
}

/* A process that ends without anton_destroy (zynthian killed by a signal it
 * exits on, or exiting without the call): the runtime is destroyed before
 * the library's static objects are (the input queue, the log, the maps the
 * firmware thread still uses). atexit handlers run in the reverse order of
 * their registration and after the statics constructed before them are
 * registered for destruction, so one registered at the first anton_create
 * runs first. Not from the firmware thread itself (a script's exit there
 * cannot join its own thread). */
static void destroyAtExit()
{
    anton_runtime *rt = current.load();
    if (!rt || std::this_thread::get_id() == rt->firmware.get_id()) {
        return;
    }
    anton_destroy(rt);
}

/* Registered again after each load and restore: the firmware's function-local
 * statics (presetContexts() and others) are made on the firmware thread at
 * their first use, after anton_create, so they are destroyed at exit before
 * a handler registered earlier runs, under the still running firmware thread
 * (a crash in 1 of 10 exits). A handler registered after them runs first.
 * It's idempotent (the second finds no runtime); capped, as every load would
 * add one. */
static void registerExitHook()
{
    static std::atomic<int> registered{ 0 };
    if (registered.fetch_add(1) < 64) {
        atexit(destroyAtExit);
    }
}

ANTON_EXPORT anton_runtime *anton_create(const anton_options *given)
{
    /* (this and every call that handles text: the C locale on the caller's
     * thread for the call, its own put back; a net, hostlocale.h) */
    HostCLocaleScope cLocale;
    anton_options options;
    anton_options_init(&options);
    if (!given || given->struct_size < (int)(offsetof(anton_options, dir) + sizeof(char *))
        || !given->dir || !given->dir[0]) {
        fail(ANTON_EINVAL, "anton_create needs options with struct_size and dir");
        return nullptr;
    }
    memcpy(&options, given,
           (size_t)given->struct_size < sizeof options ? (size_t)given->struct_size
                                                       : sizeof options);
    if (options.transport < ANTON_TRANSPORT_INTERNAL || options.transport > ANTON_TRANSPORT_MIDI) {
        fail(ANTON_EINVAL, "transport: ANTON_TRANSPORT_INTERNAL, _JACK or _MIDI");
        return nullptr;
    }
    if (options.lane_rate == 0) {
        options.lane_rate = 200;
    }
    if (options.lane_lookahead_us < 0 || options.lane_lookahead_us > maxLaneHorizonUs) {
        fail(ANTON_EINVAL, "lane_lookahead_us: 0-100000");
        return nullptr;
    }
    if (options.midi_horizon_us < -1 || options.midi_horizon_us > 100000
        || (options.midi_horizon_us > 0 && options.midi_horizon_us < 1000)) {
        fail(ANTON_EINVAL, "midi_horizon_us: 1000-100000, 0 (the default: a period and 2 ms) "
                           "or -1 (none)");
        return nullptr;
    }
    if (options.lane_rate < 1 || options.lane_rate > 2000) {
        fail(ANTON_EINVAL, "lane_rate: 1-2000");
        return nullptr;
    }
    if (options.clock_port < 0 || options.clock_port > 4) {
        fail(ANTON_EINVAL, "clock_port: ANTON_PORT_PORT1 .. ANTON_PORT_DIN2");
        return nullptr;
    }
    int model = 2;
    if (options.model && strcmp(options.model, "mk1") == 0) {
        model = 1;
    } else if (options.model && options.model[0] && strcmp(options.model, "mk2") != 0) {
        fail(ANTON_EINVAL, "model: mk1 or mk2");
        return nullptr;
    }
    if (options.timeout_ms == 0) {
        options.timeout_ms = 30000;
    }
    if (options.widget_op_cap == 0) {
        options.widget_op_cap = 4096;
    }
    if (options.widget_op_cap < -1) {
        fail(ANTON_EINVAL, "widget_op_cap: > 0, 0 (the default) or -1 (none)");
        return nullptr;
    }
    if (options.widget_rate == 0) {
        options.widget_rate = 30;
    }
    if (options.view_coalesce_ms == 0) {
        options.view_coalesce_ms = 5;
    }
    if (options.view_coalesce_ms < -1 || options.view_coalesce_ms > 1000) {
        fail(ANTON_EINVAL, "view_coalesce_ms: 1-1000, 0 (the default: 5) or -1 (none)");
        return nullptr;
    }
    if (options.lua_watchdog_ms == 0) {
        options.lua_watchdog_ms = 250;
    }
    if (options.lua_watchdog_ms < -1 || options.lua_watchdog_ms > 600000) {
        fail(ANTON_EINVAL, "lua_watchdog_ms: 1-600000, 0 (the default: 250) or -1 (off)");
        return nullptr;
    }
    if (options.widget_rate < 1 || options.widget_rate > 240) {
        fail(ANTON_EINVAL, "widget_rate: 1-240");
        return nullptr;
    }
    if (options.paint_purity < ANTON_PAINT_PURITY_OFF
        || options.paint_purity > ANTON_PAINT_PURITY_REFUSE) {
        fail(ANTON_EINVAL, "paint_purity: ANTON_PAINT_PURITY_OFF, _WARN or _REFUSE");
        return nullptr;
    }
    bool never = false;
    if (!everCreated.compare_exchange_strong(never, true)) {
        fail(ANTON_EBUSY, "one runtime per process, created once (the firmware is global state)");
        return nullptr;
    }

    anton_runtime *rt = new anton_runtime;
    for (anton_lane_reader &reader : rt->readers) {
        reader.rt = rt;
    }
    rt->readers[0].open = true; /* the default reader, from the ring's start */
    rt->readers[0].pending.reset(new PendingRecord[pendingCapacity]);
    rt->readers[0].horizonUs.store(options.lane_lookahead_us, std::memory_order_relaxed);
    runtimeSetLaneLookahead((uint32_t)options.lane_lookahead_us);
    hostSetMidiHorizon(options.midi_horizon_us);
    rt->dir = options.dir;
    while (rt->dir.size() > 1 && rt->dir.back() == '/') {
        rt->dir.pop_back();
    }
    if (mkdir(rt->dir.c_str(), 0755) != 0 && errno != EEXIST) {
        fail(ANTON_EIO, rt->dir + ": " + strerror(errno));
        delete rt;
        return nullptr;
    }
    rt->card = rt->dir + "/card";
    rt->eeprom = rt->card + ".eeprom";
    rt->stage = rt->dir + "/stage";
    rt->transport = options.transport;
    rt->laneRate = options.lane_rate;
    rt->clockPort = options.clock_port;
    rt->logTrace = options.log_trace != 0;
    rt->widgetOpCap = options.widget_op_cap < 0 ? 0 : options.widget_op_cap;
    rt->widgetIntervalMs = 1000 / options.widget_rate;
    rt->viewCoalesceUs = options.view_coalesce_ms < 0 ? 0 : 1000 * (uint64_t)options.view_coalesce_ms;
    rt->createdMs = monotonicMillis();
    clearCardPresets(rt->card);

    current = rt;
    static std::once_flag exitHook;
    std::call_once(exitHook, [] { registerExitHook(); });
    hostSetLogSink(logSink);
    hostCardSetRoot(rt->card.c_str());
    hostEepromSetFile(rt->eeprom.c_str());
    hostSetRamModel(HostRamModel::Unlimited);
    hostSetControllerModel(model);
    hostSetRestartHandler(onRestart);
    /* the setters' marks (pushViewChanges); left installed after
     * anton_destroy (viewMark finds no runtime then) */
    hostSetViewMark(viewMark);
    /* a preset's commands.run("reboot") or "sleep" refused: they would end
     * or stall every source in the caller's process */
    /* test only (tests/anton_test.py test_power_commands): allowed,
     * for a reset in the middle of a load */
    const char *power = getenv("ANTON_TEST_POWER_COMMANDS");
    hostSetPowerCommands(power && strcmp(power, "1") == 0);
    hostSetWidgetRepaintHook(widgetRepaintHook);
    hostSetPaintPurity(options.paint_purity);
    /* before any Lua state is made: the states get its hook when made */
    hostSetLuaWatchdog(options.lua_watchdog_ms < 0 ? 0 : (uint32_t)options.lua_watchdog_ms);
    /* the sources are pinned; nothing else is ever shown but the park */
    hostSetMaxSuspended(0);
    midiDropClockIn = options.transport != ANTON_TRANSPORT_MIDI;
    /* test only (tests/anton_test.py, the reset path): Electra
     * SysEx on a source's Port 1/2 in reaches the firmware's SysEx API */
    const char *through = getenv("ANTON_TEST_SYSEX_THROUGH");
    midiTaggedSysexThrough = through && strcmp(through, "1") == 0;
    hostMidiStart();
    midiAddOutputTap(outputTap, expressionTap);
    midiSetTimedTap(timedTap, timedPeriodTap);
    runtimeAddPipeTap(pipeTap);
    runtimeSetSlotOutputs(slotOutputs);
    runtimeSetPipeRecordTap(recordTap);
    hostLogf("host: anton %s: card %s, eeprom %s", anton_version(), rt->card.c_str(),
             rt->eeprom.c_str());

    rt->firmware = hostThread(firmwareThread, rt);

    std::unique_lock<std::mutex> guard(rt->bootLock);
    bool up = rt->bootChanged.wait_for(guard, std::chrono::milliseconds(options.timeout_ms > 0
                                                                            ? options.timeout_ms
                                                                            : 1 << 30),
                                       [&] { return rt->booted || rt->dead || rt->threadEnded; });
    guard.unlock();
    if (!up || !rt->booted) {
        fail(rt->dead ? ANTON_EDEAD : ANTON_ETIMEDOUT,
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

ANTON_EXPORT void anton_destroy(anton_runtime *rt)
{
    HostCLocaleScope cLocale;
    if (!rt || rt != current.load()) {
        return;
    }
    /* the host-I/O ports: nothing sent to them any more; they stay (a
     * host's audio thread may still run their cycles: anton_hostio_close
     * frees them) */
    if (!rt->dead) {
        CommandPtr c = command([rt](Command &) {
            for (SlotState &state : rt->slots) {
                if (state.hostio) {
                    state.hostio->rt = nullptr;
                    state.hostio = nullptr;
                }
            }
            return ANTON_OK;
        });
        submit(rt, c, 5000);
    }
#ifdef HOST_WITH_JACK
    /* the JACK clients first, on the firmware thread (its tap sends to
     * them) */
    if (!rt->dead) {
        CommandPtr c = command([rt](Command &) {
            for (int slot = 0; slot < 72; slot++) {
                setJackClient(rt, slot, "", 0);
            }
            return ANTON_OK;
        });
        submit(rt, c, 5000);
    }
#endif
    quitRequested = true;
    /* a reset parks the firmware thread for good (onRestart): not joined */
    const bool dead = rt->dead;
    if (dead) {
        rt->firmware.detach();
    } else {
        rt->firmware.join();
    }
#ifdef HOST_WITH_JACK
    /* what the command above did not get to (it timed out), and every
     * client of a dead runtime: its parked firmware thread sends nothing
     * more and never touches them again, so they are closed from here (the
     * JACK clients must not outlive the runtime in zynthian's process) */
    for (SlotState &state : rt->slots) {
        if (JackMidiClient *client = state.jack) {
            state.jack = nullptr;
            client->stop();
            delete client;
        }
    }
#endif
    failAll(rt, ANTON_EDEAD, "the runtime has been destroyed");
    hostSetLogSink(dropLog);
    current = nullptr;
    /* a parked firmware thread (a reset) may still read it: kept */
    if (!dead) {
        delete rt;
    }
}

/* --- sources --- */

ANTON_EXPORT int anton_source_load(anton_runtime *rt, int slot, const char *epr_path,
                             const char *lua_path, const char *jackname, int jack_out,
                             int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (slot < 0 || slot > 71 || !epr_path || !epr_path[0]) {
        return fail(ANTON_EINVAL, "anton_source_load: slot 0-71 and a preset");
    }
    if (jack_out < ANTON_JACK_OUT_MERGE || jack_out > ANTON_PORT_DIN2) {
        return fail(ANTON_EINVAL, "jack_out: ANTON_PORT_* or ANTON_JACK_OUT_MERGE");
    }
    const std::string name = jackname ? jackname : "";
#ifndef HOST_WITH_JACK
    if (!name.empty()) {
        return fail(ANTON_EJACK, "built without JACK");
    }
#endif
    bool idle = false;
    if (!rt->busy.compare_exchange_strong(idle, true)) {
        return fail(ANTON_EBUSY, "a load, an unload or a state restore is under way");
    }
    {
        std::lock_guard<std::mutex> guard(rt->sourceLock);
        int used = 0;
        for (const Source &source : rt->sources) {
            used += source.used ? 1 : 0;
            if (source.used && source.slot != slot && !name.empty() && source.jackname == name) {
                rt->busy = false;
                return fail(ANTON_EJACK, "the JACK name \"" + name + "\" is slot "
                                          + std::to_string(source.slot) + "'s");
            }
        }
        if (!findSource(rt, slot) && used >= maxSources) {
            rt->busy = false;
            return fail(ANTON_EBUSY, "16 sources run already (the firmware's limit)");
        }
    }
    /* the files, checked (presetfiles.cpp, as tools/load_preset.py does),
     * here on the caller's thread into the staging card: the firmware
     * thread moves them into the card once the slot's old preset has
     * ended */
    clearStage(rt);
    static const char *const layoutNames[] = { "auto", "mk2", "mini" };
    std::string problemText = loadPreset(epr_path, slot + 1, lua_path ? lua_path : "", rt->stage,
                                         "", layoutNames[rt->layouts[slot].load()]);
    if (!problemText.empty()) {
        rt->busy = false;
        return fail(ANTON_EIO, problemText);
    }
    const int park = parkSlot(rt, slot);
    CommandPtr c = command([rt, slot, name, jack_out, park](Command &self) {
        self.slot = slot;
        self.park = park;
        self.startedMs = monotonicMillis();
        /* the record, the client before the preset starts */
        {
            std::lock_guard<std::mutex> guard(rt->sourceLock);
            Source *source = findSource(rt, slot);
            if (!source) {
                for (Source &free : rt->sources) {
                    if (!free.used) {
                        source = &free;
                        break;
                    }
                }
            }
            if (!source) {
                return self.failWith(ANTON_EBUSY, "16 sources run already");
            }
            source->used = true;
            source->loaded = false;
            source->slot = slot;
            source->jackname = name;
            source->jackOut = jack_out;
        }
        rt->slots[slot].source = true;
        /* the default map from jack_out (the devices' port once loaded); a
         * map the host gave stays */
        rt->slots[slot].jackOut = jack_out;
        rt->slots[slot].devicePorts = -2;
        applyPortMap(rt, slot);
#ifdef HOST_WITH_JACK
        std::string jack = setJackClient(rt, slot, name, jack_out);
        if (!jack.empty()) {
            return self.failWith(ANTON_EJACK, jack);
        }
#endif
        return self.poll(self);
    });
    c->poll = [rt](Command &self) {
        if (self.phase <= phaseParking) {
            if (!screenOffSlot(self)) {
                if (monotonicMillis() - self.phaseMs > 10000) {
                    return self.failWith(ANTON_EIO, "the screen did not leave the slot");
                }
                return pending;
            }
            /* the old preset ends (its onExit may persist), then the new
             * files, then the new preset */
            hostSlotReplaced(self.slot + 1);
            /* the old preset's lanes go with it: the ring and anton_lanes
             * speak of the new one only */
            dropLanes(rt, self.slot);
            installStaged(rt, self.slot, false, nullptr);
            hostRequestMapRestore(self.slot + 1, "");
            rt->slots[self.slot].readyLoads = hostPresetLoads(self.slot + 1);
            if (!pinSlot(self)) {
                return self.failWith(ANTON_EIO, "the preset could not be loaded (see the log)");
            }
            return pending;
        }
        int result = loaded(self, rt);
        if (result == ANTON_OK) {
            /* the default from its devices now, the overlays relabelled */
            applyPortMap(rt, self.slot);
            std::lock_guard<std::mutex> guard(rt->sourceLock);
            if (Source *source = findSource(rt, self.slot)) {
                source->loaded = true;
            }
        }
        return result;
    };
    c->done = [rt, slot](int result) {
        /* no source in the slot after a failed load (a dead runtime's
         * thread is not the firmware's: nothing touched) */
        if (result != ANTON_OK && result != ANTON_EDEAD) {
            abandonSlot(rt, slot);
        } else if (result == ANTON_OK) {
            registerExitHook();
        }
        rt->busy = false;
    };
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_source_unload(anton_runtime *rt, int slot, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    bool idle = false;
    if (!rt->busy.compare_exchange_strong(idle, true)) {
        return fail(ANTON_EBUSY, "a load, an unload or a state restore is under way");
    }
    const int park = parkSlot(rt, slot);
    CommandPtr c = command([rt, slot, park](Command &self) {
        self.slot = slot;
        self.park = park;
        self.startedMs = monotonicMillis();
        {
            std::lock_guard<std::mutex> guard(rt->sourceLock);
            if (Source *source = findSource(rt, slot)) {
                source->loaded = false;
            }
        }
        return self.poll(self);
    });
    c->poll = [rt](Command &self) {
        if (self.phase <= phaseParking) {
            if (!screenOffSlot(self)) {
                if (monotonicMillis() - self.phaseMs > 10000) {
                    return self.failWith(ANTON_EIO, "the screen did not leave the slot");
                }
                return pending;
            }
            /* the preset ends (onExit, its sounding notes ended), then its
             * files leave the card */
            hostSlotReplaced(self.slot + 1);
            const std::string stem = rt->card + "/" + slotFileStem(self.slot);
            for (const char *extension : presetExtensions) {
                unlink((stem + extension).c_str());
            }
            hostRequestMapRestore(self.slot + 1, "");
            hostSlotReplaced(self.slot + 1);
            self.phase = phaseSettling;
            self.phaseMs = monotonicMillis();
            return pending;
        }
        /* what it sent last out of its JACK client, then the client goes */
        if (monotonicMillis() - self.phaseMs < 60) {
            return pending;
        }
        forgetSource(rt, self.slot);
        return ANTON_OK;
    };
    c->done = [rt](int) { rt->busy = false; };
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_source_foreground(anton_runtime *rt, int slot, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = slot == -1 ? checkRuntime(rt) : checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    const int target = slot == -1 ? parkSlot(rt, -1) : slot + 1;
    CommandPtr c = command([target](Command &self) {
        self.startedMs = monotonicMillis();
        if (hostShownSlot() != target && !hostSwitchPreset(target)) {
            return self.failWith(ANTON_EREFUSED, "the firmware cannot switch presets yet");
        }
        return self.poll(self);
    });
    const bool park = slot == -1;
    c->poll = [target, park](Command &self) {
        if (hostShownSlot() == target && (park || hostSlotRunning(target))) {
            return ANTON_OK;
        }
        if (monotonicMillis() - self.startedMs > 10000) {
            return self.failWith(ANTON_EIO, "the screen did not change");
        }
        return pending;
    };
    return submit(rt, c, timeout_ms);
}

/* --- the port map (API 10) --- */

ANTON_EXPORT int anton_source_ports(anton_runtime *rt, int slot, const char *json, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    PortMap map;
    std::string why;
    const PortMapResult parsed = parsePortMap(json, &map, &why);
    if (parsed != PortMapOk) {
        hostLogf("host: slot %d: the port map is refused: %s", slot, why.c_str());
        return fail(parsed == PortMapDoubled ? ANTON_EREFUSED : ANTON_EINVAL, why);
    }
    CommandPtr c = command([rt, slot, map](Command &self) {
        SlotState &state = rt->slots[slot];
        if (!state.source) {
            return self.failWith(ANTON_ENOSOURCE, "no source in slot " + std::to_string(slot));
        }
        state.map = map;
        state.devicePorts = -2;
        applyPortMap(rt, slot);
        hostLogf("host: slot %d: port map %s: %s%s", slot, map.given ? "set" : "the default",
                 describePortRoutes(state.route).c_str(), map.merge ? " (merge)" : "");
        return ANTON_OK;
    });
    return submit(rt, c, timeout_ms);
}

/* --- the note rings (API 22; docs/note-ids-plan.md N1, N2) --- */

/* a cycle's note figures as JSON members (a leading comma) */
std::string noteCycleJson(const MidiCycleStats &stats)
{
    char text[1024];
    snprintf(text, sizeof text,
             ",\"idsIn\":%llu,\"expressionPlaced\":%llu,\"expressionDropped\":%llu,"
             "\"expressionOrphaned\":%llu,"
             "\"ring\":{\"attached\":%s,\"records\":%llu,\"dropped\":%llu,\"noReader\":%llu,"
             "\"evicted\":%llu,\"expressions\":%llu,\"clamped\":%llu,\"waited\":%llu,"
             "\"unmatched\":%llu,\"ended\":%llu}",
             (unsigned long long)stats.idsIn, (unsigned long long)stats.expressionPlaced,
             (unsigned long long)stats.expressionDropped,
             (unsigned long long)stats.expressionOrphaned, stats.ringAttached ? "true" : "false",
             (unsigned long long)stats.ringRecords, (unsigned long long)stats.ringDropped,
             (unsigned long long)stats.ringNoReader, (unsigned long long)stats.ringEvicted,
             (unsigned long long)stats.ringExpressions, (unsigned long long)stats.ringClamped,
             (unsigned long long)stats.ringWaited, (unsigned long long)stats.ringUnmatched,
             (unsigned long long)stats.ringEnded);
    std::string out = text;
    /* the ring read (N2) */
    snprintf(text, sizeof text,
             ",\"ringIn\":{\"attached\":%s,\"live\":%s,\"records\":%llu,\"stale\":%llu,"
             "\"duplicates\":%llu,\"portOnly\":%llu,\"skipped\":%llu,\"resumes\":%llu,"
             "\"refused\":%llu,\"detaches\":%llu,\"expressions\":%llu,\"unknown\":%llu}",
             stats.ringInAttached ? "true" : "false", stats.ringInLive ? "true" : "false",
             (unsigned long long)stats.ringInRecords, (unsigned long long)stats.ringInStale,
             (unsigned long long)stats.ringInDuplicates, (unsigned long long)stats.ringInPortOnly,
             (unsigned long long)stats.ringInSkipped, (unsigned long long)stats.ringInResumes,
             (unsigned long long)stats.ringInRefused, (unsigned long long)stats.ringInDetaches,
             (unsigned long long)stats.ringInExpressions, (unsigned long long)stats.ringInUnknown);
    out += text;
    /* MPE (API 24): the input stage's decoding, the outputs' encoding */
    snprintf(text, sizeof text,
             ",\"mpe\":{\"in\":{\"expressions\":%llu,\"zoneChanges\":%llu,"
             "\"zones\":[%d,%d,%d,%d,%d],\"marked\":%llu},\"out\":{\"active\":%u,\"notes\":%llu,\"steals\":%llu,"
             "\"setups\":%llu,\"expressions\":%llu,\"unmatched\":%llu,\"ends\":%llu,"
             "\"freed\":%llu,\"dropped\":%llu,\"waited\":%llu}}",
             (unsigned long long)stats.mpeExpressionsIn, (unsigned long long)stats.mpeZoneChanges,
             stats.mpeZones[0], stats.mpeZones[1], stats.mpeZones[2], stats.mpeZones[3],
             stats.mpeZones[4], (unsigned long long)stats.mpeMarked, stats.mpeActive, (unsigned long long)stats.mpeNotes,
             (unsigned long long)stats.mpeSteals, (unsigned long long)stats.mpeSetups,
             (unsigned long long)stats.mpeExpressionsOut, (unsigned long long)stats.mpeUnmatched,
             (unsigned long long)stats.mpeEnds, (unsigned long long)stats.mpeFreed,
             (unsigned long long)stats.mpeDropped, (unsigned long long)stats.mpeWaited);
    out += text;
    /* (API 27) one note on per id, the parents followed */
    snprintf(text, sizeof text,
             ",\"dedupe\":{\"ons\":%llu,\"offs\":%llu,\"expressions\":%llu,\"evicted\":%llu},"
             "\"follow\":{\"parents\":%llu,\"evicted\":%llu,\"children\":%llu,\"full\":%llu,"
             "\"starts\":%llu,\"passed\":%llu,\"overflow\":%llu,\"sounding\":%d,"
             "\"soundingChildren\":%d,\"afterEnd\":%llu,\"afterEndOffs\":%llu,"
             "\"wide\":%llu,\"wideEvicted\":%llu}",
             (unsigned long long)stats.dupOns, (unsigned long long)stats.dupOffs,
             (unsigned long long)stats.dupExpressions, (unsigned long long)stats.dupEvicted,
             (unsigned long long)stats.followParents, (unsigned long long)stats.followEvicted,
             (unsigned long long)stats.followChildren, (unsigned long long)stats.followFull,
             (unsigned long long)stats.followStarts, (unsigned long long)stats.followPassed,
             (unsigned long long)stats.followOverflow, stats.followSounding,
             stats.followSoundingChildren, (unsigned long long)stats.followAfterEnd,
             (unsigned long long)stats.followAfterEndOffs, (unsigned long long)stats.followWide,
             (unsigned long long)stats.followGroupsEvicted);
    return out + text;
}

ANTON_EXPORT int anton_source_note_rings(anton_runtime *rt, int slot, void *out_ring,
                                         void *in_ring)
{
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (slot < 0 || slot >= 72) {
        return fail(ANTON_EINVAL, "slot " + std::to_string(slot) + " is not 0-71");
    }
    for (void *ring : { out_ring, in_ring }) {
        const zynring *r = (const zynring *)ring;
        if (r && zynring_check(r, ZYNRING_VERSION, sizeof(zynring_midi)) != 0) {
            return fail(ANTON_EINVAL, "not a zynring v2 ring of zynring_midi records (magic, "
                                      "version 2, record size 32, a capacity a power of 2)");
        }
    }
    CommandPtr c = command([rt, slot, out_ring, in_ring](Command &self) {
        SlotState &state = rt->slots[slot];
        state.noteOutRing = out_ring;
        state.noteInRing = in_ring;
        syncNotes(state);
        hostLogf("host: slot %d: note rings: out %s, in %s", slot, out_ring ? "attached" : "none",
                 in_ring ? "attached" : "none");
        return ANTON_OK;
    });
    return submit(rt, c, 5000);
}

ANTON_EXPORT int anton_source_layout(anton_runtime *rt, int slot, const char *layout)
{
    HostCLocaleScope cLocale;
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (slot < 0 || slot > 71) {
        return fail(ANTON_EINVAL, "anton_source_layout: slot 0-71");
    }
    int chosen;
    if (!layout || !layout[0] || strcmp(layout, "auto") == 0) {
        chosen = 0;
    } else if (strcmp(layout, "mk2") == 0) {
        chosen = 1;
    } else if (strcmp(layout, "mini") == 0) {
        chosen = 2;
    } else {
        return fail(ANTON_EINVAL, "anton_source_layout: \"auto\", \"mk2\" or \"mini\"");
    }
    rt->layouts[slot] = chosen;
    return ANTON_OK;
}

/* --- page views and input --- */

ANTON_EXPORT int anton_page_view(anton_runtime *rt, int slot, int page, char **json, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (page < 0 || page > 255) {
        return fail(ANTON_EINVAL, "page: 0 (the current one) or 1-255");
    }
    CommandPtr c = command([slot, page](Command &self) {
        std::string view;
        if (!hostPageView(slot + 1, page, &view)) {
            return self.failWith(ANTON_EREFUSED, page ? "no page " + std::to_string(page)
                                                   : std::string("no preset in the slot"));
        }
        std::lock_guard<std::mutex> guard(self.lock);
        self.output = view;
        return ANTON_OK;
    });
    return withOutput(rt, c, json, timeout_ms);
}

ANTON_EXPORT int anton_pages(anton_runtime *rt, int slot, char **json, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    CommandPtr c = command([slot](Command &self) {
        std::string pages;
        if (!hostPages(slot + 1, &pages)) {
            return self.failWith(ANTON_EREFUSED, "no preset in the slot");
        }
        std::lock_guard<std::mutex> guard(self.lock);
        self.output = pages;
        return ANTON_OK;
    });
    return withOutput(rt, c, json, timeout_ms);
}

static int valueChange(anton_runtime *rt, int slot, int control, const char *value_id, int kind,
                       int amount, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control <= 0 || control >= 0x4000) {
        return fail(ANTON_EINVAL, "control ids are 1-16383");
    }
    const std::string valueId = value_id ? value_id : "";
    CommandPtr c = command([slot, control, valueId, kind, amount](Command &self) {
        if (!hostSurfaceSetValue(slot + 1, control, valueId.empty() ? nullptr : valueId.c_str(),
                                 kind, amount)) {
            const std::string what = "control " + std::to_string(control)
                                     + (valueId.empty() ? "" : " value " + valueId);
            hostLogf("host: anton: slot %d %s refused", slot, what.c_str());
            return self.failWith(ANTON_EREFUSED,
                                 what + ": no such control or value, or the change means "
                                        "nothing to it");
        }
        return ANTON_OK;
    });
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_set_value(anton_runtime *rt, int slot, int control, const char *value_id,
                           double display_value, int timeout_ms)
{
    HostCLocaleScope cLocale;
    if (!isfinite(display_value) || fabs(display_value) > 2e9) {
        return fail(ANTON_EINVAL, "display_value out of range");
    }
    return valueChange(rt, slot, control, value_id, 0, (int)lround(display_value), timeout_ms);
}

ANTON_EXPORT int anton_step_value(anton_runtime *rt, int slot, int control, const char *value_id,
                            int steps, int timeout_ms)
{
    HostCLocaleScope cLocale;
    return valueChange(rt, slot, control, value_id, 1, steps, timeout_ms);
}

ANTON_EXPORT int anton_reset_value(anton_runtime *rt, int slot, int control, const char *value_id,
                             int timeout_ms)
{
    HostCLocaleScope cLocale;
    return valueChange(rt, slot, control, value_id, 2, 0, timeout_ms);
}

ANTON_EXPORT int anton_turn_pot(anton_runtime *rt, int slot, int pot, int delta, int flags,
                          int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (pot < 1 || pot > 12 || delta < -8192 || delta > 8191
        || (flags & ~(ANTON_POT_FINE | ANTON_POT_WITH_TOUCH | ANTON_POT_KNOB_STEPS))) {
        return fail(ANTON_EINVAL, "pot 1-12, delta -8192..8191, flags ANTON_POT_*");
    }
    CommandPtr c = command([slot, pot, delta, flags](Command &self) {
        if (!hostSurfaceTurnPot(slot + 1, pot - 1, delta, flags & ANTON_POT_FINE,
                                flags & ANTON_POT_WITH_TOUCH, flags & ANTON_POT_KNOB_STEPS)) {
            return self.failWith(ANTON_EREFUSED, "the turn was refused");
        }
        return ANTON_OK;
    });
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_touch_pot(anton_runtime *rt, int slot, int pot, int on, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (pot < 1 || pot > 12) {
        return fail(ANTON_EINVAL, "pot 1-12");
    }
    CommandPtr c = command([slot, pot, on](Command &self) {
        if (!hostSurfaceTouchPot(slot + 1, pot - 1, on != 0)) {
            return self.failWith(ANTON_EREFUSED, "the touch was refused");
        }
        return ANTON_OK;
    });
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_switch_pot(anton_runtime *rt, int slot, int pot, int down, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (pot < 1 || pot > 12) {
        return fail(ANTON_EINVAL, "pot 1-12");
    }
    CommandPtr c = command([slot, pot, down](Command &self) {
        if (!hostSurfaceSwitchPot(slot + 1, pot - 1, down != 0)) {
            return self.failWith(ANTON_EREFUSED, "the push was refused");
        }
        return ANTON_OK;
    });
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_switch_control(anton_runtime *rt, int slot, int control, int pot, int down,
                                     int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control <= 0 || control >= 0x4000 || pot < 1 || pot > 12) {
        return fail(ANTON_EINVAL, "control 1-16383, pot 1-12");
    }
    CommandPtr c = command([slot, control, pot, down](Command &self) {
        const int result = hostWidgetSwitch(slot + 1, control, pot - 1, down != 0);
        switch (result) {
            case 0:
                return ANTON_OK;
            case -1:
                return self.failWith(ANTON_EREFUSED, "no control " + std::to_string(control)
                                                      + " in slot " + std::to_string(slot));
            case -3:
                return self.failWith(ANTON_EINVAL, "pot " + std::to_string(pot)
                                                    + " is not one of control "
                                                    + std::to_string(control) + "'s inputs");
            default:
                return self.failWith(ANTON_EREFUSED, "control " + std::to_string(control)
                                                      + " has no switch callback");
        }
    });
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_detail_close(anton_runtime *rt, int slot, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    CommandPtr c = command([slot](Command &self) {
        const int result = hostDetailClose(slot + 1);
        if (result < 0) {
            return self.failWith(ANTON_EREFUSED, "no preset in the slot");
        }
        if (result == 0) {
            return self.failWith(ANTON_EREFUSED, "no detail page shown in slot "
                                                  + std::to_string(slot));
        }
        return ANTON_OK;
    });
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_set_active_value(anton_runtime *rt, int slot, int control, const char *value_id,
                                  int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control <= 0 || control >= 0x4000 || !value_id || !value_id[0]) {
        return fail(ANTON_EINVAL, "control 1-16383 and a value id");
    }
    const std::string valueId = value_id;
    CommandPtr c = command([slot, control, valueId](Command &self) {
        if (!hostSurfaceSetActiveValue(slot + 1, control, valueId.c_str())) {
            return self.failWith(ANTON_EREFUSED, "control " + std::to_string(control) + " value "
                                                  + valueId
                                                  + ": not one of the current page's handles");
        }
        return ANTON_OK;
    });
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_step_active_value(anton_runtime *rt, int slot, int control, int direction,
                                   int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control <= 0 || control >= 0x4000 || direction == 0) {
        return fail(ANTON_EINVAL, "control 1-16383 and a direction");
    }
    CommandPtr c = command([slot, control, direction](Command &self) {
        if (!hostSurfaceStepActiveValue(slot + 1, control, direction)) {
            return self.failWith(ANTON_EREFUSED, "control " + std::to_string(control)
                                                  + ": not a multi-value control of the "
                                                    "current page");
        }
        return ANTON_OK;
    });
    return submit(rt, c, timeout_ms);
}

/* --- rings --- */

/* a ring read of a dead runtime: what is left, then ANTON_EDEAD */
static int deadWhenDrained(anton_runtime *rt, int read)
{
    if (read == 0 && rt->dead.load(std::memory_order_acquire)) {
        return fail(ANTON_EDEAD, "the runtime has stopped (anton_read_log tells why)");
    }
    return read;
}

ANTON_EXPORT int anton_alive(anton_runtime *rt)
{
    if (!rt || rt != current.load(std::memory_order_acquire)) {
        return fail(ANTON_EINVAL, "no runtime");
    }
    return rt->dead.load(std::memory_order_acquire) ? 0 : 1;
}

ANTON_EXPORT int anton_read_values(anton_runtime *rt, anton_value_event *events, int max, int *overflow)
{
    if (!rt || rt != current.load() || (!events && max > 0) || max < 0) {
        return fail(ANTON_EINVAL, "anton_read_values: a runtime and room");
    }
    return deadWhenDrained(rt, rt->values.read(events, max, overflow));
}

ANTON_EXPORT int anton_read_view(anton_runtime *rt, anton_view_event *events, int max, int *overflow)
{
    if (!rt || rt != current.load() || (!events && max > 0) || max < 0) {
        return fail(ANTON_EINVAL, "anton_read_view: a runtime and room");
    }
    return deadWhenDrained(rt, rt->view.read(events, max, overflow));
}

ANTON_EXPORT int anton_read_log(anton_runtime *rt, anton_log_line *lines, int max, int *overflow)
{
    if (!rt || rt != current.load() || (!lines && max > 0) || max < 0) {
        return fail(ANTON_EINVAL, "anton_read_log: a runtime and room");
    }
    return rt->log.read(lines, max, overflow);
}

ANTON_EXPORT int anton_read_lanes(anton_runtime *rt, anton_lane_sample *lanes, int max, int *overflow)
{
    if (!rt || rt != current.load() || (!lanes && max > 0) || max < 0) {
        return fail(ANTON_EINVAL, "anton_read_lanes: a runtime and room");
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
        anton_lane_sample &out = lanes[n++];
        out.seq = lane.seq;
        out.slot = (lane.bank - 1) * 12 + (lane.bankSlot - 1);
        out.value = lane.published;
        copyText(out.name, sizeof out.name, lane.name);
    }
    if (overflow) {
        *overflow = rt->lanesOverflow ? 1 : 0;
        rt->lanesOverflow = false;
    }
    return deadWhenDrained(rt, n);
}

/* --- the timestamped lane samples (API 13; host/core/lanering.h): every
 * sample of every lane from the ring, oldest first, with its lane's slot,
 * id and name; the samples of a lane gone (its source unloaded or
 * replaced) are left out. The JACK frames are the times mapped through a
 * running JACK client of the runtime's at the read. API 14: the reader's
 * rules (anton_lane_rules) pick the lanes and decimate them as the ring is
 * read, before anything is converted; each sample its lane_seq and
 * ANTON_LANE_LOST; the slim samples without the name. --- */

namespace
{

/* the rule of the lane (the first that matches), -1: none; no rules: all */
int laneRuleOf(const anton_lane_reader *reader, const ReaderLane &lane)
{
    if (reader->ruleCount == 0) {
        return maxLaneRules; /* every sample, no decimation */
    }
    for (int i = 0; i < reader->ruleCount; i++) {
        const anton_lane_rule &rule = reader->rules[i];
        if (rule.lane_id != 0) {
            if (rule.lane_id == lane.laneId) {
                return i;
            }
            continue;
        }
        if ((rule.slot < 0 || rule.slot == lane.slot)
            && (rule.name[0] == 0 || strncmp(rule.name, lane.name, sizeof lane.name) == 0)) {
            return i;
        }
    }
    return -1;
}

/* the decimation (a rule's max_rate_hz): one sample per point of an evenly
 * spaced grid (multiples of the period, 1e6 / max_rate_hz us rounded, on
 * CLOCK_MONOTONIC: the same points for every lane), the one nearest the
 * point. Decided as each sample is handed out, none held back: a sample
 * before the point is kept when the next one (expected one interval of the
 * lane's later) would be farther from it; the first sample at or after a
 * point is kept if none was. A marker starts the lane's grid again (its
 * revised samples from the marker's time are decimated afresh). */
bool keepOnGrid(ReaderLane &lane, uint64_t t, float maxRateHz)
{
    if (lane.lastTimeUs != 0 && t > lane.lastTimeUs) {
        lane.lastIntervalUs = t - lane.lastTimeUs;
    }
    lane.lastTimeUs = t;
    const uint64_t period = std::max<uint64_t>(1, (uint64_t)llround(1e6 / (double)maxRateHz));
    if (lane.afterMarker) {
        /* the first sample of a revision: at once when the last one handed
         * out is a period back or more, else from the grid point at or after
         * a period past it (a revision a tick never raises the rate) */
        lane.afterMarker = false;
        if (lane.lastHandedUs == 0 || t >= lane.lastHandedUs + period) {
            /* (the grid on from a period past it: the next no closer) */
            lane.gridKnown = true;
            lane.nextGridUs = (t + period + period - 1) / period * period;
            return true;
        }
        lane.gridKnown = true;
        lane.nextGridUs = (lane.lastHandedUs + period + period - 1) / period * period;
    }
    if (!lane.gridKnown) {
        /* the lane's first sample under the rule: the grid point at or after it */
        lane.gridKnown = true;
        lane.nextGridUs = (t + period - 1) / period * period;
    }
    bool keep = t >= lane.nextGridUs;
    if (!keep && lane.lastIntervalUs > 0 && t + lane.lastIntervalUs >= lane.nextGridUs) {
        keep = lane.nextGridUs - t <= t + lane.lastIntervalUs - lane.nextGridUs;
    }
    if (keep) {
        lane.nextGridUs = (t + period / 2) / period * period + period;
    }
    return keep;
}

void fillSample(anton_lane_stamped &out, const LaneRingSample &in, const ReaderLane &lane, int flags)
{
    out.seq = in.seq;
    out.time_us = in.timeUs;
    out.lane_id = in.laneId;
    out.slot = lane.slot;
    out.value = in.value;
    out.jack_frames = 0;
    out.flags = flags;
    out.rev = in.rev;
    copyText(out.name, sizeof out.name, lane.name);
}

void fillSample(anton_lane_slim &out, const LaneRingSample &in, const ReaderLane &lane, int flags)
{
    out.seq = in.seq;
    out.lane_seq = in.laneSeq;
    out.time_us = in.timeUs;
    out.lane_id = in.laneId;
    out.slot = lane.slot;
    out.value = in.value;
    out.jack_frames = 0;
    out.flags = flags;
    out.rev = in.rev;
}

/* the table index of lane @p id by the directory (no lock; @p hint the
 * index tried first), -1: gone */
int laneIndexOfId(const anton_runtime *rt, uint32_t id, int hint)
{
    if (hint >= 0 && rt->laneDir[hint].id.load(std::memory_order_acquire) == id) {
        return hint;
    }
    for (int l = 0; l < maxLanes; l++) {
        if (rt->laneDir[l].id.load(std::memory_order_acquire) == id) {
            return l;
        }
    }
    return -1;
}

/* the reader's own of lane @p id at table index l, (re)made for a new lane
 * there; false when the directory could not be read (a lane made or dropped
 * this very moment) */
bool readerLaneOf(anton_lane_reader *reader, int l, uint32_t id)
{
    ReaderLane &lane = reader->lanes[l];
    if (lane.laneId == id) {
        return true;
    }
    LaneDirView view;
    if (!readLaneDir(reader->rt, l, view, true) || view.id != id) {
        return false;
    }
    lane = ReaderLane();
    lane.laneId = id;
    lane.slot = view.slot;
    copyText(lane.name, sizeof lane.name, view.name);
    return true;
}

/* whether the reader takes the lane (its rules, resolved once per set) */
bool readerTakes(anton_lane_reader *reader, ReaderLane &lane)
{
    if (lane.ruleGen != reader->rulesGen) {
        lane.ruleGen = reader->rulesGen;
        lane.rule = laneRuleOf(reader, lane);
        lane.gridKnown = false;
        lane.afterMarker = false;
        lane.lastTimeUs = lane.lastIntervalUs = lane.lastHandedUs = 0;
    }
    return lane.rule >= 0;
}

/* a record handed out (the decimation decides a sample's; never a
 * marker's) */
template <typename Sample>
void handOut(anton_lane_reader *reader, Sample *samples, int &n, const LaneRingSample &in, int l)
{
    ReaderLane &lane = reader->lanes[l];
    if (in.flags & ANTON_LANE_MARKER) {
        lane.afterMarker = true;
        lane.lastTimeUs = lane.lastIntervalUs = 0;
    } else if (lane.rule < reader->ruleCount && reader->rules[lane.rule].max_rate_hz > 0) {
        if (!keepOnGrid(lane, in.timeUs, reader->rules[lane.rule].max_rate_hz)) {
            return;
        }
        lane.lastHandedUs = in.timeUs;
    }
    fillSample(samples[n++], in, lane, (int)in.flags | (lane.lostPending ? ANTON_LANE_LOST : 0));
    lane.lostPending = false;
}

/* a marker read: the reader's held records of its lane it revises (an
 * older revision, at or after its time) dropped, as the reader's rule
 * would drop them */
void purgeHeld(anton_lane_reader *reader, int l, const LaneRingSample &marker)
{
    int kept = 0;
    for (int i = 0; i < reader->pendingCount; i++) {
        const PendingRecord &p = reader->pending[i];
        if (p.lane == l && p.sample.laneId == marker.laneId && p.sample.rev < marker.rev
            && p.sample.timeUs >= marker.timeUs) {
            continue;
        }
        reader->pending[kept++] = p;
    }
    reader->pendingCount = kept;
}

/* a reader's samples: first those it held that came into its horizon, then
 * from its position in the ring, its rules applied, the ones beyond its
 * horizon held (reader->lock held). @p rtSafe: anton_lane_reader_try_read
 * (no error text: nothing allocated) */
template <typename Sample>
int readLaneSamples(anton_lane_reader *reader, Sample *samples, int max, int *overflow,
                    bool rtSafe = false)
{
    anton_runtime *rt = reader->rt;
    int n = 0;
    bool lost = false;
    const uint64_t until = monotonicMicros() + (uint64_t)reader->horizonUs.load(std::memory_order_relaxed);
    if (reader->pendingCount > 0) {
        int kept = 0;
        for (int i = 0; i < reader->pendingCount; i++) {
            const PendingRecord p = reader->pending[i];
            if (n < max && p.sample.timeUs <= until) {
                /* its lane still there and still taken */
                if (rt->laneDir[p.lane].id.load(std::memory_order_acquire) == p.sample.laneId
                    && reader->lanes[p.lane].laneId == p.sample.laneId
                    && readerTakes(reader, reader->lanes[p.lane])) {
                    handOut(reader, samples, n, p.sample, p.lane);
                }
                continue;
            }
            reader->pending[kept++] = p;
        }
        reader->pendingCount = kept;
    }
    LaneRingSample batch[256];
    int last = -1;
    while (n < max) {
        uint64_t skipped = 0;
        /* (more than the room: the rules may leave some out) */
        const size_t got = rt->laneSamples.read(
            reader->cursor, batch, std::min((size_t)(max - n), sizeof batch / sizeof *batch),
            &skipped);
        lost = lost || skipped > 0;
        if (got == 0) {
            break;
        }
        for (size_t i = 0; i < got; i++) {
            const LaneRingSample &in = batch[i];
            /* the lane it belongs to: registered before its records were
             * pushed, so one not in the table now has gone */
            const int l = laneIndexOfId(rt, in.laneId, last);
            if (l < 0) {
                continue;
            }
            last = l;
            if (!readerLaneOf(reader, l, in.laneId)) {
                lost = true;
                continue;
            }
            ReaderLane &lane = reader->lanes[l];
            /* the lane's continuity: a jump in its own count is records of
             * it this reader lost in the ring (the rules leave none out of
             * the count); one older than expected (given before the reader
             * opened, pushed after) is not */
            if (in.laneSeq > lane.nextLaneSeq) {
                lane.lostPending = true;
            }
            lane.nextLaneSeq = std::max(lane.nextLaneSeq, in.laneSeq + 1);
            if (!readerTakes(reader, lane)) {
                continue;
            }
            if (in.flags & ANTON_LANE_MARKER) {
                purgeHeld(reader, l, in);
            }
            if (in.timeUs > until) {
                /* beyond the reader's horizon: held until it comes into it */
                if (reader->pending && reader->pendingCount < pendingCapacity) {
                    reader->pending[reader->pendingCount++] = { in, l };
                } else {
                    lane.lostPending = true;
                    lost = true;
                }
                continue;
            }
            handOut(reader, samples, n, in, l);
        }
    }
#ifdef HOST_WITH_JACK
    if (n > 0) {
        uint64_t times[256];
        uint32_t frames[256];
        for (int at = 0; at < n; at += 256) {
            const int count = std::min(256, n - at);
            for (int i = 0; i < count; i++) {
                times[i] = samples[at + i].time_us;
            }
            if (!jackMidiFramesAt(times, frames, (size_t)count)) {
                break;
            }
            for (int i = 0; i < count; i++) {
                samples[at + i].jack_frames = frames[i];
                samples[at + i].flags |= ANTON_LANE_JACK_FRAMES;
            }
        }
    }
#endif
    const uint64_t noLane = rt->samplesNoLane.load(std::memory_order_relaxed);
    if (noLane != reader->noLaneSeen) {
        reader->noLaneSeen = noLane;
        lost = true;
    }
    reader->statQueuedPos.store(reader->cursor.readPos, std::memory_order_relaxed);
    reader->statLost.store(reader->cursor.lostTotal, std::memory_order_relaxed);
    reader->statHeld.store((uint64_t)reader->pendingCount, std::memory_order_relaxed);
    if (overflow) {
        *overflow = lost ? 1 : 0;
    }
    if (rtSafe) {
        return (n == 0 && rt->dead.load(std::memory_order_acquire)) ? ANTON_EDEAD : n;
    }
    return deadWhenDrained(rt, n);
}

int setLaneRules(anton_lane_reader *reader, const anton_lane_rule *rules, int n)
{
    if (n > maxLaneRules) {
        return fail(ANTON_EINVAL, "anton_lane_rules: up to 64 rules");
    }
    for (int i = 0; i < n; i++) {
        const anton_lane_rule &rule = rules[i];
        if (!(rule.max_rate_hz >= 0 && rule.max_rate_hz <= 1e6f)) {
            return fail(ANTON_EINVAL, "anton_lane_rules: max_rate_hz 0 (all) or up to 1e6");
        }
        if (rule.lane_id == 0 && (rule.slot < -1 || rule.slot >= 72)) {
            return fail(ANTON_EINVAL, "anton_lane_rules: slot -1 (any) or 0-71");
        }
        if (memchr(rule.name, 0, sizeof rule.name) == nullptr) {
            return fail(ANTON_EINVAL, "anton_lane_rules: a name of up to 63 bytes");
        }
    }
    for (int i = 0; i < n; i++) {
        reader->rules[i] = rules[i];
    }
    reader->ruleCount = n;
    reader->rulesGen++;
    reader->statRules.store(n, std::memory_order_relaxed);
    return ANTON_OK;
}

/* the engine's lookahead: the largest horizon of the open readers
 * (readersLock held) */
void updateLaneLookahead(anton_runtime *rt)
{
    int most = 0;
    for (anton_lane_reader &reader : rt->readers) {
        if (reader.open) {
            most = std::max(most, reader.horizonUs.load(std::memory_order_relaxed));
        }
    }
    runtimeSetLaneLookahead((uint32_t)most);
}

int setLaneHorizon(anton_lane_reader *reader, int horizonUs)
{
    if (horizonUs < 0 || horizonUs > maxLaneHorizonUs) {
        return fail(ANTON_EINVAL, "lane horizon: 0-100000 us");
    }
    anton_runtime *rt = reader->rt;
    std::lock_guard<std::mutex> opening(rt->readersLock);
    {
        std::lock_guard<std::mutex> guard(reader->lock);
        if (!reader->open) {
            return fail(ANTON_EINVAL, "lane horizon: the reader is not open");
        }
        reader->horizonUs.store(horizonUs, std::memory_order_relaxed);
    }
    updateLaneLookahead(rt);
    return ANTON_OK;
}

/* an opened reader of the current runtime's, else null (no lock, nothing
 * allocated: try_read's too) */
anton_lane_reader *openedReader(anton_lane_reader *reader)
{
    anton_runtime *rt = current.load();
    if (!rt || !reader) {
        return nullptr;
    }
    for (int i = 1; i < maxLaneReaders; i++) {
        if (reader == &rt->readers[i]) {
            return reader;
        }
    }
    return nullptr;
}

} // namespace

/* --- the timestamped lane samples (API 13; host/core/lanering.h): every
 * sample of every lane from the ring, oldest first, with its lane's slot,
 * id and name; the samples of a lane gone (its source unloaded or
 * replaced) are left out. The JACK frames are the times mapped through the
 * runtime's JACK cycle clock at the read. API 14: the readers,
 * each with its own position in the ring and its own rules
 * (anton_lane_rules: the lanes and their decimation, applied as the ring
 * is read, before anything is converted); the default reader's calls
 * (anton_read_lane_samples, _slim, anton_lane_rules) and the opened ones
 * (anton_lane_reader_*); each sample its lane_seq and ANTON_LANE_LOST.
 * API next: each reader's horizon, the revision markers, try_read. --- */

ANTON_EXPORT int anton_read_lane_samples(anton_runtime *rt, anton_lane_stamped *samples, int max,
                                         int *overflow)
{
    if (!rt || rt != current.load() || (!samples && max > 0) || max < 0) {
        return fail(ANTON_EINVAL, "anton_read_lane_samples: a runtime and room");
    }
    std::lock_guard<std::mutex> guard(rt->readers[0].lock);
    return readLaneSamples(&rt->readers[0], samples, max, overflow);
}

ANTON_EXPORT int anton_read_lane_samples_slim(anton_runtime *rt, anton_lane_slim *samples, int max,
                                              int *overflow)
{
    if (!rt || rt != current.load() || (!samples && max > 0) || max < 0) {
        return fail(ANTON_EINVAL, "anton_read_lane_samples_slim: a runtime and room");
    }
    std::lock_guard<std::mutex> guard(rt->readers[0].lock);
    return readLaneSamples(&rt->readers[0], samples, max, overflow);
}

ANTON_EXPORT int anton_lane_rules(anton_runtime *rt, const anton_lane_rule *rules, int n)
{
    if (!rt || rt != current.load() || n < 0 || (!rules && n > 0)) {
        return fail(ANTON_EINVAL, "anton_lane_rules: a runtime and the rules");
    }
    std::lock_guard<std::mutex> guard(rt->readers[0].lock);
    return setLaneRules(&rt->readers[0], rules, n);
}

ANTON_EXPORT int anton_lane_horizon(anton_runtime *rt, int horizon_us)
{
    if (!rt || rt != current.load()) {
        return fail(ANTON_EINVAL, "anton_lane_horizon: a runtime");
    }
    return setLaneHorizon(&rt->readers[0], horizon_us);
}

ANTON_EXPORT anton_lane_reader *anton_lane_reader_open(anton_runtime *rt)
{
    HostCLocaleScope cLocale;
    if (!rt || rt != current.load()) {
        fail(ANTON_EINVAL, "anton_lane_reader_open: a runtime");
        return nullptr;
    }
    std::lock_guard<std::mutex> opening(rt->readersLock);
    for (int i = 1; i < maxLaneReaders; i++) {
        anton_lane_reader &reader = rt->readers[i];
        std::lock_guard<std::mutex> guard(reader.lock);
        if (reader.open) {
            continue;
        }
        if (!reader.pending) {
            reader.pending.reset(new (std::nothrow) PendingRecord[pendingCapacity]);
            if (!reader.pending) {
                fail(ANTON_ENOMEM, "anton_lane_reader_open: no memory");
                return nullptr;
            }
        }
        reader.rt = rt;
        reader.ruleCount = 0;
        reader.rulesGen++;
        reader.pendingCount = 0;
        reader.horizonUs.store(0, std::memory_order_relaxed);
        reader.statRules.store(0, std::memory_order_relaxed);
        reader.statHeld.store(0, std::memory_order_relaxed);
        reader.busy.store(0, std::memory_order_relaxed);
        reader.noLaneSeen = rt->samplesNoLane.load(std::memory_order_relaxed);
        /* from now on: each lane's count as it is now, the ring's position
         * taken under the same lock (a record counted before it and pushed
         * after is older than expected: not lost) */
        std::lock_guard<std::mutex> lanes(rt->lanesLock);
        for (int l = 0; l < maxLanes; l++) {
            reader.lanes[l] = ReaderLane();
            const LaneEntry &entry = rt->lanes[l];
            if (entry.used) {
                reader.lanes[l].laneId = entry.id;
                reader.lanes[l].slot = (entry.bank - 1) * 12 + (entry.bankSlot - 1);
                copyText(reader.lanes[l].name, sizeof reader.lanes[l].name, entry.name);
                reader.lanes[l].nextLaneSeq = entry.records;
            }
        }
        rt->laneSamples.start(reader.cursor);
        reader.statQueuedPos.store(reader.cursor.readPos, std::memory_order_relaxed);
        reader.statLost.store(0, std::memory_order_relaxed);
        reader.open = true;
        return &reader;
    }
    fail(ANTON_EBUSY, "anton_lane_reader_open: 4 readers open already");
    return nullptr;
}

ANTON_EXPORT int anton_lane_reader_close(anton_lane_reader *reader)
{
    HostCLocaleScope cLocale;
    anton_lane_reader *r = openedReader(reader);
    if (!r) {
        return fail(ANTON_EINVAL, "anton_lane_reader_close: a reader of the runtime's");
    }
    std::lock_guard<std::mutex> opening(r->rt->readersLock);
    {
        std::lock_guard<std::mutex> guard(r->lock);
        if (!r->open) {
            return fail(ANTON_EINVAL, "anton_lane_reader_close: not open");
        }
        r->open = false;
        r->pendingCount = 0;
    }
    updateLaneLookahead(r->rt);
    return ANTON_OK;
}

ANTON_EXPORT int anton_lane_reader_rules(anton_lane_reader *reader, const anton_lane_rule *rules,
                                         int n)
{
    anton_lane_reader *r = openedReader(reader);
    if (!r || n < 0 || (!rules && n > 0)) {
        return fail(ANTON_EINVAL, "anton_lane_reader_rules: a reader and the rules");
    }
    std::lock_guard<std::mutex> guard(r->lock);
    if (!r->open) {
        return fail(ANTON_EINVAL, "anton_lane_reader_rules: not open");
    }
    return setLaneRules(r, rules, n);
}

ANTON_EXPORT int anton_lane_reader_horizon(anton_lane_reader *reader, int horizon_us)
{
    anton_lane_reader *r = openedReader(reader);
    if (!r) {
        return fail(ANTON_EINVAL, "anton_lane_reader_horizon: a reader of the runtime's");
    }
    return setLaneHorizon(r, horizon_us);
}

ANTON_EXPORT int anton_lane_reader_read(anton_lane_reader *reader, anton_lane_slim *samples, int max,
                                        int *overflow)
{
    anton_lane_reader *r = openedReader(reader);
    if (!r || (!samples && max > 0) || max < 0) {
        return fail(ANTON_EINVAL, "anton_lane_reader_read: a reader and room");
    }
    std::lock_guard<std::mutex> guard(r->lock);
    if (!r->open) {
        return fail(ANTON_EINVAL, "anton_lane_reader_read: not open");
    }
    return readLaneSamples(r, samples, max, overflow);
}

/* real-time safe: no allocation, no blocking, no logging, no error text
 * (anton_last_error is left as it was) */
ANTON_EXPORT int anton_lane_reader_try_read(anton_lane_reader *reader, anton_lane_slim *samples,
                                            int max, int *overflow)
{
    if (overflow) {
        *overflow = 0;
    }
    anton_lane_reader *r = openedReader(reader);
    if (!r || (!samples && max > 0) || max < 0) {
        return ANTON_EINVAL;
    }
    std::unique_lock<std::mutex> guard(r->lock, std::try_to_lock);
    if (!guard.owns_lock()) {
        r->busy.fetch_add(1, std::memory_order_relaxed);
        return ANTON_EBUSY;
    }
    if (!r->open) {
        return ANTON_EINVAL;
    }
    return readLaneSamples(r, samples, max, overflow, true);
}

/* API next: real-time safe, from the lane directory (no lock, no
 * allocation, no error text) */
ANTON_EXPORT int anton_lane_info(anton_runtime *rt, uint32_t lane_id, int32_t *slot, char *name,
                                 int size)
{
    HostCLocaleScope cLocale;
    if (!rt || lane_id == 0 || (name && size < 1)) {
        return ANTON_EINVAL;
    }
    for (int l = 0; l < maxLanes; l++) {
        if (rt->laneDir[l].id.load(std::memory_order_acquire) != lane_id) {
            continue;
        }
        LaneDirView view;
        if (!readLaneDir(rt, l, view, name != nullptr)) {
            return ANTON_EBUSY;
        }
        if (view.id != lane_id) {
            break;
        }
        if (slot) {
            *slot = view.slot;
        }
        if (name) {
            const size_t n = strnlen(view.name, sizeof view.name - 1);
            const size_t room = (size_t)size - 1 < n ? (size_t)size - 1 : n;
            memcpy(name, view.name, room);
            name[room] = 0;
        }
        return ANTON_OK;
    }
    return ANTON_ENOSOURCE;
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
    return hostGeneral(value, 9);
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

ANTON_EXPORT int anton_lanes(anton_runtime *rt, int slot, char **json, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (slot < -1 || slot > 71) {
        return fail(ANTON_EINVAL, "slot: -1 (all) or 0-71");
    }
    CommandPtr c = command([rt, slot](Command &self) {
        /* every pipe acquired ("lane BANK SLOT NAME sent N"), with what the
         * lane table has seen of it */
        const std::string lines = hostDescribeLanes();
        struct Seen {
            uint32_t id;
            unsigned bank, bankSlot;
            std::string name;
            uint64_t samples;
            float min, max;
            LaneEntry::Timing timing;
            uint32_t rev;
        };
        std::vector<Seen> seen;
        {
            /* the table copied (the timing taken: the next call has what
             * came since), the lock let go */
            std::lock_guard<std::mutex> guard(rt->lanesLock);
            for (LaneEntry &lane : rt->lanes) {
                const int laneSlot = (lane.bank - 1) * 12 + (lane.bankSlot - 1);
                if (lane.used && (slot < 0 || laneSlot == slot)) {
                    seen.push_back({ lane.id, lane.bank, lane.bankSlot, lane.name, lane.samples, lane.min,
                                     lane.max, lane.timing, lane.rev });
                    lane.timing = LaneEntry::Timing();
                }
            }
        }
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
            /* the range the sender declared (the modulation engine's
             * output: "declared 0..1" or "-1..1" after the count) */
            std::string declared;
            const size_t at = line.find(" declared ");
            if (at != std::string::npos) {
                declared = line.substr(at + 10);
                if (declared != "0..1" && declared != "-1..1") {
                    declared.clear();
                }
            }
            /* the name an output target gave it (API next: "label L"
             * before "declared") */
            std::string label;
            const size_t labelAt = line.find(" label ");
            if (labelAt != std::string::npos) {
                const size_t from = labelAt + 7;
                const size_t to = line.find(' ', from);
                label = unescapeName(line.substr(from, to == std::string::npos ? std::string::npos
                                                                                : to - from));
            }
            uint64_t samples = 0;
            uint32_t id = 0, rev = 0;
            float min = 0, max = 0;
            LaneEntry::Timing timing;
            for (const Seen &lane : seen) {
                if (lane.bank == bank && lane.bankSlot == bankSlot
                    && name.compare(0, sizeof(LaneEntry::name) - 1, lane.name) == 0) {
                    id = lane.id;
                    samples = lane.samples;
                    min = lane.min;
                    max = lane.max;
                    timing = lane.timing;
                    rev = lane.rev;
                }
            }
            std::string timingJson = "null";
            if (timing.intervals > 0) {
                const double n = (double)timing.intervals;
                const double mean = timing.sum / n;
                const double stampMean = timing.stampSum / n;
                const double sd = sqrt(std::max(0.0, timing.sumSquares / n - mean * mean));
                const double stampSd =
                    sqrt(std::max(0.0, timing.stampSumSquares / n - stampMean * stampMean));
                timingJson = "{\"intervals\":" + std::to_string(timing.intervals)
                             + ",\"meanMs\":" + jsonNumber((float)(mean / 1000))
                             + ",\"sdMs\":" + jsonNumber((float)(sd / 1000))
                             + ",\"maxMs\":" + jsonNumber((float)(timing.longest / 1000))
                             + ",\"stampMeanMs\":" + jsonNumber((float)(stampMean / 1000))
                             + ",\"stampSdMs\":" + jsonNumber((float)(stampSd / 1000))
                             + ",\"stampMaxMs\":" + jsonNumber((float)(timing.stampLongest / 1000))
                             + ",\"maxStep\":" + jsonNumber(timing.maxStep) + "}";
            }
            const char *range = !declared.empty()            ? declared.c_str()
                                : samples == 0               ? "unknown"
                                : (min >= 0 && max <= 1)     ? "0..1"
                                : (min >= -1 && max <= 1)    ? "-1..1"
                                                             : "raw";
            out += (out.size() > 1 ? "," : "");
            out += "{\"slot\":" + std::to_string(laneSlot) + ",\"bank\":" + std::to_string(bank)
                   + ",\"bankSlot\":" + std::to_string(bankSlot) + ",\"name\":" + jsonText(name)
                   + ",\"label\":" + (label.empty() ? std::string("null") : jsonText(label))
                   + ",\"id\":" + (id ? std::to_string(id) : std::string("null"))
                   + ",\"samples\":" + std::to_string(samples)
                   + ",\"rev\":" + std::to_string(rev)
                   + ",\"min\":" + (samples ? jsonNumber(min) : "null")
                   + ",\"max\":" + (samples ? jsonNumber(max) : "null") + ",\"range\":\""
                   + range + "\",\"declared\":"
                   + (declared.empty() ? std::string("null") : "\"" + declared + "\"")
                   + ",\"timing\":" + timingJson + "}";
        }
        out += "]";
        std::lock_guard<std::mutex> guard(self.lock);
        self.output = out;
        return ANTON_OK;
    });
    return withOutput(rt, c, json, timeout_ms);
}

/* --- state --- */

ANTON_EXPORT int anton_state_get(anton_runtime *rt, int slot, const char *path, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (!path || !path[0]) {
        return fail(ANTON_EINVAL, "anton_state_get: a file");
    }
    if (timeout_ms == 0) {
        return fail(ANTON_EINVAL, "anton_state_get writes the file on the caller's thread: "
                               "timeout_ms 0 is refused");
    }
    /* the document made on the firmware thread, written here */
    CommandPtr c = command([slot](Command &self) {
        std::string json;
        std::string problemText = stateCollect(&json, slot + 1);
        if (!problemText.empty()) {
            return self.failWith(ANTON_EIO, problemText);
        }
        std::lock_guard<std::mutex> guard(self.lock);
        self.output = json;
        return ANTON_OK;
    });
    int result = submit(rt, c, timeout_ms);
    if (result != ANTON_OK) {
        return result;
    }
    std::string json;
    {
        std::lock_guard<std::mutex> guard(c->lock);
        json.swap(c->output);
    }
    FILE *out = fopen(path, "wbe");
    bool written = out && fwrite(json.data(), 1, json.size(), out) == json.size();
    if (out && fclose(out) != 0) {
        written = false;
    }
    if (!written) {
        return fail(ANTON_EIO, std::string("cannot write ") + path);
    }
    return ANTON_OK;
}

ANTON_EXPORT int anton_state_set(anton_runtime *rt, int slot, const char *path, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (slot < 0 || slot > 71 || !path || !path[0]) {
        return fail(ANTON_EINVAL, "anton_state_set: slot 0-71 and a file");
    }
    bool idle = false;
    if (!rt->busy.compare_exchange_strong(idle, true)) {
        return fail(ANTON_EBUSY, "a load, an unload or a state restore is under way");
    }
    {
        std::lock_guard<std::mutex> guard(rt->sourceLock);
        int used = 0;
        for (const Source &source : rt->sources) {
            used += source.used ? 1 : 0;
        }
        if (!findSource(rt, slot) && used >= maxSources) {
            rt->busy = false;
            return fail(ANTON_EBUSY, "16 sources run already (the firmware's limit)");
        }
    }
    /* the state's files for the slot, on the caller's thread into the
     * staging card */
    clearStage(rt);
    std::string problemText = stateStageSlot(path, slot + 1, rt->stage);
    if (!problemText.empty()) {
        rt->busy = false;
        return fail(ANTON_EIO, problemText);
    }
    const int park = parkSlot(rt, slot);
    CommandPtr c = command([rt, slot, park](Command &self) {
        self.slot = slot;
        self.park = park;
        self.startedMs = monotonicMillis();
        std::lock_guard<std::mutex> guard(rt->sourceLock);
        Source *source = findSource(rt, slot);
        if (!source) {
            /* a source of its own, without a JACK client (anton_source_load
             * gives it one) */
            for (Source &free : rt->sources) {
                if (!free.used) {
                    source = &free;
                    source->used = true;
                    source->slot = slot;
                    source->jackname.clear();
                    source->jackOut = 0;
                    break;
                }
            }
        }
        if (!source) {
            return self.failWith(ANTON_EBUSY, "16 sources run already");
        }
        source->loaded = false;
        rt->slots[slot].source = true;
        return pending;
    });
    c->poll = [rt](Command &self) {
        if (self.phase <= phaseParking) {
            if (!screenOffSlot(self)) {
                if (monotonicMillis() - self.phaseMs > 10000) {
                    return self.failWith(ANTON_EIO, "the screen did not leave the slot");
                }
                return pending;
            }
            /* the old preset ends (its onExit may persist), then the
             * state's files, then the preset with the state's values */
            hostSlotReplaced(self.slot + 1);
            dropLanes(rt, self.slot);
            installStaged(rt, self.slot, true, &self.mapFile);
            hostRequestMapRestore(self.slot + 1, self.mapFile.c_str());
            rt->slots[self.slot].readyLoads = hostPresetLoads(self.slot + 1);
            if (!pinSlot(self)) {
                hostRequestMapRestore(self.slot + 1, "");
                return self.failWith(ANTON_EIO, "the state's preset could not be loaded (see the "
                                             "log)");
            }
            return pending;
        }
        if (self.phase == phaseLoading) {
            int result = loaded(self, rt);
            if (result != ANTON_OK) {
                return result;
            }
            /* the values again, now that it has run its onReady (a script
             * that sets its values there, as Euclidean does); their
             * functions run in the maps' next pass */
            stateApplyValues(self.slot + 1);
            self.phase = phaseSettling;
            self.phaseMs = monotonicMillis();
            return pending;
        }
        if (monotonicMillis() - self.phaseMs < 150) {
            return pending;
        }
        /* the port map (the host's stays; the default from the devices),
         * the overlays relabelled */
        applyPortMap(rt, self.slot);
        std::lock_guard<std::mutex> guard(rt->sourceLock);
        if (Source *source = findSource(rt, self.slot)) {
            source->loaded = true;
        }
        return ANTON_OK;
    };
    c->done = [rt, slot](int result) {
        if (result != ANTON_OK && result != ANTON_EDEAD) {
            abandonSlot(rt, slot);
        } else if (result == ANTON_OK) {
            registerExitHook();
        }
        rt->busy = false;
    };
    return submit(rt, c, timeout_ms);
}

/* --- statistics --- */

ANTON_EXPORT int anton_stats(anton_runtime *rt, char **json)
{
    HostCLocaleScope cLocale;
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    CommandPtr c = command([rt](Command &self) {
        std::string out = "{\"api\":" + std::to_string(ANTON_API_VERSION)
                          + ",\"version\":" + jsonText(anton_version());
        char text[512];
        snprintf(text, sizeof text,
                 ",\"firmware\":{\"running\":true,\"passes\":%llu,\"longestPassUs\":%u,"
                 "\"load\":%s,\"shownSlot\":%d,\"longestStallMs\":%s,"
                 "\"lastLoadBlockMs\":%s,\"longestLoadBlockMs\":%s,\"loadsMeasured\":%llu}",
                 (unsigned long long)loopStats.passes, loopStats.longestPassUs,
                 hostFixed(runtimeLoad(), 3).c_str(), hostShownSlot() - 1,
                 hostFixed(hostLongestStallUs() / 1000.0, 1).c_str(),
                 hostFixed(rt->lastLoadBlockUs / 1000.0, 1).c_str(),
                 hostFixed(rt->longestLoadBlockUs / 1000.0, 1).c_str(),
                 (unsigned long long)rt->loadsMeasured);
        out += text;
        size_t queued;
        uint64_t lost;
        rt->values.figures(&queued, &lost);
        out += ",\"rings\":{\"values\":{\"queued\":" + std::to_string(queued)
               + ",\"overflows\":" + std::to_string(lost) + "}";
        rt->view.figures(&queued, &lost);
        out += ",\"view\":{\"queued\":" + std::to_string(queued)
               + ",\"overflows\":" + std::to_string(lost)
               + ",\"hookLooks\":" + std::to_string(rt->viewHookLooks)
               + ",\"hookEvents\":" + std::to_string(rt->viewHookEvents)
               + ",\"coalesceMs\":" + std::to_string(rt->viewCoalesceUs / 1000) + "}";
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
                   + ",\"overflows\":" + std::to_string(rt->lanesOverflows);
        }
        {
            /* the timestamped samples' ring (API 13): the default reader's
             * figures; API 14 "readers", the opened ones' */
            std::lock_guard<std::mutex> opening(rt->readersLock);
            const uint64_t pushed = rt->laneSamples.pushed();
            for (int i = 0; i < maxLaneReaders; i++) {
                /* its figures without its lock (a try_read is never made
                 * to answer ANTON_EBUSY by anton_stats) */
                anton_lane_reader &reader = rt->readers[i];
                const uint64_t at = reader.statQueuedPos.load(std::memory_order_relaxed);
                const uint64_t queued = pushed - at > LaneSampleRing::Capacity
                                            ? LaneSampleRing::Capacity
                                            : pushed - at;
                const std::string figures =
                    "\"queued\":" + std::to_string(queued)
                    + ",\"lost\":" + std::to_string(reader.statLost.load(std::memory_order_relaxed))
                    + ",\"rules\":" + std::to_string(reader.statRules.load(std::memory_order_relaxed))
                    + ",\"horizonUs\":" + std::to_string(reader.horizonUs.load(std::memory_order_relaxed))
                    + ",\"held\":" + std::to_string(reader.statHeld.load(std::memory_order_relaxed))
                    + ",\"busy\":" + std::to_string(reader.busy.load(std::memory_order_relaxed));
                if (i == 0) {
                    out += ",\"samples\":{\"pushed\":" + std::to_string(pushed)
                           + "," + figures
                           + ",\"capacity\":" + std::to_string(LaneSampleRing::Capacity)
                           + ",\"lookaheadUs\":" + std::to_string(hostLaneLookaheadUs())
#ifdef HOST_WITH_JACK
                           + ",\"frameJumps\":" + std::to_string(jackMidiFrameJumps())
#endif
                           + ",\"readers\":[";
                } else if (reader.open) {
                    out += std::string(out.back() == '[' ? "" : ",") + "{" + figures + "}";
                }
            }
            out += "]}}}";
        }
        uint64_t taken = 0, dropped = 0, sysexTaken = 0, sysexDropped = 0;
        hostMidiTaggedStats(&taken, &dropped);
        hostMidiTaggedSysexStats(&sysexTaken, &sysexDropped);
        out += ",\"midiIn\":{\"tagged\":" + std::to_string(taken)
               + ",\"dropped\":" + std::to_string(dropped)
               + ",\"sysex\":" + std::to_string(sysexTaken)
               + ",\"sysexDropped\":" + std::to_string(sysexDropped)
               + ",\"sysexIgnored\":" + std::to_string(midiSysexIgnored()) + "}";
        const MidiTransportStats transport = midiCycleTransportStats();
        const HostTransportStats placed = hostTransportStats();
        int clients = 0, hostioPorts = 0;
        uint64_t xruns = 0;
        for (const SlotState &state : rt->slots) {
#ifdef HOST_WITH_JACK
            if (state.jack && state.jack->running()) {
                clients++;
                xruns += state.jack->stats().xruns;
            }
#endif
            hostioPorts += state.hostio ? 1 : 0;
        }
        snprintf(text, sizeof text,
                 ",\"jack\":{\"running\":%s,\"clients\":%d,\"xruns\":%llu,\"following\":%s,"
                 "\"bpm\":%s,\"rolling\":%s,\"quarter\":%s,\"pulses\":%llu,\"starts\":%llu,"
                 "\"stops\":%llu,\"continues\":%llu,\"relocations\":%llu,\"joins\":%llu,"
                 "\"interpolatedCycles\":%llu,\"stalls\":%llu,\"placed\":%llu,"
                 "\"placedLate\":%llu,\"placeDropped\":%llu,\"client\":",
                 clients ? "true" : "false", clients, (unsigned long long)xruns,
                 transport.following ? "true" : "false", hostFixed(transport.bpm, 3).c_str(),
                 transport.rolling ? "true" : "false", hostFixed(transport.quarter, 4).c_str(),
                 (unsigned long long)transport.pulses, (unsigned long long)transport.starts,
                 (unsigned long long)transport.stops, (unsigned long long)transport.continues,
                 (unsigned long long)transport.relocations, (unsigned long long)transport.joins,
                 (unsigned long long)transport.interpolatedCycles,
                 (unsigned long long)transport.stalls, (unsigned long long)placed.placed,
                 (unsigned long long)placed.late, (unsigned long long)placed.dropped);
        out += text + jsonText(transport.client) + "}";
        {
            /* API 18: the host-I/O ports (anton_hostio.h) and their shared
             * cycle */
            const HostIoSharedStats shared = hostIoSharedStats();
            snprintf(text, sizeof text,
                     ",\"hostio\":{\"ports\":%d,\"cycles\":%llu,\"resets\":%llu,"
                     "\"joined\":%llu,\"waits\":%llu,\"usPerFrame\":%s,\"meanFrames\":%s}",
                     hostioPorts, (unsigned long long)shared.cycles,
                     (unsigned long long)shared.resets, (unsigned long long)shared.joined,
                     (unsigned long long)shared.waits, hostFixed(shared.usPerFrame, 5).c_str(),
                     hostFixed(shared.meanFrames, 2).c_str());
            out += text;
        }
        int watched = 0;
        for (const auto &entry : rt->widgets) {
            watched += entry.second.watched ? 1 : 0;
        }
        out += ",\"widgets\":{\"watched\":" + std::to_string(watched)
               + ",\"frames\":" + std::to_string(rt->widgetFramesMade)
               + ",\"bitmaps\":" + std::to_string(rt->widgetBitmaps)
               + ",\"largestOps\":" + std::to_string(rt->widgetLargestOps)
               + ",\"impure\":" + hostPaintPurityJson() + "}";
        out += ",\"luaWatchdog\":" + hostLuaWatchdogJson();
        out += ",\"modulation\":" + hostModulationJson();
        out += ",\"midiAt\":" + hostMidiAtJson();
        out += std::string(",\"rtGuard\":") + (hostRealtimeGuardBuilt() ? "true" : "false");
        {
            /* note ids and expressions (API 22) */
            const HostNoteStats n = hostNoteStats();
            snprintf(text, sizeof text,
                     ",\"noteIds\":{\"idsOut\":%llu,\"notesOut\":%llu,\"parents\":%llu,"
                     "\"pendingExpired\":%llu,\"idsIn\":%llu,\"expressionSent\":%llu,"
                     "\"expressionOut\":%llu,\"expressionLate\":%llu,"
                     "\"expressionUnmatched\":%llu,\"evicted\":%llu,\"sounding\":%zu,"
                     "\"plainDropped\":%llu,\"mpeExpressionsIn\":%llu,\"mpeZoneChanges\":%llu}",
                     (unsigned long long)n.idsOut, (unsigned long long)n.notesOut,
                     (unsigned long long)n.parents, (unsigned long long)n.pendingExpired,
                     (unsigned long long)n.idsIn, (unsigned long long)n.expressionSent,
                     (unsigned long long)n.expressionOut, (unsigned long long)n.expressionLate,
                     (unsigned long long)n.expressionUnmatched, (unsigned long long)n.evicted,
                     n.sounding, (unsigned long long)midiExpressionPlainDropped(),
                     (unsigned long long)n.mpeExpressionsIn, (unsigned long long)n.mpeZoneChanges);
            out += text;
        }
        std::vector<Source> sources;
        {
            std::lock_guard<std::mutex> guard(rt->sourceLock);
            for (const Source &source : rt->sources) {
                if (source.used) {
                    sources.push_back(source);
                }
            }
        }
        std::sort(sources.begin(), sources.end(),
                  [](const Source &a, const Source &b) { return a.slot < b.slot; });
        out += ",\"sources\":[";
        bool first = true;
        for (const Source &source : sources) {
            out += first ? "{" : ",{";
            first = false;
            out += "\"slot\":" + std::to_string(source.slot)
                   + ",\"jackname\":" + jsonText(source.jackname)
                   + ",\"jackOut\":" + std::to_string(source.jackOut)
                   + ",\"loaded\":" + (source.loaded ? "true" : "false")
                   + ",\"foreground\":"
                   + (rt->foregroundSlot == source.slot + 1 ? "true" : "false");
            {
                /* the port map (API 10) */
                const SlotState &state = rt->slots[source.slot];
                const std::string client = source.jackname;
                out += ",\"ports\":{\"given\":" + std::string(state.map.given ? "true" : "false")
                       + ",\"merge\":" + (state.map.merge ? "true" : "false")
                       + ",\"dropped\":" + std::to_string(state.mapDropped) + ",\"outputs\":{";
                for (int i = 0; i < hostPortCount; i++) {
                    out += std::string(i ? "," : "") + "\"" + hostPortId(i) + "\":{\"to\":"
                           + (state.route[i] == HostRouteOff
                                  ? std::string("null")
                                  : "\"" + std::string(portRouteName(state.route[i])) + "\"")
                           + ",\"label\":"
                           + (state.map.output[i].empty() ? std::string("null")
                                                          : jsonText(state.map.output[i]))
                           + ",\"encoding\":\""
                           + portEncodingName(state.map.given ? state.map.encoding[i] : 0)
                           + "\""
                           /* (API 24) the zone it encodes MPE in */
                           + ",\"mpe\":" + portMpeOutJson(state.map.given ? state.map.mpeOut[i] : 0);
#ifdef HOST_WITH_JACK
                    out += ",\"jackPort\":"
                           + (client.empty() ? std::string("null")
                                             : jsonText(client + ":" + jackMidiOutputName(i)));
#endif
                    out += "}";
                }
                out += "},\"inputs\":{";
                for (int i = 0; i < hostPortCount; i++) {
                    out += std::string(i ? "," : "") + "\"" + hostPortId(i) + "\":{\"label\":"
                           + (state.map.input[i].empty() ? std::string("null")
                                                         : jsonText(state.map.input[i]))
                           + (i < hostMidiPorts
                                  ? ",\"mpe\":"
                                        + portMpeInJson(state.map.given ? state.map.mpeIn[i] : 0)
                                  : std::string())
                           + "}";
                }
                out += "}}";
            }
#ifdef HOST_WITH_JACK
            if (const JackMidiClient *client = rt->slots[source.slot].jack) {
                const JackMidiStats jack = client->stats();
                snprintf(text, sizeof text,
                         ",\"jack\":{\"running\":%s,\"shutDown\":%s,\"xruns\":%llu,"
                         "\"cycles\":%llu,\"eventsIn\":%llu,\"eventsOut\":%llu,"
                         "\"droppedIn\":%llu,\"droppedOut\":%llu,\"aheadPlaced\":%llu,"
                         "\"aheadLate\":%llu,\"aheadDropped\":%llu,\"client\":",
                         jack.running ? "true" : "false", jack.shutDown ? "true" : "false",
                         (unsigned long long)jack.xruns, (unsigned long long)jack.cycles,
                         (unsigned long long)jack.eventsIn, (unsigned long long)jack.eventsOut,
                         (unsigned long long)jack.droppedIn,
                         (unsigned long long)jack.droppedOut,
                         (unsigned long long)jack.aheadPlaced, (unsigned long long)jack.aheadLate,
                         (unsigned long long)jack.aheadDropped);
                out += text + jsonText(client->name()) + noteCycleJson(jack) + "}";
            }
#endif
            if (const anton_hostio *io = rt->slots[source.slot].hostio) {
                const MidiCycleStats stats = io->io.core.stats();
                snprintf(text, sizeof text,
                         ",\"hostio\":{\"cycles\":%llu,\"eventsIn\":%llu,\"eventsOut\":%llu,"
                         "\"droppedIn\":%llu,\"droppedOut\":%llu,\"positions\":%llu,"
                         "\"positionsKept\":%llu,\"aheadPlaced\":%llu,\"aheadLate\":%llu,"
                         "\"aheadDropped\":%llu}",
                         (unsigned long long)stats.cycles, (unsigned long long)stats.eventsIn,
                         (unsigned long long)stats.eventsOut, (unsigned long long)stats.droppedIn,
                         (unsigned long long)stats.droppedOut,
                         (unsigned long long)io->io.positions.load(),
                         (unsigned long long)io->io.positionsKept.load(),
                         (unsigned long long)stats.aheadPlaced, (unsigned long long)stats.aheadLate,
                         (unsigned long long)stats.aheadDropped);
                out += text;
                out.insert(out.size() - 1, noteCycleJson(stats));
            }
            out += "}";
        }
        out += "]}";
        std::lock_guard<std::mutex> guard(self.lock);
        self.output = out;
        return ANTON_OK;
    });
    return withOutput(rt, c, json, 5000);
}

/* --- the host-I/O backend (include/anton_hostio.h; API 18) --- */

ANTON_EXPORT void anton_hostio_options_init(anton_hostio_options *options)
{
    if (!options) {
        return;
    }
    memset(options, 0, sizeof *options);
    options->struct_size = (int)sizeof *options;
    options->rate = 48000;
    options->max_block = 1024;
}

ANTON_EXPORT anton_hostio *anton_hostio_open(anton_runtime *rt, int slot,
                                             const anton_hostio_options *given, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkRuntime(rt);
    if (problem) {
        return nullptr;
    }
    anton_hostio_options options;
    anton_hostio_options_init(&options);
    if (!given || given->struct_size < (int)(offsetof(anton_hostio_options, max_block) + sizeof(int))) {
        fail(ANTON_EINVAL, "anton_hostio_open needs options with struct_size");
        return nullptr;
    }
    memcpy(&options, given,
           (size_t)given->struct_size < sizeof options ? (size_t)given->struct_size
                                                       : sizeof options);
    if (slot < 0 || slot > 71) {
        fail(ANTON_EINVAL, "anton_hostio_open: slot 0-71");
        return nullptr;
    }
    if (!(options.rate >= 1000 && options.rate <= 768000)) {
        fail(ANTON_EINVAL, "anton_hostio_open: rate 1000-768000 Hz");
        return nullptr;
    }
    if (options.max_block < 1 || options.max_block > 65536) {
        fail(ANTON_EINVAL, "anton_hostio_open: max_block 1-65536");
        return nullptr;
    }
    anton_hostio *io = new anton_hostio;
    io->rt = rt;
    io->slot = slot;
    io->io.slot = slot;
    const uint32_t rate = (uint32_t)llround(options.rate);
    const uint32_t maxBlock = (uint32_t)options.max_block;
    CommandPtr c = command([rt, slot, io, rate, maxBlock](Command &self) {
        SlotState &state = rt->slots[slot];
        if (state.hostio) {
            return self.failWith(ANTON_EBUSY, "slot " + std::to_string(slot)
                                                  + " has a host-I/O port already");
        }
        if (state.jack) {
            return self.failWith(ANTON_EBUSY, "slot " + std::to_string(slot)
                                                  + " has a JACK client (its source's jackname)");
        }
        if (rt->transport == ANTON_TRANSPORT_JACK) {
            for (const SlotState &other : rt->slots) {
                if (other.jack) {
                    return self.failWith(ANTON_EBUSY,
                                         "JACK clients follow the JACK transport: a host-I/O "
                                         "port following the host's too would be a second "
                                         "transport");
                }
            }
        }
        MidiCycleOptions options;
        options.clientName = "hostio:" + std::to_string(slot);
        options.transport = rt->transport == ANTON_TRANSPORT_JACK;
        options.clockPort = rt->clockPort;
        options.mainOut = state.jackOut;
        options.tagged = true;
        options.tag = slot + 1;
        options.ctrlIn = false;
        options.ownOutputs = false;
        options.threadName = "anton-hostin";
        options.source = "hostio";
        if (!io->io.start(options, rate, maxBlock)) {
            return self.failWith(ANTON_EIO, "the host-I/O port could not be started");
        }
        state.hostio = io;
        syncNotes(state);
        hostLogf("host: slot %d: a host-I/O port (%u Hz, up to %u frames a cycle), transport %s",
                 slot, rate, maxBlock, options.transport ? "followed" : "ignored");
        return ANTON_OK;
    });
    c->done = [io](int result) {
        if (result != ANTON_OK) {
            /* never handed out (a dead runtime's: never started either) */
            io->io.stop();
            delete io;
        }
    };
    /* until it is done (the next pass): a port the caller never got must
     * not be left in the slot */
    (void)timeout_ms;
    if (submit(rt, c, -1) != ANTON_OK) {
        return nullptr;
    }
    return io;
}

ANTON_EXPORT int anton_hostio_close(anton_hostio *io, int timeout_ms)
{
    HostCLocaleScope cLocale;
    if (!io) {
        return fail(ANTON_EINVAL, "anton_hostio_close: no port");
    }
    anton_runtime *rt = io->rt;
    if (rt && rt == current.load() && !rt->dead) {
        CommandPtr c = command([rt, io](Command &) {
            SlotState &state = rt->slots[io->slot];
            if (state.hostio == io) {
                state.hostio = nullptr;
            }
            return ANTON_OK;
        });
        /* until it is done: the firmware thread sends to it no more */
        (void)timeout_ms;
        const int result = submit(rt, c, -1);
        if (result != ANTON_OK) {
            /* the firmware thread may still send to it: kept */
            return result;
        }
    }
    io->io.stop();
    delete io;
    return ANTON_OK;
}

ANTON_EXPORT int anton_hostio_cycle(anton_hostio *io, anton_hostio_cycle_args *args)
{
    if (!io || !args
        || args->struct_size < (int)(offsetof(anton_hostio_cycle_args, out_count) + sizeof(int))
        || args->nframes == 0 || args->in_count < 0 || (args->in_count > 0 && !args->in)) {
        return ANTON_EINVAL;
    }
    return io->io.cycle(args);
}

/* --- Lua widgets (L3) --- */

ANTON_EXPORT int anton_request_paint(anton_runtime *rt, int slot, int control, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control <= 0 || control >= 0x4000) {
        return fail(ANTON_EINVAL, "control ids are 1-16383");
    }
    CommandPtr c = command([rt, slot, control](Command &self) {
        std::string error;
        int result = recordWidget(rt, slot, control, &error);
        return result == ANTON_OK ? ANTON_OK : self.failWith(result, error);
    });
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_widget_watch(anton_runtime *rt, int slot, int control, int on, int timeout_ms)
{
    HostCLocaleScope cLocale;
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control < 0 || control >= 0x4000 || (control == 0 && on)) {
        return fail(ANTON_EINVAL, "control ids are 1-16383 (0: every widget of the slot, with on 0)");
    }
    CommandPtr c = command([rt, slot, control, on](Command &self) {
        if (!on) {
            for (auto &entry : rt->widgets) {
                if (entry.first.first == slot && (control == 0 || entry.first.second == control)) {
                    entry.second.watched = false;
                }
            }
            for (auto it = rt->widgets.begin(); it != rt->widgets.end();) {
                it = it->second.watched ? std::next(it) : rt->widgets.erase(it);
            }
            return ANTON_OK;
        }
        std::string error;
        rt->widgets[WidgetKey(slot, control)].watched = true;
        int result = recordWidget(rt, slot, control, &error);
        if (result != ANTON_OK) {
            rt->widgets.erase(WidgetKey(slot, control));
            return self.failWith(result, error);
        }
        return ANTON_OK;
    });
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_widget_frame(anton_runtime *rt, int slot, int control, const void **ops, int *len,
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
    int problem = checkRuntime(rt);
    if (problem) {
        return problem;
    }
    if (!ops || !len || slot < 0 || slot > 71 || control <= 0 || control >= 0x4000) {
        return fail(ANTON_EINVAL, "slot 0-71, control 1-16383, ops and len");
    }
    std::lock_guard<std::mutex> guard(rt->widgetsLock);
    auto found = rt->frames.find(WidgetKey(slot, control));
    if (found == rt->frames.end()) {
        return ANTON_OK;
    }
    WidgetFrame &entry = found->second;
    entry.handed = entry.published;
    entry.handedGeneration = entry.published ? entry.generation : 0;
    if (entry.handed) {
        *ops = entry.handed->data();
        *len = (int)entry.handed->size();
    }
    if (generation) {
        *generation = entry.handedGeneration;
    }
    return ANTON_OK;
}

ANTON_EXPORT int anton_touch_control(anton_runtime *rt, int slot, int control, int event, float x, float y,
                               int id, int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control <= 0 || control >= 0x4000 || event < ANTON_TOUCH_DOWN || event > ANTON_TOUCH_DOUBLECLICK
        || !isfinite(x) || !isfinite(y) || id < 0 || id > 9) {
        return fail(ANTON_EINVAL, "control 1-16383, event ANTON_TOUCH_*, finite x and y, id 0-9");
    }
    auto coordinate = [](float v) {
        return (int)std::min(65535.0f, std::max(0.0f, roundf(v)));
    };
    const int ix = coordinate(x), iy = coordinate(y);
    CommandPtr c = command([slot, control, event, ix, iy, id](Command &self) {
        const int result = hostWidgetTouch(slot + 1, control, event, ix, iy, id);
        if (result == -1) {
            return self.failWith(ANTON_EREFUSED, "no control " + std::to_string(control)
                                                  + " in slot " + std::to_string(slot));
        }
        if (result != 0) {
            return self.failWith(ANTON_EREFUSED,
                                 "control " + std::to_string(control) + " has no touch callback");
        }
        return ANTON_OK;
    });
    return submit(rt, c, timeout_ms);
}

ANTON_EXPORT int anton_pot_control(anton_runtime *rt, int slot, int control, int pot, int event, int delta,
                             int timeout_ms)
{
    int problem = checkSource(rt, slot);
    if (problem) {
        return problem;
    }
    if (control <= 0 || control >= 0x4000 || pot < 1 || pot > 12 || event < ANTON_POT_TOUCH_DOWN
        || event > ANTON_POT_TURN_FINE || delta < -32768 || delta > 32767) {
        return fail(ANTON_EINVAL, "control 1-16383, pot 1-12, event ANTON_POT_TOUCH_DOWN.."
                               "ANTON_POT_TURN_FINE, delta -32768..32767");
    }
    CommandPtr c = command([slot, control, pot, event, delta](Command &self) {
        const int result = hostWidgetPot(slot + 1, control, pot - 1, event, delta);
        switch (result) {
            case 0:
                return ANTON_OK;
            case -1:
                return self.failWith(ANTON_EREFUSED, "no control " + std::to_string(control)
                                                      + " in slot " + std::to_string(slot));
            case -3:
                return self.failWith(ANTON_EREFUSED, "pot " + std::to_string(pot)
                                                      + " is not one of control "
                                                      + std::to_string(control) + "'s inputs");
            default:
                return self.failWith(ANTON_EREFUSED, "control " + std::to_string(control)
                                                      + " has no callback for that event");
        }
    });
    return submit(rt, c, timeout_ms);
}
