/*
 * runtime.cpp - the firmware thread both front ends share (see runtime.h).
 */
#include "runtime.h"
#include "midi.h"
#include "midicycle.h"

#include <pthread.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

LoopStats loopStats = {};
std::atomic<bool> quitRequested{ false };

static RuntimeHooks hooks;
static std::atomic<bool> inMainLoop{ false };
static std::atomic<double> load{ 0 };

static uint64_t nowMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* --- the data pipes' samples (the firmware's hostPipeOut) --- */

static const int maxPipeTaps = 4;
static std::atomic<PipeTap> pipeTaps[maxPipeTaps];

void runtimeAddPipeTap(PipeTap tap)
{
    for (auto &slot : pipeTaps) {
        PipeTap none = nullptr;
        if (slot.compare_exchange_strong(none, tap)) {
            return;
        }
    }
}

/* firmware thread (apps/controller/src/Lua/luaPipe.cpp); nothing is
 * allocated */
void hostPipeOut(uint8_t bank, uint8_t slot, const char *name, float value, uint32_t timeUs)
{
    for (auto &entry : pipeTaps) {
        if (PipeTap tap = entry.load()) {
            tap(bank, slot, name, value, timeUs);
        }
    }
}

/* --- the lane records (API next: lane lookahead) --- */

static std::atomic<PipeRecordTap> pipeRecordTap{ nullptr };
static std::atomic<uint32_t> laneLookaheadUs{ 0 };
static std::atomic<uint32_t> laneReviseGen{ 0 };

void runtimeSetPipeRecordTap(PipeRecordTap tap)
{
    pipeRecordTap.store(tap);
}

void runtimeSetLaneLookahead(uint32_t us)
{
    laneLookaheadUs.store(us > 100000 ? 100000 : us, std::memory_order_relaxed);
}

void runtimeReviseLanes(void)
{
    laneReviseGen.fetch_add(1, std::memory_order_relaxed);
}

/* the firmware's (luaPipe.cpp, luaModulation.cpp); firmware thread */
void hostPipeRecord(uint8_t bank, uint8_t slot, const char *name, float value,
                    uint32_t timeUs, int kind)
{
    if (PipeRecordTap tap = pipeRecordTap.load(std::memory_order_acquire)) {
        tap(bank, slot, name, value, timeUs, kind);
    }
}

uint32_t hostLaneLookaheadUs(void)
{
    return laneLookaheadUs.load(std::memory_order_relaxed);
}

uint32_t hostLaneReviseGen(void)
{
    return laneReviseGen.load(std::memory_order_relaxed);
}

static std::atomic<SlotOutputsQuery> slotOutputs{ nullptr };

void runtimeSetSlotOutputs(SlotOutputsQuery query)
{
    slotOutputs.store(query);
}

bool hostSlotHasOutputs(uint8_t bank, uint8_t slot)
{
    SlotOutputsQuery query = slotOutputs.load(std::memory_order_acquire);
    return query && query(bank, slot);
}

/* --- the firmware thread --- */

static void firmwareIdle(void)
{
    /* what is allocated here is the host's (replies, frame copies) */
    HostHeapUncounted host;
    if (hooks.idle) {
        hooks.idle();
    }
    hostInputPoll();
    /* the firmware's set and page, for the front ends and the row muxing */
    hostControlSetPoll();
    midiPoll();
    midiCyclePoll();
    if (hooks.idleLate) {
        hooks.idleLate();
    }
}

double runtimeLoad(void)
{
    return load;
}

bool runtimeInMainLoop(void)
{
    return inMainLoop;
}

void runtimeRunFirmware(const RuntimeHooks &frontEnd)
{
    hooks = frontEnd;
    /* named, unless it is the process's main thread (the headless
     * standalone: its name is the process's) */
    if (getpid() != (pid_t)syscall(SYS_gettid)) {
        pthread_setname_np(pthread_self(), "anton-fw");
    }
    hostSetFirmwareThread();
    /* the control port, the library's commands and the input are served
     * also while the firmware waits */
    hostSetIdleHandler(firmwareIdle);
    /* what the firmware sent goes out, also from inside a repaint (TODO.md
     * R5a): every 250 us, as the DIN lines and the USB host sockets send at
     * once on the unit; the USB device port's partly filled packet at the
     * start of each frame, every millisecond (hostMidiPollOutput) */
    hostAddTimer(midiPollOutput, 250);
    hostLogf("host: initialise");
    initialise();
    hostLogf("host: main loop");

    loopStats.mainLoopSinceMs = (uint32_t)(nowMicros() / 1000);
    hostStallsStart();
    const uint64_t mainLoopStart = nowMicros();
    inMainLoop = true;
    bool announced = false;
    uint64_t windowStart = nowMicros();
    uint64_t slept = 0;
    while (!quitRequested) {
        uint64_t start = nowMicros();
        hostRunDueTimers();
        processEvents();
        hostRunDueTimers();
        uint32_t took = (uint32_t)(nowMicros() - start);
        if (took > loopStats.longestPassUs) {
            loopStats.longestPassUs = took;
        }
        loopStats.passes++;
        firmwareIdle();
        if (hooks.betweenPasses) {
            HostHeapUncounted host;
            hooks.betweenPasses();
        }
        /* the ready hook, once the presets loaded at the start have run
         * their onReady (or after 60 s, whatever they do) */
        if (!announced) {
            int foreground;
            if (hostPresetsSettled(&foreground) || nowMicros() - mainLoopStart > 60000000) {
                announced = true;
                if (hooks.ready) {
                    hooks.ready();
                }
            }
        }

        /* idle: until the next timer, at most 100 us (the 1 ms tasks and
         * the 500 us MIDI timer keep their rates) */
        double next = hostNextTimerDueIn();
        uint64_t sleep = next < 100 ? (uint64_t)next : 100;
        if (sleep > 0) {
            const uint64_t before = nowMicros();
            timespec t = { 0, (long)sleep * 1000 };
            nanosleep(&t, nullptr);
            slept += nowMicros() - before;
        }
        const uint64_t now = nowMicros();
        if (now - windowStart >= 1000000) {
            const double busy = 1.0 - (double)slept / (double)(now - windowStart);
            load = busy < 0 ? 0 : busy;
            windowStart = now;
            slept = 0;
        }
    }
    inMainLoop = false;
}
