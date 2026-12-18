/*
 * runtime.h - the core both front ends share: the standalone anton
 * (host/linux/main.cpp: window, control port, command line) and the
 * library libanton (host/lib: the C API, include/anton.h).
 *
 * The firmware runs on one thread, the firmware thread: initialise() once,
 * then the main loop until quitRequested. Each pass runs the due
 * IntervalTimer callbacks (the "ISRs"), one TaskScheduler pass
 * (processEvents(), as bsp/main.cpp) and the idle work: the front end's
 * hook, the queued input, the MIDI ports, the JACK client's tempo. The idle
 * work also runs while the firmware waits in delay().
 *
 * No firmware headers here (the host's flags).
 */
#pragma once

#include "hostapi.h"

#include <atomic>
#include <stddef.h>
#include <stdint.h>

/* the main loop's figures */
struct LoopStats {
    uint64_t passes;          /* main loop passes (TaskScheduler executions) */
    uint32_t longestPassUs;   /* the longest pass since the main loop began */
    uint32_t mainLoopSinceMs; /* when the main loop began */
};
extern LoopStats loopStats;

/* the main loop ends at its next pass (the control port's "quit", a signal,
 * anton_destroy) */
extern std::atomic<bool> quitRequested;

struct RuntimeHooks {
    /* the front end's work, first in each idle pass (the control port, the
     * library's commands); may be null */
    void (*idle)(void) = nullptr;
    /* the front end's work, last in each idle pass (the window's copy of
     * the panel); may be null */
    void (*idleLate)(void) = nullptr;
    /* the front end's work between two main loop passes only, never from
     * inside delay() (what changes the firmware's state: the library's
     * commands); may be null */
    void (*betweenPasses)(void) = nullptr;
    /* once: the firmware is in its main loop and the presets loaded at the
     * start have run their onReady (at the latest 60 s after the main loop
     * began) */
    void (*ready)(void) = nullptr;
};

/* the firmware on the calling thread, which becomes the firmware thread:
 * initialise() and the main loop until quitRequested */
void runtimeRunFirmware(const RuntimeHooks &hooks);

/* the firmware thread's load: the share of the last second it spent
 * working rather than sleeping (0-1), and the main loop is running */
double runtimeLoad(void);
bool runtimeInMainLoop(void);

/* a sample a preset sent into a data pipe (pipe.send; the firmware calls
 * hostPipeOut): handed to each tap, on the firmware thread. Up to four. */
typedef void (*PipeTap)(uint8_t bank, uint8_t slot, const char *name, float value,
                        uint32_t timeUs);
void runtimeAddPipeTap(PipeTap tap);

/* API next (lane lookahead, docs/lane-lookahead-plan.md): the records of
 * the timestamped lanes, apart from the samples above (which feed the
 * latest-value table and the control port's lane tap: the value at now).
 * The firmware calls hostPipeRecord (luaPipe.cpp): pipe.send's sample as it
 * is sent, the modulation engine's samples (ahead of their time while a
 * lookahead is asked for, else at it) and its revision markers ("the lane
 * changes from timeUs on": HOST_PIPE_MARKER, value unused). On the firmware
 * thread (the engine's from its timer interrupt): nothing allocated. One
 * tap (the library's ring). */
#define HOST_PIPE_SAMPLE 0 /* the modulation engine's */
#define HOST_PIPE_MARKER 1
#define HOST_PIPE_SENT 2   /* a script's pipe.send */
typedef void (*PipeRecordTap)(uint8_t bank, uint8_t slot, const char *name, float value,
                              uint32_t timeUs, int kind);
void runtimeSetPipeRecordTap(PipeRecordTap tap);
/* the lookahead the engine publishes its samples with (us, 0: none, at
 * most 100000) and a generation the host renews to have every ahead lane
 * revised from now (a jump in its time mapping); the engine reads both at
 * each tick (hostLaneLookaheadUs, hostLaneReviseGen), any thread sets them */
void runtimeSetLaneLookahead(uint32_t us);
void runtimeReviseLanes(void);
uint32_t hostLaneLookaheadUs(void);
uint32_t hostLaneReviseGen(void);
/* whether the source in bank/slot has outputs of a host's own (anton.lv2:
 * the slot has a host-I/O port), where a modulation's {output = N} targets
 * go (the lanes "outN"); without, they are inert (luaModulation.cpp). The
 * firmware asks when a modulation is made; the library answers (firmware
 * thread). None set: false. */
typedef bool (*SlotOutputsQuery)(uint8_t bank, uint8_t slot);
void runtimeSetSlotOutputs(SlotOutputsQuery query);
bool hostSlotHasOutputs(uint8_t bank, uint8_t slot);
