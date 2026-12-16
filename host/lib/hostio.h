/*
 * hostio.h - libanton's host-I/O backend (include/anton_hostio.h): a
 * source's MIDI exchanged with the caller's audio cycle, on the
 * backend-independent cycle of midicycle.h, the transport from the
 * caller's position (hosttransport.h), the cycle's time from a delay-locked
 * loop shared by the process's host-I/O ports.
 */
#pragma once

#include "anton_hostio.h"
#include "midicycle.h"

#include <atomic>

class HostIo
{
public:
    HostIo();
    ~HostIo();

    bool start(const MidiCycleOptions &options, uint32_t rate, uint32_t maxBlock);
    void stop(void);

    /* the audio thread */
    int cycle(anton_hostio_cycle_args *args);

    MidiCycle core;
    int slot = -1;

    /* the audio thread's own */
    /* the transport at frame 0 of the cycle; before the host gives one
     * (jalv gives none until the transport changes): stopped at frame 0,
     * as a JACK transport no one has moved, so that a pattern has seen
     * the transport stand before it rolls (the roll's first step plays) */
    struct Transport {
        bool have = true;
        bool rolling = false;
        double frame = 0;
        bool bbt = false;
        double beats = 0;    /* from bar 0, in beats */
        double beatsPerBar = 4;
        double beatUnit = 4;
        double bpm = 120;
        uint32_t lastFrames = 0; /* the last cycle's, carried on from */
    } transport;
    uint32_t rate = 48000;
    uint32_t maxBlock = 1024;
    uint64_t lastCycle = 0; /* the shared cycle it ran in last (0 none) */

    /* the cycle's output (the reserve callback's) */
    anton_hostio_cycle_args *out = nullptr;
    uint32_t outUsed = 0;
    MidiCycleInput inputs[1024];

    std::atomic<uint64_t> positions{ 0 }, positionsKept{ 0 };
};

/* the process's shared cycle (anton_stats "hostio") */
struct HostIoSharedStats {
    uint64_t cycles = 0, resets = 0, joined = 0, waits = 0;
    double usPerFrame = 0, meanFrames = 0;
};
HostIoSharedStats hostIoSharedStats(void);
