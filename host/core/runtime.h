/*
 * runtime.h - the core both front ends share: the standalone electra
 * (host/linux/main.cpp: window, control port, command line) and the
 * zynelectra library (host/lib: the C API, include/zynelectra.h).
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
 * ze_destroy) */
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
