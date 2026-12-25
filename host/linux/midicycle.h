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
    /* note ids and expression (API 22, docs/mpe-plan.md A2-A4, N1): the
     * ids the input stage gave; the expressions placed (as poly pressure)
     * and dropped (an encoding without them); the note ring: attached, its
     * records written, dropped (full), written while no cursor read (none:
     * skipped), cursors its watchdog evicted */
    uint64_t idsIn = 0, expressionPlaced = 0, expressionDropped = 0;
    /* (API 26) expressions not placed because their note's on was: a note
     * made ahead for a transport position left (a stop, a relocation) is
     * dropped at placing, and so are its expressions, placed by time */
    uint64_t expressionOrphaned = 0;
    bool ringAttached = false;
    uint64_t ringRecords = 0, ringDropped = 0, ringNoReader = 0, ringEvicted = 0;
    /* (N3, API 28) the notes' expressions as UMP records in the note ring
     * (among the records): written, of them clamped (pitch beyond +-48),
     * written after their note's on (they came before it), never matched
     * (10 ms without their note's on), not written (their note ended) */
    uint64_t ringExpressions = 0, ringClamped = 0, ringWaited = 0, ringUnmatched = 0,
             ringEnded = 0;
    /* the note ring read (N2, docs/note-ids-plan.md "As built (N2)"): one
     * attached, the cursor live now; its records taken (each a message
     * with zynthian's id), of them before their cycle (at frame 0); the
     * port events on the chain's input they replaced (the same frame and
     * bytes) and those without a record (another source: stand-ins);
     * records skipped (no MIDI 1.0 message of 1-3 bytes); the cursor's
     * resumes after the producer's watchdog evicted it, claims refused
     * (every cursor taken), rings let go (detached or replaced) */
    bool ringInAttached = false, ringInLive = false;
    uint64_t ringInRecords = 0, ringInStale = 0, ringInDuplicates = 0, ringInPortOnly = 0,
             ringInSkipped = 0, ringInResumes = 0, ringInRefused = 0, ringInDetaches = 0;
    /* (N3, API 28) the read ring's UMP expression records taken (among the
     * records), those for an id without a note on there (none, or ended:
     * dropped) */
    uint64_t ringInExpressions = 0, ringInUnknown = 0;
    /* MPE (API 24, docs/mpe-plan.md B2, B3): the input stage's decoding
     * (expressions given notes, zone changes learned from MCM, each input
     * port's zones now: lower | upper << 8), the outputs' encoding (notes
     * on voices, of them steals, setups sent: MCM and RPN 0, expressions
     * sent, those without a voice, ends: every note off at a change, voices
     * freed after their tail, messages without room) */
    uint64_t mpeExpressionsIn = 0, mpeZoneChanges = 0;
    /* (API 28) the channels whose role a ring record's flags set (MPE: a
     * member, MASTER: its zone's master) */
    uint64_t mpeMarked = 0;
    int mpeZones[5] = {};
    uint64_t mpeNotes = 0, mpeSteals = 0, mpeSetups = 0, mpeExpressionsOut = 0,
             mpeUnmatched = 0, mpeEnds = 0, mpeFreed = 0, mpeDropped = 0;
    /* (API 26) expressions that came before their note's on, sent after it */
    uint64_t mpeWaited = 0;
    unsigned mpeActive = 0; /* bit p: output p (7 midi_out) encodes MPE */
    /* (API 27, docs/note-ids-plan.md "As built: one note on per id") the
     * copies dropped on the outputs that keep one note on per id (the note
     * ring's, an MPE encoder's): note ons, their note offs, expressions;
     * ids let go while their note sounded (the table full) */
    uint64_t dupOns = 0, dupOffs = 0, dupExpressions = 0, dupEvicted = 0;
    /* (API 27, host/bsp/hostfollow.h) the parents followed: taken in, let
     * go while in use (full); children followed, refused (16 a parent);
     * starting values sent, expressions passed on; a cycle's expressions
     * beyond the table; parents and children now */
    uint64_t followParents = 0, followEvicted = 0, followChildren = 0, followFull = 0,
             followStarts = 0, followPassed = 0, followOverflow = 0;
    int followSounding = 0, followSoundingChildren = 0;
    /* (API 28) children made "during the parent's life" whose note on came
     * at or after their parent's end: note ons not placed, their note offs
     * not placed (an output each) */
    uint64_t followAfterEnd = 0, followAfterEndOffs = 0;
    /* (API 28) channel-wide expressions taken in (a zone master's, a plain
     * channel's), groups (zones, plain channels) let go, the table full */
    uint64_t followWide = 0, followGroupsEvicted = 0;
    float bpm = 0;
    bool rolling = false;
};

/* the outputs: 0-4 the board's ports, 5-6 the USB HOST ports, 7 midi_out */
static const int midiCycleBoardPorts = 5;
static const int midiCycleOutPorts = 7;
static const int midiCycleMergedOut = 7;

/* an output's encoding (the port map's "encoding", API 22): what its notes'
 * expressions and ids become (docs/mpe-plan.md A4, A5) */
enum MidiCycleEncoding {
    MidiEncodingDefault = 0, /* ids where a note ring is attached, else plain */
    MidiEncodingPlain = 1,   /* notes as they are, pressure as poly pressure,
                                the other expressions dropped (counted) */
    MidiEncodingMpe = 2,     /* MPE (B3, zynmpe): notes on the member channels
                                of a zone (setMpeOut), expressions as their
                                bend, pressure and CC 74 */
    MidiEncodingIds = 3,     /* plain, and on midi_out each message into the
                                note ring with its id (N1), each note's pitch,
                                pressure and timbre a UMP record (N3); plain
                                without one */
};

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
    /* the messages above carry their note's id from the sink
     * (hostMidiOutputNote, read here). An expression for note id sounding
     * on channel (0-15) and key, firmware thread: routed as a message
     * (own, chain; send()'s rule for sendExpression), stamped or not; each
     * output encodes it (setEncoding) */
    void sendExpressionRouted(int port, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                              float value, bool own, bool chain, uint64_t monotonicUs = 0,
                              uint64_t ahead = 0);
    void sendExpression(int port, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                        float value, uint64_t monotonicUs = 0, uint64_t ahead = 0);
    /* an output's encoding (port 0-6: the messages sent on that port, to
     * its own output and to midi_out), firmware thread */
    void setEncoding(int port, int encoding);
    int encoding(int port) const;
    /* MPE (host/bsp/hostmpe.h), firmware thread: an output port's zone
     * (0-6; HostMpeOutSettings::pack, 0 the defaults: the lower zone, 15
     * members, 48 and 2 semitones, a 500 ms tail) and an input port's
     * decoding (0-4; HostMpeInSettings::pack, 0 the defaults: learned from
     * the MCM), applied at the next cycle */
    void setMpeOut(int port, uint64_t settings);
    void setMpeIn(int port, uint64_t settings);
    /* the source's note rings (zynring v2, records zynring_midi; NULL none):
     * the one written (the messages on midi_out of the outputs encoded
     * "ids"), the one read (N2: the router's output ring of the source's
     * chain; the cycle claims a cursor on it, takes each cycle's records
     * as what came in on Port 1 with their ids, the port's events they
     * duplicate dropped). Not the audio thread: returns once no cycle uses
     * the old ones (at most a second; the old in ring's cursor given back).
     * False: not a ring of zynring v2 */
    bool setNoteRings(void *outRing, void *inRing);
    void *noteOutRing(void) const;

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
