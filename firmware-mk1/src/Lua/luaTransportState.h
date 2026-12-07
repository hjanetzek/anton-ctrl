/**
 * @file luaTransportState.h
 *
 * @brief A preset context's transport: its internal clock, the source it
 *        follows, the pulses it measured (src/Lua/luaTransport.cpp).
 */
#pragma once

#include <stdint.h>
#include <vector>

struct ClockOutput {
    uint8_t interface;
    uint8_t port;
};

/* What the interrupt reads (armed, running, bpm, nextPulse, fraction,
 * outputs) is changed on the main loop with interrupts masked. */
constexpr uint8_t maxClockOutputs = 8;

struct InternalClock {
    volatile bool armed = false;
    volatile bool running = false;
    /* running when its context was suspended: Continue when resumed */
    bool paused = false;
    float bpm = 120.0f;
    uint32_t nextPulse = 0; /* micros() */
    double fraction = 0;    /* of a microsecond, carried */
    ClockOutput outputs[maxClockOutputs];
    uint8_t outputCount = 0;
    /* onClock() callbacks the interrupt owes, since the last hand-over */
    volatile uint32_t pulsesOwed = 0;
    /* main loop: callbacks in order: 0 clock, 1 start, 2 stop, 3 continue */
    std::vector<uint8_t> owed;
};

struct ClockSource {
    bool set = false;
    uint8_t interface = 3;
    uint8_t port = 0;
};

/* the last 25 incoming pulses, for getBpm() */
constexpr uint8_t measuredPulses = 25;

/* Where the transport the context follows is (the clock arriving from its
 * source, as the follower counts it: Start, Continue, Stop, Song Position,
 * Clock), for the modulation engine's sync (luaTransport.cpp
 * transport_beatsAt). Written on the main loop with interrupts masked; read
 * by the engine's interrupt. */
struct TransportPosition {
    bool rolling = false;
    /* clocks counted since Start (Song Position sets 6 a sixteenth) */
    int64_t pulses = 0;
    /* micros64 of the last counted clock, and of the last Stop */
    uint64_t pulseUs = 0;
    /* the length of a pulse (us): the host's tempo when it has one, else
     * the measured clock, 120 BPM before any */
    float pulseLengthUs = 60000000.0f / (24.0f * 120.0f);
    /* while stopped: the beats where it stopped and since when (a synced
     * modulation runs on at the last tempo) */
    double stoppedBeats = 0;
    uint64_t stoppedUs = 0;
};

struct TransportState {
    /* transport.enable(): its callbacks wired */
    bool enabled = false;
    TransportPosition position;
    InternalClock clock;
    ClockSource source;
    uint32_t pulseTimes[measuredPulses] = {};
    uint8_t pulseCount = 0;
    uint8_t pulseNext = 0;
};
