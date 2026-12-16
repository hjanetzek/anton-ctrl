/*
 * hosttransport.h - the host's transport as a position at a frame (S2:
 * docs/native-sequencer-plan.md §3, docs/patterns.md "Timing").
 *
 * One abstract input for the process: a backend gives, once per cycle of
 * its audio thread, where the host's transport is at the cycle's frame 0
 * (rolling, the transport's frame, BBT and tempo when the host has them).
 * The JACK clients feed it from jack_transport_query (host/linux/
 * jackmidi.cpp), libanton's host-I/O ports (an LV2 plugin's run():
 * host/lib/hostio.cpp) from time:Position (docs/lv2-plugin-plan.md). Out of it come:
 *
 *   - the position for the cycle (hostTransportCycle): quarter notes at
 *     frame 0 and per frame, and what changed (a start, a stop, a
 *     relocation), from which the JACK follower makes its MIDI clock;
 *   - the anchor for the modulation engine (luaTransport.h
 *     transportHostAnchor): the latest cycle's position at a time, so the
 *     engine makes the pattern steps ahead, each at the time the transport
 *     reaches it (exact for a steady tempo), stamped with its beat and the
 *     position's generation (a start, stop or relocation makes a new one);
 *   - the placement of such a message in the cycle that renders it
 *     (hostTransportPlace): at the frame where this cycle's position puts
 *     its beat (a tempo change since it was made moves it there), late
 *     ones at frame 0, note ons made for a position since left (a stop, a
 *     relocation) dropped.
 *
 * Real-time safe (no locks, no allocation) on the audio threads; any
 * thread reads the anchor. No firmware headers: the backends include it.
 */
#pragma once

#include <stdint.h>

/* what a backend knows of the host's transport at a cycle's frame 0 */
struct HostTransportInput {
    bool rolling = false;
    /* about to roll from here (JACK's JackTransportStarting: a cycle or
     * more at the position a start or a relocation goes to, before it
     * rolls on from there): the start is known a cycle ahead */
    bool starting = false;
    /* the transport's position, in frames */
    uint64_t frame = 0;
    /* the rest is valid (bar, beat, tick, the meter, the tempo) */
    bool bbt = false;
    int32_t bar = 1;  /* 1-based */
    int32_t beat = 1; /* 1-based */
    double tick = 0;
    double ticksPerBeat = 1920;
    double beatsPerBar = 4;
    double beatType = 4;
    double bpm = 120;
    /* the BBT is of a frame this many frames before frame 0 (JACK's
     * JackBBTFrameOffset): the position is the BBT plus those at the
     * tempo */
    bool bbtOffsetValid = false;
    uint32_t bbtOffset = 0;
};

/* the cycle a backend runs */
struct HostCycle {
    /* its running frame counter at frame 0 (JACK: jack_last_frame_time) */
    uint32_t frameTime = 0;
    uint32_t nframes = 0;
    uint32_t rate = 48000;
    /* CLOCK_MONOTONIC (us): a message stamped with this time goes out at
     * frame 0 of the cycle (the backend's own output mapping) */
    uint64_t usAt0 = 0;
    /* the board port its MIDI clock arrives on (0-4), for the anchor: the
     * preset contexts following that input follow the transport */
    int clockPort = 3;
};

/* what changed at a cycle */
static const uint8_t HostTransportSame = 0;
/* started from the top: at frame 0, or at a bar (less than a pulse or a
 * cycle after it): MIDI's Start, the bar the engine's beat 0 */
static const uint8_t HostTransportStart = 1;
/* started elsewhere: MIDI's Song Position and Continue */
static const uint8_t HostTransportContinue = 2;
static const uint8_t HostTransportStop = 3;
/* a jump while rolling (more than a pulse off): Stop, Song Position,
 * Continue */
static const uint8_t HostTransportRelocate = 4;

/* the position for one cycle */
struct HostTransportPosition {
    bool valid = false;
    bool rolling = false;
    /* not rolling yet, but it will from start at the next cycle's frame 0
     * (the change was made now: the engine makes the first steps ahead) */
    bool starting = false;
    bool bbt = false;
    bool interpolating = false; /* a stalled BBT: the position from the frames */
    uint8_t change = HostTransportSame;
    uint32_t frameTime = 0;
    uint32_t nframes = 0;
    uint32_t rate = 48000;
    uint64_t usAt0 = 0;
    int clockPort = 3;
    /* quarter notes from the transport's beat 0 at frame 0, and a frame's
     * worth (the tempo; also while stopped); the previous cycle's end */
    double start = 0;
    double perFrame = 0;
    double lastEnd = 0;
    /* the BBT's tempo (beats a minute), 0 without BBT */
    double bpm = 0;
    /* the bar frame 0 is in (quarter notes), and its length in pulses */
    double barStart = 0;
    int64_t pulsesPerBar = 96;
    /* at a start, continue or relocation: the MIDI clock's first pulse
     * (1/24 quarter notes: the downbeat after Start, the Song Position's
     * sixteenth times 6) */
    int64_t startPulse = 0;
    /* the engine's beat 0 in quarter notes: the bar the last Start came
     * at (the firmware's transport counts from there), 0 after a Continue
     * or relocation (the Song Position is absolute) */
    double origin = 0;
    /* the engine's beats at frame 0: start - origin */
    double beats = 0;
    /* the generation: the frame time (| 1) of the cycle of the last start,
     * stop or relocation (or of the first cycle); where it put the
     * transport (engine beats: a Start's downbeat, a Continue's Song
     * Position, where it stopped) and when it is there (the usAt0 of that
     * cycle, or of the next one when it was starting) */
    uint32_t gen = 0;
    double genBeats = 0;
    uint64_t genUs = 0;
    /* the generation before, and how far it played (engine beats: the end
     * of its last cycle): its notes due before that still play */
    uint32_t prevGen = 0;
    double prevEnd = 0;
};

/* The cycle's position, real time, once per cycle per client: the first
 * client of the cycle that can query the transport (canQuery) computes it
 * from query(arg) and publishes it; the others take it (waiting for one
 * that is computing it, briefly) or, when none computes it, the last one
 * carried on by the frames. False when there is none (no backend follows
 * the transport). */
bool hostTransportCycle(const HostCycle &cycle,
                        bool canQuery,
                        HostTransportInput (*query)(void *arg),
                        void *arg,
                        HostTransportPosition &out);
/* The latest position published (any thread); false when there is none. */
bool hostTransportLatest(HostTransportPosition &out);
/* No backend follows the transport any more: the position is gone, the
 * next one starts afresh. Any thread, with no cycle running. */
void hostTransportReset(void);

/* where a message stamped with a beat and a generation (the engine's
 * pattern notes) goes in the cycle: a frame (0 .. nframes - 1), or */
static const int64_t HostPlaceLater = -1; /* a later cycle's */
static const int64_t HostPlaceDrop = -2;  /* not at all (a note on made for a position left) */
int64_t hostTransportPlace(const HostTransportPosition &cycle,
                           double beats,
                           uint32_t gen,
                           bool noteOn,
                           bool *late = nullptr);

/* the figures (anton_stats "jack" transport): messages placed by their
 * beat, late ones (at frame 0), note ons dropped */
struct HostTransportStats {
    uint64_t placed = 0, late = 0, dropped = 0, waits = 0, carried = 0;
};
HostTransportStats hostTransportStats(void);
