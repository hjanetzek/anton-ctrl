/*
 * midicycle.h - the MIDI of a source exchanged once per cycle of an audio
 * thread, whatever the backend: the rings in and out, the thread that hands
 * what came in to the firmware at its time, the rendering of what the
 * firmware sent at its frame, and the process's transport follower (MIDI
 * clock made from the host's transport). No JACK headers: the JACK clients
 * (jackmidi.cpp) and libanton's host-I/O backend (host/lib/hostio.cpp,
 * include/anton_hostio.h: an LV2 plugin's run()) are its two front ends.
 *
 * Threads, per client:
 *   - the backend's audio thread (real time): MidiCycle::cycle once a
 *     cycle: what came in into the ring to the delivery thread, the
 *     transport's position for the cycle (hosttransport.h) and, in one
 *     client (the transport's owner), the follower's clock; what the
 *     firmware sent rendered at its frame. It takes no lock and allocates
 *     nothing (a sem_post wakes the delivery thread).
 *   - the firmware thread: what the firmware sends (send(), sendRouted())
 *     and the tempo into the firmware (midiCyclePoll).
 *   - the delivery thread: hands what came in (and the transport's clock)
 *     to the board's ports or the tagged input, each at its time.
 * Between them single-producer single-consumer rings of records.
 *
 * The transport follower: one for the process, whatever the number of
 * clients and backends, in the cycle of the client that owns it (the first
 * started that follows the transport; when it stops another one that
 * follows takes it over, the follower's state carried on). jackmidi.h
 * describes the clock it makes.
 */
#pragma once

#include "hosttransport.h"

#include <stddef.h>
#include <stdint.h>
#include <string>

struct MidiCycleOptions {
    /* the client's name (JACK: exactly its client name; the logs and
     * anton_stats) */
    std::string clientName = "anton";
    /* follow the host's transport (--transport jack, the library's
     * ANTON_TRANSPORT_JACK): this client may run the process's transport
     * follower */
    bool transport = false;
    /* the board port (0-4) the transport's clock comes in on */
    int clockPort = 3;
    /* what midi_out carries: a board port (0-4), or -1 for 0, 1, 3, 4
     * merged */
    int mainOut = 0;
    /* the library: input as tagged messages (hostMidiInTagged), reaching
     * only the context of tag (a slot 1-72); the transport's with its own
     * tags. false: into the board's ports for every context (the
     * standalone) */
    bool tagged = false;
    int tag = 0;
    /* read CTRL in (the SysEx API); the library does not: its calls act on
     * the runtime, and the API would act on all of it */
    bool ctrlIn = true;
    /* the outputs of each port (0-6) as well as midi_out (7); false: only
     * midi_out (the host-I/O backend has one output) */
    bool ownOutputs = true;
    /* the delivery thread's name, the trace's source of what came in */
    const char *threadName = "anton-jackin";
    const char *source = "jack";
};

/* a client's counts so far (anton_stats) */
struct MidiCycleStats {
    bool running = false;
    bool shutDown = false;
    uint64_t xruns = 0, cycles = 0, eventsIn = 0, eventsOut = 0, droppedIn = 0,
             droppedOut = 0, pulses = 0;
    /* the messages made ahead (midi.at's, the modulation engine's parameter
     * targets: hostMidiOutputAhead): placed at their frame, of them after
     * their cycle (at frame 0), and dropped by their target's revision */
    uint64_t aheadPlaced = 0, aheadLate = 0, aheadDropped = 0;
    float bpm = 0;
    bool rolling = false;
};

/* the outputs: 0-4 the board's ports, 5-6 the USB HOST ports, 7 midi_out */
static const int midiCycleBoardPorts = 5;
static const int midiCycleOutPorts = 7;
static const int midiCycleMergedOut = 7;

/* a message that came in during a cycle, at its frame (in frame order per
 * port) */
struct MidiCycleInput {
    uint32_t frame;
    int port; /* 0-4 */
    const uint8_t *data;
    uint32_t length;
};

/* the cycle's times */
struct MidiCycleTimes {
    uint32_t frameTime = 0; /* the running frame counter at frame 0 */
    uint32_t nframes = 0;
    uint32_t rate = 48000;
    /* CLOCK_MONOTONIC (us): when the cycle began; what came in at frame f
     * is handed over at cycleStart + latency + f, what was sent at t goes
     * out at the frame of t + latency */
    uint64_t cycleStart = 0;
    uint64_t latency = 0;
};

/* room for a message of length bytes at frame on output (0-7; port: the
 * port it was sent on, 0-6), or null when there is none (it stays for the
 * next cycle; one that never fits is dropped) */
typedef uint8_t *(*MidiCycleReserve)(void *arg, int output, int port, uint32_t frame,
                                     uint32_t length);

class MidiCycle
{
public:
    MidiCycle();
    ~MidiCycle();
    MidiCycle(const MidiCycle &) = delete;
    MidiCycle &operator=(const MidiCycle &) = delete;

    /* the rings and the delivery thread made, the client registered (the
     * follower its own when it follows the transport and none has it) */
    bool start(const MidiCycleOptions &options);
    /* the follower passed on, the thread joined, the rings freed: the
     * backend has made sure no cycle runs any more */
    void stop(void);
    bool running(void) const;

    /* one cycle (the audio thread; real-time safe: no lock, no allocation,
     * no Lua; the callers mark the thread, hostapi.h HostRealtimeScope).
     * canQuery: this client
     * may compute the cycle's transport position from query(arg) (the
     * first client of the cycle that can, hosttransport.h). in: what came
     * in, inCount of them. reserve: where the outputs go */
    void cycle(const MidiCycleTimes &times,
               bool canQuery,
               HostTransportInput (*query)(void *arg),
               void *queryArg,
               const MidiCycleInput *in,
               size_t inCount,
               MidiCycleReserve reserve,
               void *reserveArg);

    /* a complete message the firmware sent on a board port (0-4) or a
     * USB HOST port (5, 6), firmware thread: to that port's output and, as
     * mainOut says, to midi_out */
    void send(int port, const uint8_t *message, size_t length);
    /* the same as the library's port map says: to the port's own output
     * (own), to midi_out (chain), both or neither; stamped (monotonicUs not
     * 0): placed at that time's frame, with a beat and the host
     * transport's generation (gen not 0) where the cycle's transport
     * reaches that beat (hosttransport.h) */
    /* made ahead (ahead not 0: hostMidiOutputAhead's word, midiAheadWord):
     * kept apart from the patterns' stamped messages (it need not come in
     * time order: a revision goes back), placed at its frame in time order
     * unless its target's revision voided it (hostMidiAheadDropped) */
    void sendRouted(int port, const uint8_t *message, size_t length, bool own, bool chain,
                    uint64_t monotonicUs = 0, double beats = -1, uint32_t gen = 0,
                    uint64_t ahead = 0);
    void sendAt(int port, const uint8_t *message, size_t length, uint64_t monotonicUs,
                double beats = -1, uint32_t gen = 0, uint64_t ahead = 0);

    /* the backend's: its server shut it down, an xrun */
    void markShutDown(void);
    void countXrun(void);

    /* the last cycle's period (us), 0 before one */
    uint32_t periodUs(void) const;
    /* "" before the start */
    std::string name(void) const;
    const MidiCycleOptions &options(void) const;
    MidiCycleStats stats(void) const;

    struct Impl;

private:
    Impl *impl;
};

/* --- the process's transport follower --- */

/* firmware thread, often: the transport's tempo into the firmware, a
 * client shut down by its server told */
void midiCyclePoll(void);
/* a context (tag: its slot 1-72) has run its onReady: while the transport
 * rolls, it gets Song Position and Continue just before the downbeat clock
 * of the next bar, and no other context does (the shared clock reaches it
 * from then on: hostMidiInWaitForTransport); nothing while it is stopped.
 * Any thread. */
void midiCycleTransportJoin(int tag);
struct MidiTransportStats {
    bool following = false; /* a client runs the follower */
    std::string client;     /* which */
    bool rolling = false;
    float bpm = 0;          /* 0: no BBT */
    double quarter = 0;     /* the position in quarter notes */
    int bar = 0, beat = 0, tick = 0;
    uint64_t pulses = 0, starts = 0, stops = 0, continues = 0, relocations = 0, joins = 0;
    /* cycles whose position came from the frames because the timebase
     * master's BBT did not move (a stalled tick), and stalls begun */
    uint64_t interpolatedCycles = 0, stalls = 0;
};
MidiTransportStats midiCycleTransportStats(void);
/* the BBT a backend's query saw last (the JACK client's describe) */
void midiCycleNoteBbt(int bar, int beat, int tick);
