/*
 * midicycle.cpp - a source's MIDI once per cycle of an audio thread, and the
 * process's transport follower (see midicycle.h; the follower's clock:
 * jackmidi.h). Moved here from jackmidi.cpp so that the JACK clients and
 * libanton's host-I/O backend share it.
 *
 * The follower (one for the process): its position in quarter notes is the
 * cycle's (hosttransport.h: from the BBT fields when the host gives them,
 * else from the frame and the last tempo). The clock it feeds:
 *   - stopped -> rolling: Start (FA) when the transport starts at frame 0 or
 *     at a bar (less than a pulse or a cycle after it: the bar's downbeat
 *     pulse follows at once, the first Clock after Start being the
 *     downbeat), otherwise Song Position (F2, the next sixteenth) and
 *     Continue (FB);
 *   - rolling: a Clock (F8) at every 1/24 quarter note of the position, at
 *     its frame: phase-locked to the bar, at the transport's tempo;
 *   - a jump while rolling (a relocation, more than a pulse off): Stop, Song
 *     Position, Continue;
 *   - rolling -> stopped: Stop (FC);
 *   - a join (midiCycleTransportJoin: a preset that has run its onReady
 *     while the transport rolls): Song Position and Continue for that
 *     context only, just before the downbeat clock of the next bar.
 * All of these reach every context (tag 0) but a join's and the clock,
 * which reaches every context but those loaded since the last Start or
 * Continue that reached every one, until their join (hostMidiTagTransport:
 * a preset counting clocks from its load is not out of phase meanwhile).
 * The tempo (beats_per_minute while BBT is valid, 0 otherwise) goes to the
 * firmware's transport (hostSetTransportClock): transport.getTempo(),
 * getBpm() and the presets' internal clocks follow it.
 */
#include "midicycle.h"
#include "hostapi.h"
#include "hostlocale.h"
#include "hosttransport.h"
#include "hostnotes.h"
#include "hostmpe.h"
#include "hostfollow.h"
#include "hostringexpr.h"
#include "midi.h"
/* zynthian's ring (zynlibs/zynring.h, vendored byte for byte: the note
 * ring of N1, docs/note-ids-plan.md) */
#include "../../third_party/zynring/zynring.h"

#include <algorithm>
#include <atomic>
#include <errno.h>
#include <math.h>
#include <mutex>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <time.h>
#include <vector>

/* the flags of zynring_midi Anton sets, zynring.h's (REPLAY,
 * docs/note-ids-plan.md §7: a derived note takes its parent's modulation
 * from the parent's start; none: during the parent's life) */
static_assert(hostNoteFlagDerived == ZYNRING_MIDI_DERIVED, "the flags are zynring's");
static_assert(hostNoteFlagStandin == ZYNRING_MIDI_STANDIN, "the flags are zynring's");
static_assert(hostNoteFlagReplay == ZYNRING_MIDI_REPLAY, "the flags are zynring's");
static_assert(hostNoteOrigin == ZYNRING_ID_ANTON, "Anton's origin");

namespace
{

uint64_t monotonicMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* --- a single-producer single-consumer ring of records --- */

struct RecordHeader {
    uint64_t timeUs;  /* CLOCK_MONOTONIC: when it is due (in) or was sent (out) */
    double beats;     /* out, timed, gen not 0: its beat on the host's transport */
    uint32_t length;  /* bytes after the header */
    uint32_t gen;     /* out, timed: the transport's generation it was made in (0: none) */
    uint8_t port;     /* board port; in: | 0x80 for the transport's own */
    uint8_t tag;      /* in, the transport's own: its context, 0 all, 0xFF the clock */
    uint8_t noteOn;   /* out: a note on (dropped when made for a position left) */
    uint8_t noteFlags; /* out: the note's record flags (hostnotes.h) */
    uint8_t exprKind; /* an expression (HostExpr*; out: instead of bytes, length 0;
                         in: the one the message carries) */
    uint8_t exprChannel, exprKey; /* out, an expression: its note's channel and key */
    uint8_t follow;   /* out, a note on: the parent's expressions it follows (API 27) */
    uint64_t ahead;   /* out, made ahead: hostMidiOutputAhead's word (0: not) */
    uint32_t noteId;  /* the note's id (0: none) */
    uint32_t parent;  /* out: the note it was made from */
    float exprValue;
    float amount;     /* out, a note on that follows: the part of them */
};

class Ring
{
public:
    explicit Ring(size_t capacity)
    {
        size_t size = 1;
        while (size < capacity) {
            size <<= 1;
        }
        buffer.resize(size);
        mask = size - 1;
    }

    /* producer: a whole record or nothing */
    bool write(const RecordHeader &header, const uint8_t *data)
    {
        const size_t head = writeIndex.load(std::memory_order_relaxed);
        const size_t tail = readIndex.load(std::memory_order_acquire);
        const size_t need = sizeof header + header.length;
        if (buffer.size() - (head - tail) < need) {
            return (false);
        }
        copyIn(head, &header, sizeof header);
        copyIn(head + sizeof header, data, header.length);
        writeIndex.store(head + need, std::memory_order_release);
        return (true);
    }

    /* consumer: the next record's header, false when there is none */
    bool peek(RecordHeader &header) const
    {
        const size_t tail = readIndex.load(std::memory_order_relaxed);
        const size_t head = writeIndex.load(std::memory_order_acquire);
        if (head - tail < sizeof header) {
            return (false);
        }
        copyOut(tail, &header, sizeof header);
        return (true);
    }

    /* consumer: the peeked record's bytes */
    void data(const RecordHeader &header, uint8_t *out) const
    {
        copyOut(readIndex.load(std::memory_order_relaxed) + sizeof header, out, header.length);
    }

    void pop(const RecordHeader &header)
    {
        const size_t tail = readIndex.load(std::memory_order_relaxed);
        readIndex.store(tail + sizeof header + header.length, std::memory_order_release);
    }

private:
    void copyIn(size_t at, const void *from, size_t n)
    {
        const uint8_t *p = (const uint8_t *)from;
        size_t start = at & mask;
        size_t first = std::min(n, buffer.size() - start);
        memcpy(&buffer[start], p, first);
        memcpy(&buffer[0], p + first, n - first);
    }

    void copyOut(size_t at, void *to, size_t n) const
    {
        uint8_t *p = (uint8_t *)to;
        size_t start = at & mask;
        size_t first = std::min(n, buffer.size() - start);
        memcpy(p, &buffer[start], first);
        memcpy(p + first, &buffer[0], n - first);
    }

    std::vector<uint8_t> buffer;
    size_t mask = 0;
    std::atomic<size_t> writeIndex{ 0 };
    std::atomic<size_t> readIndex{ 0 };
};

const int boardPorts = midiCycleBoardPorts; /* 0-4: the inputs, and the first outputs */
const int outPorts = midiCycleOutPorts;     /* the board's five, the USB HOST ports (5, 6) */

/* the events of one cycle, sorted by time before they go into the ring */
struct CycleEvent {
    uint64_t timeUs;
    uint8_t port;
    uint8_t tag;
    const uint8_t *data;
    uint32_t length;
    uint8_t own[3];
    /* the input stage's: the note's id, the expression it carries */
    uint8_t exprKind;
    uint32_t noteId;
    float exprValue;
    /* its frame in the cycle (the input's) */
    uint32_t frame;
    /* (N3) an expression without a message (length 0): its note's channel
     * and key */
    uint8_t exprChannel, exprKey;
    /* a note ring's record's flags (0 none): MPE, MASTER for the decoder */
    uint8_t ringFlags;
};
const size_t maxCycleEvents = 1024;
/* the note ring's records taken a cycle (more: the rest the next cycle) */
const size_t maxRingIn = 512;
/* the input port the note ring stands for: Port 1 (the chain's, the first
 * input zynthian's autoconnect connects) */
const int ringInPort = 0;
/* (N3) the data of an expression without a message (never read: length 0) */
const uint8_t exprOnlyData[1] = { 0 };

/* a message made ahead, taken from its ring by the audio thread and kept
 * there until its cycle (in time order; the same time in the order they
 * came) */
struct Staged {
    uint64_t timeUs;
    uint32_t rev;
    uint16_t key;
    uint8_t port;
    uint8_t length;
    uint8_t data[4];
    /* the note's (an expression: length 0) */
    uint32_t noteId;
    uint32_t parent;
    uint8_t noteFlags;
    uint8_t exprKind;
    uint8_t exprChannel;
    uint8_t exprKey;
    float exprValue;
    uint8_t follow;
    float amount;
};
const size_t maxStaged = 512;

/* the parts of an ahead word (hostapi.h midiAheadWord) */
inline uint16_t aheadKey(uint64_t word)
{
    return (uint16_t)((word >> 32) & 0xFFFF);
}
inline uint32_t aheadRev(uint64_t word)
{
    return (uint32_t)word;
}

} // namespace

/* --- a client --- */

struct MidiCycle::Impl {
    bool started = false;
    MidiCycleOptions options;
    std::string clientName;

    Ring *inRing = nullptr;            /* audio thread -> delivery thread */
    Ring *outRings[outPorts + 1] = {}; /* firmware thread -> audio thread; [7] merged */
    /* the same, messages stamped with a time ahead (the modulation engine's
     * patterns, sendRoutedAt): in time order, each placed at its frame,
     * merged with the others */
    Ring *timedRings[outPorts + 1] = {};
    /* the same, made ahead to the MIDI horizon (midi.at's held messages,
     * the modulation engine's parameter targets): not in time order (a
     * revision goes back), so the audio thread takes them out into its own
     * staging, in time order, and places them from there */
    Ring *aheadRings[outPorts + 1] = {};
    Staged *staged[outPorts + 1] = {};
    size_t stagedCount[outPorts + 1] = {};
    sem_t inReady;
    std::atomic<bool> stopping{ false };
    std::atomic<bool> shutDown{ false };
    bool reported = false; /* the firmware thread's: the shutdown told */
    std::thread deliverer;

    std::atomic<uint64_t> eventsIn{ 0 };
    std::atomic<uint64_t> eventsOut{ 0 };
    std::atomic<uint64_t> droppedIn{ 0 };
    std::atomic<uint64_t> droppedOut{ 0 };
    std::atomic<uint64_t> cycles{ 0 };
    std::atomic<uint64_t> xruns{ 0 };
    std::atomic<uint32_t> periodUs{ 0 };
    std::atomic<uint64_t> aheadPlaced{ 0 };
    std::atomic<uint64_t> aheadLate{ 0 };
    std::atomic<uint64_t> aheadDropped{ 0 };
    std::atomic<uint64_t> idsIn{ 0 };
    std::atomic<uint64_t> expressionPlaced{ 0 };
    std::atomic<uint64_t> expressionDropped{ 0 };
    std::atomic<uint64_t> expressionOrphaned{ 0 };
    /* the audio thread's: the ids of the note ons lately dropped at placing
     * (made for a transport position left), per output: their expressions
     * dropped too (API 26) */
    static const int droppedOnsKept = 32;
    uint32_t droppedOns[outPorts + 1][droppedOnsKept] = {};
    uint8_t droppedOnsNext[outPorts + 1] = {};
    bool onDropped(int p, uint32_t id) const
    {
        for (int k = 0; id && k < droppedOnsKept; k++) {
            if (droppedOns[p][k] == id) {
                return true;
            }
        }
        return false;
    }
    void rememberDroppedOn(int p, uint32_t id)
    {
        droppedOns[p][droppedOnsNext[p]] = id;
        droppedOnsNext[p] = (uint8_t)((droppedOnsNext[p] + 1) % droppedOnsKept);
    }
    /* the audio thread's: the ids of the children whose note on was not
     * placed on output p because their parent had ended at or before it
     * (afterParentEnd), so that their note offs and poly pressure are not
     * placed either */
    uint32_t afterEndIds[outPorts + 1][droppedOnsKept] = {};
    uint8_t afterEndNext[outPorts + 1] = {};
    uint64_t afterEndOns = 0, afterEndOffs = 0;
    std::atomic<uint64_t> followAfterEnd{ 0 }, followAfterEndOffs{ 0 };
    /* a note message for output p made "during the parent's life" (a parent,
     * no REPLAY flag) at frame of this cycle (its own: before any clamping)
     * whose parent's note off came in at or before that frame (the parent's
     * end on the outputs' timeline: where a message the firmware sent at the
     * note off's time lands): true, not to be placed; its note off and poly
     * pressure after it the same (docs/note-ids-plan.md "As built: children
     * after their parent's end") */
    bool afterParentEnd(int p, const uint8_t *data, uint32_t length, uint32_t id,
                        uint32_t parent, uint8_t flags, int64_t frame, uint64_t cycleStart,
                        uint64_t latency)
    {
        if (length < 2 || !id || p < 0 || p > outPorts) {
            return false;
        }
        const uint8_t type = data[0] & 0xF0;
        if (type == 0x90 && length >= 3 && data[2] > 0) {
            if (!follow.afterEnd(parent, flags, frame, cycleStart, latency, rate)) {
                return false; /* made in its life (or none, or a replay): plays */
            }
            afterEndIds[p][afterEndNext[p]] = id;
            afterEndNext[p] = (uint8_t)((afterEndNext[p] + 1) % droppedOnsKept);
            /* (its expressions not placed either) */
            rememberDroppedOn(p, id);
            afterEndOns++;
            return true;
        }
        if (type != 0x80 && type != 0x90 && type != 0xA0) {
            return false;
        }
        for (int k = 0; k < droppedOnsKept; k++) {
            if (afterEndIds[p][k] == id) {
                if (type != 0xA0) {
                    afterEndOffs++;
                }
                return true;
            }
        }
        return false;
    }
    std::atomic<uint64_t> ringRecords{ 0 };
    std::atomic<uint64_t> ringDropped{ 0 };
    std::atomic<uint64_t> ringNoReader{ 0 };
    std::atomic<uint64_t> ringEvicted{ 0 };
    /* N3 (API 28, hostringexpr.h): the notes' expressions as UMP records in
     * the note ring, each after its id's note on: the ids whose note on the
     * ring has (for the ring ringNotesFor), the expressions waiting for
     * their note's on (10 ms at most), the audio thread's; the records
     * written, of them clamped (pitch beyond +-48), written after their
     * note's on came, never matched, not written for a note ended */
    HostRingNotes<256> ringOutNotes;
    HostRingPending<32> ringPending;
    zynring *ringNotesFor = nullptr;
    uint32_t cycleFrameTime = 0;
    std::atomic<uint64_t> ringExpressions{ 0 }, ringClamped{ 0 }, ringWaited{ 0 },
        ringUnmatched{ 0 }, ringEnded{ 0 };

    /* the outputs' encodings (MidiCycleEncoding; the firmware thread's) */
    std::atomic<uint8_t> encodings[outPorts] = {};
    /* MPE (B2, B3; host/bsp/hostmpe.h): the inputs' decoding and the
     * outputs' zones as asked (HostMpe*Settings::pack, the firmware
     * thread's), the decoders and encoders (the audio thread's): an encoder
     * per output, midi_out's with the settings of the lowest port encoded
     * mpe */
    std::atomic<uint64_t> mpeInAsked[boardPorts] = {};
    std::atomic<uint64_t> mpeOutAsked[outPorts] = {};
    HostMpeDecoder mpeIn[boardPorts];
    HostMpeEncoder mpeOut[outPorts + 1];
    mpe_msg mpeMessages[hostMpeMaxMessages];
    uint64_t framesRun = 0; /* the frames of the cycles so far (the tails' clock) */
    std::atomic<uint64_t> mpeMarked{ 0 };
    std::atomic<uint64_t> mpeExpressionsIn{ 0 }, mpeZoneChanges{ 0 }, mpeNotes{ 0 },
        mpeSteals{ 0 }, mpeSetups{ 0 }, mpeExpressionsOut{ 0 }, mpeUnmatched{ 0 }, mpeEnds{ 0 },
        mpeFreed{ 0 }, mpeDropped{ 0 }, mpeWaited{ 0 };
    std::atomic<int> mpeZones[boardPorts] = {};
    std::atomic<uint8_t> mpeActive{ 0 }; /* bit p: output p encodes MPE now */
    /* the note rings: as asked (setNoteRings), and the one the cycle writes
     * (taken at its start); inCycle while a cycle runs, so that the asker
     * knows when the old one is let go */
    std::atomic<zynring *> outRingAsked{ nullptr };
    std::atomic<zynring *> inRingAsked{ nullptr };
    zynring *outRing = nullptr;
    std::atomic<bool> inCycle{ false };
    std::atomic<uint64_t> ringCycles{ 0 };
    /* the input stage's notes (the audio thread's: the plain decoder) */
    HostNoteTable<256> inNotes;
    /* (API 27) one note on per id on each output that writes the note
     * ring or encodes MPE (hostnotes.h HostIdDedupe), the parents followed
     * (hostfollow.h), both the audio thread's */
    HostIdDedupe<256> dedupe[outPorts + 1];
    HostFollow follow;
    std::atomic<uint64_t> dupOns{ 0 }, dupOffs{ 0 }, dupExpressions{ 0 }, dupEvicted{ 0 };
    std::atomic<uint64_t> followParents{ 0 }, followEvicted{ 0 }, followChildren{ 0 },
        followFull{ 0 }, followStarts{ 0 }, followPassed{ 0 }, followOverflow{ 0 },
        followWide{ 0 }, followGroupsEvicted{ 0 };
    std::atomic<int> followSounding{ 0 }, followSoundingChildren{ 0 };
    /* the note ring read (N2): the one the cycle holds a cursor on (or is
     * to claim one on: inCursor -1) and its cursor, both the audio
     * thread's while it holds inRingBusy (setNoteRings and stop take it
     * to change them; the cycle never waits for it: it skips the ring for
     * that cycle) */
    std::atomic<bool> inRingBusy{ false };
    zynring *inRingHeld = nullptr;
    int inCursor = -1;
    bool inRefusedCounted = false;
    std::atomic<bool> inLive{ false };
    std::atomic<uint64_t> ringInRecords{ 0 };
    std::atomic<uint64_t> ringInStale{ 0 };
    std::atomic<uint64_t> ringInDuplicates{ 0 };
    std::atomic<uint64_t> ringInPortOnly{ 0 };
    std::atomic<uint64_t> ringInSkipped{ 0 };
    std::atomic<uint64_t> ringInResumes{ 0 };
    std::atomic<uint64_t> ringInRefused{ 0 };
    std::atomic<uint64_t> ringInDetaches{ 0 };
    /* (N3) the ids whose note on the ring read has carried (the audio
     * thread's, while it holds inRingBusy); its expression records taken,
     * those for an id it does not know (none, or ended: dropped) */
    HostRingNotes<256> ringInNotes;
    std::atomic<uint64_t> ringInExpressions{ 0 }, ringInUnknown{ 0 };
    /* the cycle's records (copied out of the ring: it is released at once) */
    struct RingIn {
        uint32_t frame; /* in the cycle */
        uint32_t id;
        uint8_t size;
        uint8_t flags;
        bool taken; /* a port event matched it */
        uint8_t data[3];
        /* (N3) an expression record: its kind (HostExpr*; 0 a message),
         * value, its note's channel and key; a pressure's port copy (the
         * poly pressure of its frame, channel and key) in data, size 3 */
        uint8_t expr;
        uint8_t channel, key;
        float value;
    };
    RingIn ringIn[maxRingIn];
    size_t ringInCount = 0;
    /* the cycle's port events: a record's copy (dropped) */
    bool portDuplicate[maxCycleEvents] = {};

    /* the audio thread's own */
    CycleEvent cycleEvents[maxCycleEvents];
    size_t cycleCount = 0;

    /* what came in: its note's id, ringId (a note ring's record: zynthian's
     * id, 0 none) or a stand-in, and the expression it carries: the plain
     * decoder (poly pressure as pressure) */
    void addEvent(uint64_t timeUs, uint32_t frame, uint8_t port, const uint8_t *data,
                  uint32_t length, bool fromRing = false, uint32_t ringId = 0,
                  uint8_t ringFlags = 0)
    {
        if (cycleCount >= maxCycleEvents) {
            droppedIn++;
            return;
        }
        CycleEvent &e = cycleEvents[cycleCount++];
        e.timeUs = timeUs;
        e.frame = frame;
        e.port = port;
        e.tag = 0;
        e.data = data;
        e.length = length;
        e.exprChannel = e.exprKey = 0;
        e.ringFlags = fromRing ? ringFlags : 0;
        if (fromRing && ringId != 0) {
            /* the record's id; its poly pressure that note's pressure. The
             * input stage's table keeps only the notes that came without
             * one (another source on the port: their stand-ins) */
            e.noteId = ringId;
            e.exprKind = 0;
            e.exprValue = 0;
            if (length >= 3 && (data[0] & 0xF0) == 0xA0) {
                e.exprKind = HostExprPressure;
                e.exprValue = (float)(data[2] & 0x7F) / 127.0f;
            }
            return;
        }
        /* (a record without an id, a note off none sounded for at the
         * router: the table's, a note of the port's own on its key) */
        const HostNoteDecoded d = hostNoteDecodePlain(inNotes, port, data, length, [this] {
            idsIn.fetch_add(1, std::memory_order_relaxed);
            return hostNoteIdIn();
        });
        e.noteId = d.id;
        e.exprKind = d.kind;
        e.exprValue = d.value;
    }
    /* (N3) an expression record without a port copy: an expression of id
     * without a message (length 0) */
    void addExpressionEvent(uint64_t timeUs, uint32_t frame, uint8_t port, uint32_t id,
                            uint8_t channel, uint8_t key, uint8_t kind, float value)
    {
        if (cycleCount >= maxCycleEvents) {
            droppedIn++;
            return;
        }
        CycleEvent &e = cycleEvents[cycleCount++];
        e.timeUs = timeUs;
        e.frame = frame;
        e.port = port;
        e.tag = 0;
        e.data = exprOnlyData;
        e.length = 0;
        e.noteId = id;
        e.exprKind = kind;
        e.exprValue = value;
        e.exprChannel = channel;
        e.exprKey = key;
        e.ringFlags = 0;
    }
    /* the audio thread, at the cycle's start: the note ring read (claimed,
     * resumed, let go as asked) and this cycle's records into ringIn */
    void takeRingIn(const MidiCycleTimes &times);
    /* inRingBusy held: the cursor given back, the ring let go */
    void dropRingIn(void);

    /* the encoding of what was sent on port (0-6) */
    int encodingOf(uint8_t port) const
    {
        return port < outPorts ? encodings[port].load(std::memory_order_relaxed) : 0;
    }
    /* whether output p's message sent on port goes into the note ring
     * (midi_out's, encoded "ids", or by default with a ring) */
    bool toRing(int p, uint8_t port) const
    {
        if (!outRing || p != outPorts) {
            return false;
        }
        const int e = encodingOf(port);
        return e == MidiEncodingIds || e == MidiEncodingDefault;
    }
    /* a record of a message placed at frame into the note ring */
    void ringRecord(uint32_t frame, const uint8_t *data, uint32_t length, uint32_t id,
                    uint32_t parent, uint8_t flags);
    /* (N3) a note's expression placed at frame into the note ring: a UMP
     * record after its note on (waiting for it, its note on not there yet;
     * none for a note ended) */
    void ringExpression(uint32_t frame, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                        float value);
    void ringExpressionRecord(uint32_t frame, uint32_t id, uint8_t channel, uint8_t key,
                              uint8_t kind, float value);
    /* an expression placed on output p at offset as its encoding has it:
     * 1 placed, 2 into the note ring only (N3: no bytes), 0 no room, -1
     * dropped (the encoding has no such thing) */
    int placeExpression(int p, uint32_t offset, uint32_t frameTime, uint8_t port, uint32_t id,
                        uint8_t channel, uint8_t key, uint8_t kind, float value,
                        MidiCycleReserve reserve, void *reserveArg);
    uint32_t rate = 48000; /* the cycle's (the dedupe's millisecond) */
    /* whether output p encodes port's messages as MPE now */
    bool mpeEncodes(int p, uint8_t port) const
    {
        return mpeOut[p].active && encodingOf(port) == MidiEncodingMpe;
    }
    /* (API 27) whether output p keeps one note on per id for port's
     * messages: the note ring's (and midi_out encoded "ids"), an MPE
     * encoder's (one voice per id) */
    bool dedupes(int p, uint8_t port) const
    {
        return toRing(p, port) || mpeEncodes(p, port)
               || (p == outPorts && encodingOf(port) == MidiEncodingIds);
    }
    /* a note message placed (or dropped) on output p at offset: a copy of
     * one known there (dedupes: false, not to be placed); a note on that
     * follows its parent a child (its starting values after it), a note off
     * the child's end */
    bool noteCopy(int p, uint8_t port, const uint8_t *data, uint32_t length, uint32_t id,
                  uint32_t offset)
    {
        if (length < 3 || !id || !dedupes(p, port)) {
            return false;
        }
        const uint8_t type = data[0] & 0xF0;
        if (type == 0x90 && data[2] > 0) {
            return !dedupe[p].noteOn(id);
        }
        if (type == 0x80 || type == 0x90) {
            return !dedupe[p].noteOff(id);
        }
        if (type == 0xA0) {
            /* (poly pressure: its note's pressure) */
            return !dedupe[p].expression(id, HostExprPressure, (float)(data[2] & 0x7F) / 127.0f,
                                         framesRun + offset, rate / 1000);
        }
        return false;
    }
    /* a note message noteCopy let through that found no room and waits for
     * the next cycle: its dedupe entry undone (else the retry is a "copy") */
    void noteUnplaced(int p, uint8_t port, const uint8_t *data, uint32_t length, uint32_t id)
    {
        if (length < 3 || !id || !dedupes(p, port)) {
            return;
        }
        const uint8_t type = data[0] & 0xF0;
        if (type == 0x90 && data[2] > 0) {
            dedupe[p].unplaced(id, true);
        } else if (type == 0x80 || type == 0x90) {
            dedupe[p].unplaced(id, false);
        }
    }
    void followNote(int p, uint8_t port, const uint8_t *data, uint32_t length, uint32_t id,
                    uint32_t parent, uint8_t flags, uint8_t follows, float amount, uint32_t offset,
                    uint32_t &last, uint32_t frameTime, MidiCycleReserve reserve, void *reserveArg);
    /* output p's placing at offset: the parents' expressions up to it
     * passed on to their children there (all: the cycle's rest) */
    void followUpTo(int p, uint32_t offset, bool all, uint32_t &last, uint32_t frameTime,
                    MidiCycleReserve reserve, void *reserveArg);
    /* the encoder's n messages (mpeMessages) placed on output p at offset
     * (one that finds no room dropped, counted): how many were placed */
    int placeMpe(int p, int n, uint32_t offset, uint8_t port, MidiCycleReserve reserve,
                 void *reserveArg);
    /* output p's encoder at the cycle's start: its settings, on or off, the
     * tails ended, the setup (at frame 0) */
    void mpeCycle(int p, uint32_t rate, MidiCycleReserve reserve, void *reserveArg);
    /* the encoders' counts into the stats' */
    void mpeCount(void);

    /* a message of the transport's own (1-3 bytes), for tag's context or
     * all (0) */
    void addOwn(uint64_t timeUs, uint8_t tag, uint8_t b0, int b1 = -1, int b2 = -1);
    void freeRings(void);
    /* the audio thread's: what came into output p's ahead ring into its
     * staging (those a revision voided dropped) */
    void stage(int p);
};

namespace
{

/* --- the clients, and the transport follower --- */

std::mutex registryLock; /* the list; the clients' own threads never take it */
std::vector<MidiCycle::Impl *> registry;

/* the client whose cycle runs the follower */
std::atomic<MidiCycle::Impl *> transportOwner{ nullptr };
/* taken by the owner's audio thread for the cycle: what the follower kept
 * is handed from one owner to the next through it */
std::atomic<bool> followerBusy{ false };
/* the next owner starts the follower afresh (there was none meanwhile) */
std::atomic<bool> followerFresh{ true };
std::atomic<int> transportClockPort{ 3 };
/* tags (1-72) asking to join: bit tag - 1 */
std::atomic<uint64_t> joinWords[2];

/* the transport, as the follower last saw it */
std::atomic<float> transportBpm{ 0 }; /* 0: no BBT */
std::atomic<bool> transportRolling{ false };
std::atomic<double> transportQuarter{ 0 };
std::atomic<int> transportBar{ 0 };
std::atomic<int> transportBeat{ 0 };
std::atomic<int> transportTick{ 0 };
std::atomic<uint64_t> pulses{ 0 }, starts{ 0 }, stops{ 0 }, continues{ 0 }, relocations{ 0 },
    joins{ 0 }, interpolatedCycles{ 0 }, stalls{ 0 };

/* the firmware thread's: the tempo given last */
float applied = -1;

/* the follower's state: the owner's audio thread's (followerBusy); the
 * position it follows is the process's (hosttransport.h) */
struct TransportFollower {
    int64_t nextPulse = 0; /* the next pulse to send, in 1/24 quarter notes */
    bool interpolating = false;
    /* joins waiting for the next bar */
    uint64_t pendingJoins[2] = { 0, 0 };
} follower;

void songPosition(MidiCycle::Impl *self, uint64_t timeUs, uint8_t tag, int64_t sixteenths)
{
    if (sixteenths < 0) {
        sixteenths = 0;
    }
    if (sixteenths > 16383) {
        sixteenths = 16383;
    }
    self->addOwn(timeUs, tag, 0xF2, (int)(sixteenths & 0x7F), (int)((sixteenths >> 7) & 0x7F));
}

void followTransport(MidiCycle::Impl *self, uint32_t nframes, uint32_t rate, uint64_t cycleStart,
                     uint64_t latency, const HostTransportPosition &position)
{
    if (followerFresh.exchange(false, std::memory_order_acq_rel)) {
        follower = TransportFollower();
    }
    const bool rolling = position.rolling;
    const double perFrame = position.perFrame; /* quarter notes */
    const double start = position.start;
    const double end = start + nframes * perFrame;
    if (position.interpolating) {
        if (!follower.interpolating) {
            stalls++;
        }
        interpolatedCycles++;
    }
    follower.interpolating = position.interpolating;
    transportBpm = (float)position.bpm;
    transportRolling = rolling;
    transportQuarter = start;

    /* joins asked for since the last cycle: while rolling, at the next
     * bar; while stopped, nothing (the Start or Continue to come
     * reaches every context) */
    const uint64_t asked0 = joinWords[0].exchange(0, std::memory_order_acq_rel);
    const uint64_t asked1 = joinWords[1].exchange(0, std::memory_order_acq_rel);
    if (rolling) {
        follower.pendingJoins[0] |= asked0;
        follower.pendingJoins[1] |= asked1;
    } else {
        follower.pendingJoins[0] = follower.pendingJoins[1] = 0;
    }

    const uint64_t at = cycleStart + latency; /* frame 0 of this cycle, delivered */
    bool everyoneTold = false;
    switch (position.change) {
        case HostTransportStart:
            /* MIDI: the first Clock after Start is the downbeat (the bar's
             * pulse near a bar; a pulse already past goes out at once) */
            self->addOwn(at, 0, 0xFA);
            follower.nextPulse = position.startPulse;
            starts++;
            everyoneTold = true;
            break;
        case HostTransportContinue:
            songPosition(self, at, 0, position.startPulse / 6);
            self->addOwn(at, 0, 0xFB);
            follower.nextPulse = position.startPulse;
            continues++;
            everyoneTold = true;
            break;
        case HostTransportStop:
            self->addOwn(at, 0, 0xFC);
            stops++;
            break;
        case HostTransportRelocate:
            self->addOwn(at, 0, 0xFC);
            songPosition(self, at, 0, position.startPulse / 6);
            self->addOwn(at, 0, 0xFB);
            follower.nextPulse = position.startPulse;
            relocations++;
            everyoneTold = true;
            break;
        default:
            break;
    }
    if (everyoneTold) {
        /* the position is everyone's now */
        follower.pendingJoins[0] = follower.pendingJoins[1] = 0;
    }
    if (rolling) {
        int sent = 0;
        while (follower.nextPulse / 24.0 < end && sent < 96) {
            double frame = (follower.nextPulse / 24.0 - start) / perFrame;
            if (frame < 0) {
                frame = 0;
            }
            if (frame > nframes - 1) {
                frame = nframes - 1;
            }
            const uint64_t when = at + (uint64_t)(frame * 1e6 / rate);
            if (follower.nextPulse % position.pulsesPerBar == 0
                && (follower.pendingJoins[0] | follower.pendingJoins[1])) {
                /* the contexts that joined: where the transport is, before
                 * this bar's downbeat clock. At a bar, not at the next
                 * sixteenth: a preset that ignores Song Position (Euclidean
                 * steps its patterns from where it stands, step 0 after a
                 * load) then plays the same step as the sources that started
                 * at a bar, for patterns of whole bars */
                for (int word = 0; word < 2; word++) {
                    for (int bit = 0; bit < 64; bit++) {
                        if (follower.pendingJoins[word] & (1ull << bit)) {
                            const uint8_t tag = (uint8_t)(word * 64 + bit + 1);
                            songPosition(self, when, tag, follower.nextPulse / 6);
                            self->addOwn(when, tag, 0xFB);
                            joins++;
                        }
                    }
                }
                follower.pendingJoins[0] = follower.pendingJoins[1] = 0;
            }
            /* the clock: every context told where the transport is (not
             * one loaded since, until its join) */
            self->addOwn(when, (uint8_t)hostMidiTagTransport, 0xF8);
            follower.nextPulse++;
            sent++;
            pulses++;
        }
        if (sent >= 96) {
            /* far behind (a jump the check above missed): from here */
            follower.nextPulse = (int64_t)ceil(end * 24);
        }
    }
}

void deliverThread(MidiCycle::Impl *self)
{
    pthread_setname_np(pthread_self(), self->options.threadName);
    std::vector<uint8_t> bytes;
    while (!self->stopping) {
        timespec wait;
        clock_gettime(CLOCK_REALTIME, &wait);
        wait.tv_nsec += 100 * 1000000;
        if (wait.tv_nsec >= 1000000000) {
            wait.tv_sec++;
            wait.tv_nsec -= 1000000000;
        }
        if (sem_timedwait(&self->inReady, &wait) != 0 && errno != ETIMEDOUT && errno != EINTR) {
            continue;
        }
        RecordHeader header;
        while (self->inRing->peek(header)) {
            const uint64_t now = monotonicMicros();
            if (header.timeUs > now + 50) {
                timespec due;
                due.tv_sec = (time_t)(header.timeUs / 1000000);
                due.tv_nsec = (long)(header.timeUs % 1000000) * 1000;
                clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &due, nullptr);
            }
            bytes.resize(header.length);
            self->inRing->data(header, bytes.data());
            self->inRing->pop(header);
            const int port = header.port & 0x7F;
            if (header.length == 0) {
                /* (N3) an expression without a message: a ring record's,
                 * for the tagged input */
                if (!(header.port & 0x80) && self->options.tagged && header.exprKind != 0
                    && !midiExpressionInTagged(port, self->options.tag, self->options.source,
                                               header.timeUs, header.noteId, header.exprChannel,
                                               header.exprKey, header.exprKind,
                                               header.exprValue)) {
                    self->droppedIn++;
                }
                continue;
            }
            if (header.port & 0x80) {
                if (self->options.tagged) {
                    /* with its time: the follower's pulses at their frames */
                    if (!hostMidiInTaggedAt(port, bytes.data(), bytes.size(), header.tag,
                                            header.timeUs)) {
                        self->droppedIn++;
                    }
                } else {
                    midiFromTransport(port, bytes.data(), bytes.size());
                }
            } else if (self->options.tagged) {
                if (!midiFromOutsideTagged(port, bytes.data(), bytes.size(), self->options.tag,
                                           self->options.source, header.timeUs, header.noteId,
                                           header.exprKind, header.exprValue)) {
                    self->droppedIn++;
                }
            } else {
                midiFromOutside(port, bytes.data(), bytes.size(), self->options.source);
            }
        }
    }
}

} // namespace

void MidiCycle::Impl::addOwn(uint64_t timeUs, uint8_t tag, uint8_t b0, int b1, int b2)
{
    if (cycleCount >= maxCycleEvents) {
        droppedIn++;
        return;
    }
    CycleEvent &e = cycleEvents[cycleCount++];
    e.timeUs = timeUs;
    e.port = (uint8_t)(transportClockPort.load(std::memory_order_relaxed) | 0x80);
    e.tag = tag;
    e.own[0] = b0;
    e.length = 1;
    if (b1 >= 0) {
        e.own[1] = (uint8_t)b1;
        e.length = 2;
    }
    if (b2 >= 0) {
        e.own[2] = (uint8_t)b2;
        e.length = 3;
    }
    e.data = nullptr;
    e.ringFlags = 0;
    e.noteId = 0;
    e.exprKind = 0;
    e.exprValue = 0;
    e.exprChannel = e.exprKey = 0;
}

void MidiCycle::Impl::freeRings(void)
{
    delete inRing;
    inRing = nullptr;
    for (auto &ring : outRings) {
        delete ring;
        ring = nullptr;
    }
    for (auto &ring : timedRings) {
        delete ring;
        ring = nullptr;
    }
    for (auto &ring : aheadRings) {
        delete ring;
        ring = nullptr;
    }
    for (int p = 0; p <= outPorts; p++) {
        delete[] staged[p];
        staged[p] = nullptr;
        stagedCount[p] = 0;
    }
}

void MidiCycle::Impl::stage(int p)
{
    Ring *ring = aheadRings[p];
    Staged *list = staged[p];
    if (!ring || !list) {
        return;
    }
    RecordHeader header;
    while (ring->peek(header)) {
        const uint16_t key = aheadKey(header.ahead);
        const uint32_t rev = aheadRev(header.ahead);
        if (header.length > sizeof(Staged::data)
            || hostMidiAheadDropped(key, rev, header.timeUs)) {
            ring->pop(header);
            aheadDropped++;
            continue;
        }
        if (stagedCount[p] >= maxStaged) {
            break; /* the rest when there is room */
        }
        Staged e;
        e.timeUs = header.timeUs;
        e.rev = rev;
        e.key = key;
        e.port = header.port;
        e.length = (uint8_t)header.length;
        e.noteId = header.noteId;
        e.parent = header.parent;
        e.noteFlags = header.noteFlags;
        e.exprKind = header.exprKind;
        e.exprChannel = header.exprChannel;
        e.exprKey = header.exprKey;
        e.exprValue = header.exprValue;
        e.follow = header.follow;
        e.amount = header.amount;
        ring->data(header, e.data);
        ring->pop(header);
        /* in time order, after the ones of the same time (they mostly come
         * in order: from the back) */
        size_t at = stagedCount[p];
        while (at > 0 && list[at - 1].timeUs > e.timeUs) {
            list[at] = list[at - 1];
            at--;
        }
        list[at] = e;
        stagedCount[p]++;
    }
}

void MidiCycle::Impl::ringRecord(uint32_t frame, const uint8_t *data, uint32_t length,
                                 uint32_t id, uint32_t parent, uint8_t flags)
{
    if (length == 0 || length > 3 || data[0] == 0xF0) {
        return; /* (SysEx: not a note's) */
    }
    /* (N3) a note's poly pressure: its pressure, a UMP record (no poly
     * pressure records for a note's expression); without an id as it is */
    if (id && length == 3 && (data[0] & 0xF0) == 0xA0) {
        ringExpression(frame, id, data[0] & 0x0F, data[1] & 0x7F, HostExprPressure,
                       (float)(data[2] & 0x7F) / 127.0f);
        return;
    }
    if (!zynring_has_reader(outRing)) {
        ringNoReader.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    zynring_midi_meta meta = {};
    meta.frame = frame;
    meta.id = id;
    meta.parent = parent;
    meta.zmip = ZYNRING_MIDI_NO_ZMIP;
    meta.zmop = ZYNRING_MIDI_NO_ZMOP;
    meta.flags = flags;
    const uint8_t status = data[0];
    const bool channelMessage = status >= 0x80 && status < 0xF0;
    const uint8_t type = status & 0xF0;
    meta.src_chan = channelMessage ? (uint8_t)(status & 0x0F) : ZYNRING_MIDI_NONE;
    meta.src_key = (channelMessage && length >= 2 && (type == 0x80 || type == 0x90 || type == 0xA0))
                       ? (uint8_t)(data[1] & 0x7F)
                       : ZYNRING_MIDI_NONE;
    if (zynring_midi_push(outRing, &meta, data, length)) {
        ringRecords.fetch_add(1, std::memory_order_relaxed);
    } else {
        ringDropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    /* (N3) the notes the ring has: a note on's expressions that waited for
     * it right after it, at its frame */
    ringOutNotes.message(data, length, id);
    if (id && length == 3 && (type == 0x90) && data[2] > 0) {
        const int n = ringPending.take(id, [&](uint8_t kind, float value) {
            ringExpressionRecord(frame, id, meta.src_chan, meta.src_key, kind, value);
        });
        if (n) {
            ringWaited.fetch_add((uint64_t)n, std::memory_order_relaxed);
        }
    }
}

void MidiCycle::Impl::ringExpression(uint32_t frame, uint32_t id, uint8_t channel, uint8_t key,
                                     uint8_t kind, float value)
{
    const HostRingNotes<256>::Note *note = ringOutNotes.find(id);
    if (!note) {
        /* its note on not in the ring yet: after it (10 ms at most) */
        const uint64_t at = framesRun + (uint64_t)(uint32_t)(frame - cycleFrameTime);
        ringPending.keep(id, channel, key, kind, value, at + rate / 100);
        return;
    }
    if (note->ended) {
        /* (a consumer drops a record for a note ended) */
        ringEnded.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ringExpressionRecord(frame, id, channel, key, kind, value);
}

void MidiCycle::Impl::ringExpressionRecord(uint32_t frame, uint32_t id, uint8_t channel,
                                           uint8_t key, uint8_t kind, float value)
{
    if (!zynring_has_reader(outRing)) {
        ringNoReader.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    uint8_t data[8];
    const int clamped =
        zynring_ump_expr_encode(hostExprToZynring(kind), key & 0x7F, (double)value, data);
    if (clamped < 0) {
        return;
    }
    zynring_midi_meta meta = {};
    meta.frame = frame;
    meta.id = id;
    meta.parent = 0;
    meta.zmip = ZYNRING_MIDI_NO_ZMIP;
    meta.zmop = ZYNRING_MIDI_NO_ZMOP;
    meta.flags = ZYNRING_MIDI_UMP;
    meta.src_chan = channel & 0x0F;
    meta.src_key = key & 0x7F;
    if (zynring_midi_push(outRing, &meta, data, 8)) {
        ringRecords.fetch_add(1, std::memory_order_relaxed);
        ringExpressions.fetch_add(1, std::memory_order_relaxed);
        if (clamped) {
            ringClamped.fetch_add(1, std::memory_order_relaxed);
        }
    } else {
        ringDropped.fetch_add(1, std::memory_order_relaxed);
    }
}

void MidiCycle::Impl::dropRingIn(void)
{
    if (inRingHeld && inCursor >= 0) {
        zynring_unclaim(inRingHeld, inCursor);
    }
    if (inRingHeld) {
        ringInDetaches.fetch_add(1, std::memory_order_relaxed);
    }
    inRingHeld = nullptr;
    inCursor = -1;
    inRefusedCounted = false;
    ringInNotes.clear();
    inLive.store(false, std::memory_order_relaxed);
}

void MidiCycle::Impl::takeRingIn(const MidiCycleTimes &times)
{
    ringInCount = 0;
    /* setNoteRings or stop changing it: none this cycle (the port's
     * events as they are, with stand-ins) */
    if (inRingBusy.exchange(true, std::memory_order_acquire)) {
        return;
    }
    zynring *asked = inRingAsked.load(std::memory_order_seq_cst);
    if (asked != inRingHeld) {
        dropRingIn();
        inRingHeld = asked;
    }
    zynring *r = inRingHeld;
    if (!r) {
        inRingBusy.store(false, std::memory_order_release);
        return;
    }
    if (inCursor < 0) {
        /* live from now on: this cycle's records (the router wrote them
         * before this cycle ran) are behind it, the next cycle's are its */
        inCursor = zynring_claim(r);
        if (inCursor < 0 && !inRefusedCounted) {
            ringInRefused.fetch_add(1, std::memory_order_relaxed);
            inRefusedCounted = true;
        }
        inLive.store(inCursor >= 0, std::memory_order_relaxed);
        inRingBusy.store(false, std::memory_order_release);
        return;
    }
    if (zynring_resume(r, inCursor)) {
        /* the producer's watchdog had evicted it (this thread stalled):
         * live again at the write index, from the next cycle on as at a
         * claim */
        ringInResumes.fetch_add(1, std::memory_order_relaxed);
        inRingBusy.store(false, std::memory_order_release);
        return;
    }
    /* this cycle's records: [read index, the first of a later cycle), one
     * before it at frame 0 (counted); as zynmod's ring_cycle_end */
    const uint32_t nframes = times.nframes ? times.nframes : 1;
    const uint32_t end = zynring_written(r);
    uint32_t at = zynring_read_index(r, inCursor);
    for (; at != end && ringInCount < maxRingIn; at++) {
        const zynring_midi *m = (const zynring_midi *)zynring_at(r, at);
        const int32_t offset = zynring_frame_offset(m->frame, times.frameTime);
        if (offset >= (int32_t)nframes) {
            break;
        }
        if ((m->flags & ZYNRING_MIDI_UMP) && !(m->flags & ZYNRING_MIDI_PARAM)) {
            /* (N3) a note's expression: one UMP message addressed by the
             * record's id, after that id's note on; another UMP message,
             * a reserved controller: skipped; an id without a note on
             * here (none, or ended): dropped */
            uint8_t note = 0;
            double value = 0;
            const int kind = m->size == 8 ? zynring_ump_expr_decode(m->data, &note, &value)
                                          : ZYNRING_EXPR_NONE;
            if (kind == ZYNRING_EXPR_NONE || m->id == 0) {
                ringInSkipped.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            const HostRingNotes<256>::Note *n = ringInNotes.sounding(m->id);
            if (!n) {
                ringInUnknown.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            RingIn &e = ringIn[ringInCount++];
            if (offset < 0) {
                ringInStale.fetch_add(1, std::memory_order_relaxed);
            }
            e.frame = offset < 0 ? 0 : (uint32_t)offset;
            e.id = m->id;
            e.size = 0;
            e.flags = m->flags;
            e.taken = false;
            e.expr = hostExprFromZynring(kind);
            e.channel = n->channel;
            e.key = note;
            e.value = (float)value;
            ringInExpressions.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        if (m->size == 0 || m->size > 3 || (m->flags & (ZYNRING_MIDI_UMP | ZYNRING_MIDI_PARAM))
            || m->data[0] < 0x80 || m->data[0] == 0xF0) {
            ringInSkipped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        RingIn &e = ringIn[ringInCount++];
        if (offset < 0) {
            ringInStale.fetch_add(1, std::memory_order_relaxed);
        }
        e.frame = offset < 0 ? 0 : (uint32_t)offset;
        e.id = m->id;
        e.size = m->size;
        e.flags = m->flags;
        e.taken = false;
        e.expr = 0;
        memcpy(e.data, m->data, m->size);
        /* (N3) the notes the ring has, for its expression records */
        ringInNotes.message(m->data, m->size, m->id);
    }
    zynring_release(r, inCursor, at);
    /* a read that the watchdog cut short (this thread stalled inside the
     * loop above for a second): what was read may be overwritten */
    if (!zynring_cursor_live(r, inCursor)) {
        ringInCount = 0;
    }
    ringInRecords.fetch_add(ringInCount, std::memory_order_relaxed);
    inRingBusy.store(false, std::memory_order_release);
}

int MidiCycle::Impl::placeExpression(int p, uint32_t offset, uint32_t frameTime, uint8_t port,
                                     uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                                     float value, MidiCycleReserve reserve, void *reserveArg)
{
    /* its note's on dropped at placing (made for a position left): none */
    if (onDropped(p, id)) {
        expressionOrphaned.fetch_add(1, std::memory_order_relaxed);
        return -1;
    }
    /* (API 27) a copy's (the same value again within a millisecond, on an
     * output with one note on per id): dropped */
    if (dedupes(p, port)
        && !dedupe[p].expression(id, kind, value, framesRun + offset, rate / 1000)) {
        return -1;
    }
    /* mpe: the note's member channel's bend, pressure or CC 74 (none: its
     * note has no voice, or the channel has the value already) */
    if (mpeEncodes(p, port)) {
        const int n = mpeOut[p].expression(id, channel, key, kind, value, mpeMessages,
                                           framesRun + offset);
        return placeMpe(p, n, offset, port, reserve, reserveArg) > 0 ? 1 : -1;
    }
    /* plain, ids: pressure as poly pressure, the others dropped; into the
     * note ring (N3) each a UMP record of its id (pressure too, not as poly
     * pressure), the port's bytes as plain's */
    const bool ring = toRing(p, port) && id != 0;
    if (kind != HostExprPressure) {
        if (ring) {
            ringExpression(frameTime + offset, id, channel, key, kind, value);
            return 2;
        }
        expressionDropped.fetch_add(1, std::memory_order_relaxed);
        return -1;
    }
    uint8_t *room = reserve(reserveArg, p, port, offset, 3);
    if (!room) {
        return 0;
    }
    const int v = (int)lroundf(value * 127.0f);
    room[0] = (uint8_t)(0xA0 | (channel & 0x0F));
    room[1] = key & 0x7F;
    room[2] = (uint8_t)(v < 0 ? 0 : v > 127 ? 127 : v);
    expressionPlaced.fetch_add(1, std::memory_order_relaxed);
    if (ring) {
        ringExpression(frameTime + offset, id, channel, key, kind, value);
    } else if (toRing(p, port)) {
        ringRecord(frameTime + offset, room, 3, id, 0, 0);
    }
    return 1;
}

int MidiCycle::Impl::placeMpe(int p, int n, uint32_t offset, uint8_t port,
                               MidiCycleReserve reserve, void *reserveArg)
{
    int placed = 0;
    for (int i = 0; i < n; i++) {
        const mpe_msg &m = mpeMessages[i];
        if (m.size == 0) {
            continue;
        }
        uint8_t *room = reserve(reserveArg, p, port, offset, m.size);
        if (!room) {
            droppedOut++;
            mpeDropped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        memcpy(room, m.data, m.size);
        eventsOut++;
        placed++;
    }
    return placed;
}

void MidiCycle::Impl::followUpTo(int p, uint32_t offset, bool all, uint32_t &last,
                                  uint32_t frameTime, MidiCycleReserve reserve, void *reserveArg)
{
    auto send = [&](uint8_t port, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                    float value, uint32_t frame) {
        const uint32_t at = frame < last ? last : frame;
        const int placed =
            placeExpression(p, at, frameTime, port, id, channel, key, kind, value, reserve, reserveArg);
        if (placed > 0) {
            last = at;
            if (placed == 1) {
                eventsOut++;
            }
        } else if (placed == 0) {
            droppedOut++;
        }
    };
    if (all) {
        follow.applyAll(p, send);
    } else {
        follow.apply(p, offset, send);
    }
}

void MidiCycle::Impl::followNote(int p, uint8_t port, const uint8_t *data, uint32_t length,
                                 uint32_t id, uint32_t parent, uint8_t flags, uint8_t follows,
                                 float amount, uint32_t offset, uint32_t &last, uint32_t frameTime,
                                 MidiCycleReserve reserve, void *reserveArg)
{
    if (length < 3 || !id || p > outPorts) {
        return;
    }
    const uint8_t type = data[0] & 0xF0;
    if (type == 0x90 && data[2] > 0) {
        /* (a replay's child takes its parent's modulation from its start:
         * not live, docs/note-ids-plan.md §7) */
        if (!parent || !follows || (flags & hostNoteFlagReplay)) {
            return;
        }
        auto send = [&](uint8_t sentOn, uint32_t child, uint8_t channel, uint8_t key, uint8_t kind,
                        float value, uint32_t frame) {
            (void)frame;
            const uint32_t at = offset < last ? last : offset;
            const int placed = placeExpression(p, at, frameTime, sentOn, child, channel, key, kind,
                                               value, reserve, reserveArg);
            if (placed > 0) {
                last = at;
                if (placed == 1) {
                    eventsOut++;
                }
            } else if (placed == 0) {
                droppedOut++;
            }
        };
        follow.childOn(p, parent, id, port, data[0] & 0x0F, data[1] & 0x7F, follows, amount, offset,
                       send);
    } else if (type == 0x80 || type == 0x90) {
        follow.childOff(p, id);
    }
}

void MidiCycle::Impl::mpeCycle(int p, uint32_t rate, MidiCycleReserve reserve, void *reserveArg)
{
    HostMpeEncoder &enc = mpeOut[p];
    /* on: the output's port encoded mpe (midi_out: any port; the lowest's
     * settings) */
    int port = -1;
    if (p < outPorts) {
        port = encodingOf((uint8_t)p) == MidiEncodingMpe ? p : -1;
    } else {
        for (int q = 0; q < outPorts && port < 0; q++) {
            port = encodingOf((uint8_t)q) == MidiEncodingMpe ? q : -1;
        }
    }
    const uint8_t sentOn = (uint8_t)(port < 0 ? (p < outPorts ? p : 0) : port);
    int n = 0;
    if (port >= 0) {
        n += enc.configure(mpeOutAsked[port].load(std::memory_order_relaxed), mpeMessages + n);
    }
    n += enc.setActive(port >= 0, mpeMessages + n);
    const uint8_t bit = (uint8_t)(1u << p);
    if (enc.active) {
        mpeActive.fetch_or(bit, std::memory_order_relaxed);
        enc.tailFrames = (uint64_t)enc.s.releaseMs * rate / 1000;
        enc.parkFrames = (uint64_t)rate / 100;
        enc.tails(framesRun);
        enc.expireParked(framesRun);
        n += enc.setup(mpeMessages + n);
    } else {
        mpeActive.fetch_and((uint8_t)~bit, std::memory_order_relaxed);
    }
    placeMpe(p, n, 0, sentOn, reserve, reserveArg);
}

void MidiCycle::Impl::mpeCount(void)
{
    uint64_t sums[8] = {};
    for (const HostMpeEncoder &e : mpeOut) {
        sums[0] += e.notes;
        sums[1] += e.steals;
        sums[2] += e.setups;
        sums[3] += e.expressions;
        sums[4] += e.unmatched;
        sums[5] += e.ends;
        sums[6] += e.freed;
        sums[7] += e.waited;
    }
    mpeNotes.store(sums[0], std::memory_order_relaxed);
    mpeSteals.store(sums[1], std::memory_order_relaxed);
    mpeSetups.store(sums[2], std::memory_order_relaxed);
    mpeExpressionsOut.store(sums[3], std::memory_order_relaxed);
    mpeUnmatched.store(sums[4], std::memory_order_relaxed);
    mpeEnds.store(sums[5], std::memory_order_relaxed);
    mpeFreed.store(sums[6], std::memory_order_relaxed);
    mpeWaited.store(sums[7], std::memory_order_relaxed);
    uint64_t expressions = 0, changes = 0, marked = 0;
    for (int q = 0; q < boardPorts; q++) {
        expressions += mpeIn[q].expressions;
        marked += mpeIn[q].marked;
        changes += mpeIn[q].zoneChanges;
        mpeZones[q].store(mpeIn[q].zones(), std::memory_order_relaxed);
    }
    mpeExpressionsIn.store(expressions, std::memory_order_relaxed);
    mpeZoneChanges.store(changes, std::memory_order_relaxed);
    mpeMarked.store(marked, std::memory_order_relaxed);
    uint64_t dup[4] = {};
    for (const auto &d : dedupe) {
        dup[0] += d.ons;
        dup[1] += d.offs;
        dup[2] += d.expressions;
        dup[3] += d.evicted;
    }
    dupOns.store(dup[0], std::memory_order_relaxed);
    dupOffs.store(dup[1], std::memory_order_relaxed);
    dupExpressions.store(dup[2], std::memory_order_relaxed);
    dupEvicted.store(dup[3], std::memory_order_relaxed);
    followParents.store(follow.parentsIn, std::memory_order_relaxed);
    followEvicted.store(follow.evicted, std::memory_order_relaxed);
    followChildren.store(follow.childrenIn, std::memory_order_relaxed);
    followFull.store(follow.full, std::memory_order_relaxed);
    followStarts.store(follow.starts, std::memory_order_relaxed);
    followPassed.store(follow.passed, std::memory_order_relaxed);
    followOverflow.store(follow.overflow, std::memory_order_relaxed);
    followWide.store(follow.widesIn, std::memory_order_relaxed);
    followGroupsEvicted.store(follow.groupsEvicted, std::memory_order_relaxed);
    followSounding.store(follow.sounding(), std::memory_order_relaxed);
    followSoundingChildren.store(follow.childrenNow(), std::memory_order_relaxed);
    followAfterEnd.store(afterEndOns, std::memory_order_relaxed);
    followAfterEndOffs.store(afterEndOffs, std::memory_order_relaxed);
}

/* (the client's state is the host's, not the firmware's heap: the dedupe
 * tables and the follow table, ~150 KiB, would count against the presets'
 * memory, API 27) */
static MidiCycle::Impl *newImpl(void)
{
    HostHeapUncounted host;
    return new MidiCycle::Impl;
}

MidiCycle::MidiCycle() : impl(newImpl())
{
}

MidiCycle::~MidiCycle()
{
    stop();
    HostHeapUncounted host;
    delete impl;
}

bool MidiCycle::start(const MidiCycleOptions &requested)
{
    /* the rings are the host's, not the firmware's heap */
    HostHeapUncounted host;
    Impl *self = impl;
    if (self->started) {
        return false;
    }
    self->options = requested;
    self->clientName = requested.clientName;
    self->stopping = false;
    self->shutDown = false;
    self->reported = false;
    for (auto *counter : { &self->eventsIn, &self->eventsOut, &self->droppedIn,
                           &self->droppedOut, &self->cycles, &self->xruns, &self->aheadPlaced,
                           &self->aheadLate, &self->aheadDropped, &self->idsIn,
                           &self->expressionPlaced, &self->expressionDropped,
                           &self->expressionOrphaned,
                           &self->ringRecords, &self->ringDropped, &self->ringNoReader,
                           &self->ringEvicted, &self->ringInRecords, &self->ringInStale,
                           &self->ringInDuplicates, &self->ringInPortOnly, &self->ringInSkipped,
                           &self->ringInResumes, &self->ringInRefused, &self->ringInDetaches,
                           &self->mpeDropped, &self->ringExpressions, &self->ringClamped,
                           &self->ringWaited, &self->ringUnmatched, &self->ringEnded,
                           &self->ringInExpressions, &self->ringInUnknown }) {
        *counter = 0;
    }
    self->inNotes.clear();
    self->ringOutNotes.clear();
    self->ringPending = HostRingPending<32>();
    self->ringNotesFor = nullptr;
    for (auto &d : self->dedupe) {
        d = HostIdDedupe<256>();
    }
    self->follow = HostFollow();
    memset(self->afterEndIds, 0, sizeof self->afterEndIds);
    memset(self->afterEndNext, 0, sizeof self->afterEndNext);
    self->afterEndOns = self->afterEndOffs = 0;
    /* MPE afresh (the settings asked stay) */
    for (int q = 0; q < boardPorts; q++) {
        self->mpeIn[q] = HostMpeDecoder();
    }
    for (int p = 0; p <= outPorts; p++) {
        self->mpeOut[p] = HostMpeEncoder();
    }
    self->framesRun = 0;
    self->mpeActive = 0;
    self->mpeCount();
    self->periodUs = 0;
    self->inRing = new Ring(1 << 20);
    for (int p = 0; p <= outPorts; p++) {
        if (p < outPorts && !self->options.ownOutputs) {
            continue;
        }
        /* CTRL carries the SysEx API's replies: room for a large one */
        self->outRings[p] = new Ring(p == 2 ? (1 << 20) : (1 << 16));
        self->timedRings[p] = new Ring(1 << 14);
        self->aheadRings[p] = new Ring(1 << 15);
        self->staged[p] = new Staged[maxStaged];
        self->stagedCount[p] = 0;
    }
    sem_init(&self->inReady, 0, 0);
    self->deliverer = hostThread(deliverThread, self);
    {
        std::lock_guard<std::mutex> guard(registryLock);
        registry.push_back(self);
    }
    /* the transport's follower: this client's, if none has it */
    if (self->options.transport) {
        transportClockPort = self->options.clockPort;
        Impl *none = nullptr;
        if (transportOwner.compare_exchange_strong(none, self)) {
            hostLogf("host: %s runs the transport follower", self->clientName.c_str());
        }
    }
    self->started = true;
    return true;
}

void MidiCycle::stop(void)
{
    Impl *self = impl;
    if (!self->started) {
        return;
    }
    HostHeapUncounted host;
    {
        std::lock_guard<std::mutex> guard(registryLock);
        registry.erase(std::remove(registry.begin(), registry.end(), self), registry.end());
        if (transportOwner.load() == self) {
            /* the follower to another client that follows, its state with
             * it; none: the next one starts afresh */
            Impl *next = nullptr;
            for (Impl *other : registry) {
                if (other->options.transport && other->started) {
                    next = other;
                    break;
                }
            }
            if (!next) {
                followerFresh = true;
                transportRolling = false;
                transportBpm = 0;
                hostTransportReset();
            }
            /* a cycle of the old owner's may be under way no more (the
             * backend made sure); the new one's may: it sees the owner
             * change from its next cycle on */
            transportOwner = next;
            if (next) {
                hostLogf("host: the transport follower moves to \"%s\"",
                         next->clientName.c_str());
            }
        }
    }
    /* the note ring's cursor given back (no cycle runs any more) */
    while (self->inRingBusy.exchange(true, std::memory_order_acquire)) {
        struct timespec ms = { 0, 1000000 };
        nanosleep(&ms, nullptr);
    }
    self->dropRingIn();
    self->inRingBusy.store(false, std::memory_order_release);
    self->stopping = true;
    sem_post(&self->inReady);
    if (self->deliverer.joinable()) {
        self->deliverer.join();
    }
    sem_destroy(&self->inReady);
    self->freeRings();
    self->clientName.clear();
    self->started = false;
}

bool MidiCycle::running(void) const
{
    return impl->started;
}

void MidiCycle::cycle(const MidiCycleTimes &times,
                      bool canQuery,
                      HostTransportInput (*query)(void *arg),
                      void *queryArg,
                      const MidiCycleInput *in,
                      size_t inCount,
                      MidiCycleReserve reserve,
                      void *reserveArg)
{
    Impl *self = impl;
    self->cycles++;
    /* the note ring asked for, taken for the whole cycle (setNoteRings
     * waits for inCycle to clear before the old one is let go) */
    self->inCycle.store(true, std::memory_order_seq_cst);
    struct CycleDone {
        Impl *self;
        ~CycleDone()
        {
            self->ringCycles.fetch_add(1, std::memory_order_relaxed);
            self->inCycle.store(false, std::memory_order_seq_cst);
        }
    } cycleDone{ self };
    self->outRing = self->outRingAsked.load(std::memory_order_seq_cst);
    self->cycleFrameTime = times.frameTime;
    if (self->outRing != self->ringNotesFor) {
        /* (N3) another ring: none of its notes known */
        self->ringOutNotes.clear();
        self->ringPending.clear();
        self->ringNotesFor = self->outRing;
    }
    if (self->outRing) {
        const uint32_t evicted = zynring_watchdog(self->outRing);
        for (uint32_t bits = evicted; bits; bits &= bits - 1) {
            self->ringEvicted.fetch_add(1, std::memory_order_relaxed);
        }
    }
    const uint32_t nframes = times.nframes;
    const uint32_t rate = times.rate ? times.rate : 48000;
    self->rate = rate;
    const uint64_t cycleStart = times.cycleStart;
    const uint64_t latency = times.latency;
    self->periodUs.store((uint32_t)latency, std::memory_order_relaxed);

    /* the transport's position for this cycle: the process's one (the
     * first client in the cycle that follows the transport computes it) */
    HostCycle cycle;
    cycle.frameTime = times.frameTime;
    cycle.nframes = nframes;
    cycle.rate = rate;
    /* the time the output below puts at frame 0 */
    cycle.usAt0 = cycleStart - latency;
    cycle.clockPort = transportClockPort.load(std::memory_order_relaxed);
    HostTransportPosition position;
    const bool havePosition =
        hostTransportCycle(cycle, self->options.transport && canQuery, query, queryArg, position);

    /* in: what came in, and the transport's. With a note ring read (N2):
     * its records are Port 1's messages with their ids, and a port event
     * on Port 1 of the same frame and bytes as a record (each record
     * once, the first not taken) is that record's copy, dropped; the
     * port's other events (another source into the port, SysEx) come as
     * they are, with stand-ins: zynmod's ring-input rule (x_ring_input).
     * The records first, so that at one frame the ring's come first */
    self->cycleCount = 0;
    self->follow.beginCycle();
    for (int q = 0; q < boardPorts; q++) {
        self->mpeIn[q].configure(self->mpeInAsked[q].load(std::memory_order_relaxed));
    }
    self->takeRingIn(times);
    const size_t ringCount = self->ringInCount;
    for (size_t i = 0; i < inCount && i < maxCycleEvents; i++) {
        const MidiCycleInput &e = in[i];
        bool duplicate = false;
        if (ringCount && e.port == ringInPort && e.data && e.length > 0 && e.length <= 3
            && e.data[0] != 0xF0) {
            for (size_t k = 0; k < ringCount; k++) {
                Impl::RingIn &r = self->ringIn[k];
                if (!r.taken && !r.expr && r.frame == e.frame && r.size == e.length
                    && memcmp(r.data, e.data, e.length) == 0) {
                    r.taken = true;
                    duplicate = true;
                    break;
                }
            }
            /* (N3) a pressure record's port copy: the poly pressure of its
             * frame, its note's channel and key (the values' resolutions
             * differ): the message the record comes as, with its id */
            if (!duplicate && e.length == 3 && (e.data[0] & 0xF0) == 0xA0) {
                for (size_t k = 0; k < ringCount; k++) {
                    Impl::RingIn &r = self->ringIn[k];
                    if (!r.taken && r.expr == HostExprPressure && r.size == 0
                        && r.frame == e.frame && r.channel == (e.data[0] & 0x0F)
                        && r.key == (e.data[1] & 0x7F)) {
                        r.taken = true;
                        r.size = 3;
                        memcpy(r.data, e.data, 3);
                        duplicate = true;
                        break;
                    }
                }
            }
        }
        self->portDuplicate[i] = duplicate;
    }
    for (size_t k = 0; k < ringCount; k++) {
        const Impl::RingIn &r = self->ringIn[k];
        const uint64_t at = cycleStart + latency + (uint64_t)r.frame * 1000000 / rate;
        if (r.expr && r.size == 0) {
            /* (N3) an expression without a message */
            self->addExpressionEvent(at, r.frame, (uint8_t)ringInPort, r.id, r.channel, r.key,
                                     r.expr, r.value);
            continue;
        }
        const size_t before = self->cycleCount;
        self->addEvent(at, r.frame, (uint8_t)ringInPort, r.data, r.size, true, r.id, r.flags);
        if (r.expr && self->cycleCount > before) {
            /* (a pressure record with its port copy: the record's value) */
            self->cycleEvents[before].exprValue = r.value;
        }
    }
    const bool reading = self->inLive.load(std::memory_order_relaxed);
    for (size_t i = 0; i < inCount; i++) {
        const MidiCycleInput &e = in[i];
        if (e.port < 0 || e.port >= boardPorts || e.length == 0 || !e.data
            || (e.port == 2 && !self->options.ctrlIn)) {
            continue;
        }
        if (i < maxCycleEvents && self->portDuplicate[i]) {
            self->ringInDuplicates.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        if (reading && e.port == ringInPort && e.data[0] >= 0x80 && e.data[0] < 0xF0) {
            /* no record: another source into the chain's port */
            self->ringInPortOnly.fetch_add(1, std::memory_order_relaxed);
        }
        self->addEvent(cycleStart + latency + (uint64_t)e.frame * 1000000 / rate, e.frame,
                       (uint8_t)e.port, e.data, e.length);
    }
    if (self->options.transport && havePosition
        && transportOwner.load(std::memory_order_acquire) == self
        && !followerBusy.exchange(true, std::memory_order_acquire)) {
        followTransport(self, nframes, rate, cycleStart, latency, position);
        followerBusy.store(false, std::memory_order_release);
    }
    if (self->cycleCount) {
        /* in time order, the earlier of equal times first: an insertion
         * sort (no allocation; the inputs come in order per port) */
        CycleEvent *events = self->cycleEvents;
        for (size_t i = 1; i < self->cycleCount; i++) {
            const CycleEvent e = events[i];
            size_t j = i;
            while (j > 0 && events[j - 1].timeUs > e.timeUs) {
                events[j] = events[j - 1];
                j--;
            }
            events[j] = e;
        }
        for (size_t i = 0; i < self->cycleCount; i++) {
            const CycleEvent &e = events[i];
            RecordHeader header = {};
            header.timeUs = e.timeUs;
            header.length = e.length;
            header.port = e.port;
            header.tag = e.tag;
            if (e.data) {
                header.noteId = e.noteId;
                header.exprKind = e.exprKind;
                header.exprValue = e.exprValue;
                header.exprChannel = e.exprChannel;
                header.exprKey = e.exprKey;
                /* MPE (B2), in time order: a member channel's bend, pressure
                 * and CC 74 its newest note's expression; every channel
                 * message fed (with its id: the ring's, else the stand-in).
                 * (API 28) a zone master's and a plain channel's the
                 * follow table's channel-wide values (its zone's, that
                 * channel's) */
                HostMpeWide wide[hostMpeMaxWide];
                int wideCount = 0;
                if (self->options.tagged && e.port < boardPorts && e.length > 0 && e.length <= 3) {
                    uint32_t id = 0;
                    uint8_t kind = 0;
                    float value = 0;
                    if (self->mpeIn[e.port].decode(e.data, e.length, e.noteId, &id, &kind, &value,
                                                   e.ringFlags, wide, &wideCount)
                        && e.exprKind == 0) {
                        header.noteId = id;
                        header.exprKind = kind;
                        header.exprValue = value;
                    }
                    for (int w = 0; w < wideCount; w++) {
                        self->follow.inputWide(e.frame, hostFollowGroup(e.port, wide[w].group),
                                               wide[w].kind, wide[w].value);
                    }
                }
                /* (API 27) the parents followed: the notes that came in
                 * (the ids the firmware gets with them: the library's
                 * tagged input), their expressions at their frames */
                if (self->options.tagged && e.port < boardPorts && header.noteId) {
                    const uint8_t type = e.length >= 3 ? (e.data[0] & 0xF0) : 0;
                    if (type == 0x90 && e.data[2] > 0) {
                        /* (its group: its MPE zone, else its plain channel) */
                        self->follow.inputNoteOn(
                            header.noteId,
                            hostFollowGroup(e.port, self->mpeIn[e.port].groupOf(e.data[0] & 0x0F)));
                    } else if (type == 0x80 || type == 0x90) {
                        self->follow.inputNoteOff(header.noteId, e.timeUs);
                    }
                    if (header.exprKind != 0) {
                        self->follow.inputExpression(e.frame, header.noteId, header.exprKind,
                                                     header.exprValue);
                    }
                }
            }
            if (self->inRing->write(header, e.data ? e.data : e.own)) {
                self->eventsIn++;
            } else {
                self->droppedIn++;
            }
        }
        sem_post(&self->inReady);
    }

    /* (N3) the expressions that waited for their note's on in vain */
    self->ringPending.expire(self->framesRun);
    self->ringUnmatched.store(self->ringPending.unmatched, std::memory_order_relaxed);

    /* out: what the firmware sent, a period later at its frame; the timed
     * messages at theirs (a pattern's note on the transport where this
     * cycle's transport reaches its beat), the two merged in time order */
    for (int p = 0; p <= outPorts; p++) {
        Ring *rings[2] = { self->outRings[p], self->timedRings[p] };
        if (!rings[0] && !rings[1]) {
            continue;
        }
        self->stage(p);
        /* MPE (B3): the encoder's settings, the tails, the setup at frame 0 */
        self->mpeCycle(p, rate, reserve, reserveArg);
        HostMpeEncoder &mpe = self->mpeOut[p];
        Staged *const list = self->staged[p];
        size_t &listCount = self->stagedCount[p];
        size_t listNext = 0; /* the staged ones placed (or dropped) so far */
        uint32_t last = 0;
        int written = 0;
        RecordHeader header;
        /* a ring's next one and its frame (INT64_MAX: a later cycle's) */
        auto next = [&](Ring *ring, RecordHeader &head, int64_t &frame) {
            while (ring && ring->peek(head)) {
                if (head.gen != 0 && havePosition) {
                    const int64_t at =
                        hostTransportPlace(position, head.beats, head.gen, head.noteOn != 0);
                    if (at == HostPlaceDrop) {
                        if (head.noteOn && head.noteId) {
                            self->rememberDroppedOn(p, head.noteId);
                        }
                        ring->pop(head);
                        continue;
                    }
                    frame = at == HostPlaceLater ? INT64_MAX : at;
                    return true;
                }
                /* the nearest frame (the times are whole microseconds, cut
                 * down: a clock's frame and back must not come a frame
                 * early) */
                frame = (int64_t)floor(
                    ((double)((int64_t)(head.timeUs + latency) - (int64_t)cycleStart) * rate)
                        / 1e6
                    + 0.5);
                return true;
            }
            return false;
        };
        /* the staging's next one not voided, and its frame */
        auto nextStaged = [&](int64_t &frame) {
            while (listNext < listCount) {
                const Staged &e = list[listNext];
                if (hostMidiAheadDropped(e.key, e.rev, e.timeUs)) {
                    listNext++;
                    self->aheadDropped++;
                    continue;
                }
                frame = (int64_t)floor(
                    ((double)((int64_t)(e.timeUs + latency) - (int64_t)cycleStart) * rate) / 1e6
                    + 0.5);
                return true;
            }
            return false;
        };
        for (;;) {
            /* the earliest of the two rings' and the staging's next ones */
            RecordHeader heads[2];
            int64_t frames[2] = { 0, 0 };
            int64_t stagedFrame = 0;
            const bool have[2] = { next(rings[0], heads[0], frames[0]),
                                   next(rings[1], heads[1], frames[1]) };
            const bool haveStaged = nextStaged(stagedFrame);
            if (!have[0] && !have[1] && !haveStaged) {
                break;
            }
            if (haveStaged
                && (!have[0] || stagedFrame < frames[0]
                    || (stagedFrame == frames[0] && list[listNext].timeUs < heads[0].timeUs))
                && (!have[1] || stagedFrame < frames[1]
                    || (stagedFrame == frames[1] && list[listNext].timeUs < heads[1].timeUs))) {
                if (stagedFrame >= (int64_t)nframes) {
                    break; /* next cycle's (the others' next are later still) */
                }
                const Staged &e = list[listNext];
                const uint32_t offset =
                    stagedFrame < (int64_t)last ? last : (uint32_t)stagedFrame;
                /* the parents' expressions before it, to their children */
                self->followUpTo(p, offset, false, last, times.frameTime, reserve, reserveArg);
                if (e.exprKind != 0) {
                    /* (a child's own: the parent's pitch added) */
                    const float value = self->follow.own(e.noteId, e.exprKind, e.exprValue, offset);
                    const int placed = self->placeExpression(
                        p, offset, times.frameTime, e.port, e.noteId, e.exprChannel, e.exprKey,
                        e.exprKind, value, reserve, reserveArg);
                    if (placed == 0 && written > 0) {
                        break;
                    }
                    if (placed == 0) {
                        self->droppedOut++;
                    }
                    listNext++;
                    if (placed > 0) {
                        last = offset;
                        written++;
                        if (placed == 1) {
                            self->eventsOut++;
                        }
                        self->aheadPlaced++;
                    }
                    continue;
                }
                /* a child whose parent ended at or before its note on: not
                 * placed, nor its note off */
                if (self->afterParentEnd(p, e.data, e.length, e.noteId, e.parent, e.noteFlags,
                                         stagedFrame, cycleStart, latency)) {
                    listNext++;
                    continue;
                }
                /* (API 27) a copy of a note this output has (one note on
                 * per id): not placed */
                if (self->noteCopy(p, e.port, e.data, e.length, e.noteId, offset)) {
                    listNext++;
                    continue;
                }
                if (self->mpeEncodes(p, e.port) && e.length <= 3) {
                    /* MPE: the encoder's messages for it, at its frame */
                    const int n = mpe.message(e.data, e.length, e.noteId,
                                              self->framesRun + offset, self->mpeMessages);
                    self->placeMpe(p, n, offset, e.port, reserve, reserveArg);
                    if (stagedFrame < 0) {
                        self->aheadLate++;
                    }
                    listNext++;
                    last = offset;
                    written++;
                    self->aheadPlaced++;
                    self->followNote(p, e.port, e.data, e.length, e.noteId, e.parent, e.noteFlags,
                                     e.follow, e.amount, offset, last, times.frameTime, reserve,
                                     reserveArg);
                    continue;
                }
                uint8_t *room = reserve(reserveArg, p, e.port, offset, e.length);
                if (!room) {
                    if (written == 0) {
                        listNext++;
                        self->droppedOut++;
                        continue;
                    }
                    /* tried again next cycle: not a copy then */
                    self->noteUnplaced(p, e.port, e.data, e.length, e.noteId);
                    break;
                }
                memcpy(room, e.data, e.length);
                if (self->toRing(p, e.port)) {
                    self->ringRecord(times.frameTime + offset, room, e.length, e.noteId, e.parent,
                                     e.noteFlags);
                }
                if (stagedFrame < 0) {
                    /* after its cycle: at frame 0, counted */
                    self->aheadLate++;
                }
                listNext++;
                last = offset;
                written++;
                self->eventsOut++;
                self->aheadPlaced++;
                self->followNote(p, e.port, e.data, e.length, e.noteId, e.parent, e.noteFlags,
                                 e.follow, e.amount, offset, last, times.frameTime, reserve,
                                 reserveArg);
                continue;
            }
            if (!have[0] && !have[1]) {
                break;
            }
            const int which = !have[0]                ? 1
                              : !have[1]              ? 0
                              : frames[1] < frames[0] ? 1
                              : frames[0] < frames[1] ? 0
                                                      : (heads[1].timeUs < heads[0].timeUs ? 1 : 0);
            Ring &ring = *rings[which];
            header = heads[which];
            const int64_t frame = frames[which];
            if (frame >= (int64_t)nframes) {
                break; /* next cycle's (the other ring's next is later still) */
            }
            const uint32_t offset = frame < (int64_t)last ? last : (uint32_t)frame;
            /* the parents' expressions before it, to their children */
            self->followUpTo(p, offset, false, last, times.frameTime, reserve, reserveArg);
            if (header.exprKind != 0) {
                const float value =
                    self->follow.own(header.noteId, header.exprKind, header.exprValue, offset);
                const int placed = self->placeExpression(
                    p, offset, times.frameTime, header.port, header.noteId, header.exprChannel,
                    header.exprKey, header.exprKind, value, reserve, reserveArg);
                if (placed == 0 && written > 0) {
                    break; /* the rest next cycle */
                }
                if (placed == 0) {
                    self->droppedOut++;
                }
                ring.pop(header);
                if (placed > 0) {
                    last = offset;
                    written++;
                    if (placed == 1) {
                        self->eventsOut++;
                    }
                }
                continue;
            }
            if (header.length <= 3 && header.noteId) {
                uint8_t bytes[3];
                ring.data(header, bytes);
                /* a child whose parent ended at or before its note on: not
                 * placed, nor its note off */
                if (self->afterParentEnd(p, bytes, header.length, header.noteId, header.parent,
                                         header.noteFlags, frame, cycleStart, latency)) {
                    ring.pop(header);
                    continue;
                }
                /* (API 27) a copy of a note this output has: not placed */
                if (self->dedupes(p, header.port)
                    && self->noteCopy(p, header.port, bytes, header.length, header.noteId,
                                      offset)) {
                    ring.pop(header);
                    continue;
                }
            }
            if (self->mpeEncodes(p, header.port) && header.length <= 3) {
                /* MPE: the encoder's messages for it, at its frame */
                uint8_t bytes[3];
                ring.data(header, bytes);
                ring.pop(header);
                const int n = mpe.message(bytes, header.length, header.noteId,
                                          self->framesRun + offset, self->mpeMessages);
                self->placeMpe(p, n, offset, header.port, reserve, reserveArg);
                last = offset;
                written++;
                self->followNote(p, header.port, bytes, header.length, header.noteId,
                                 header.parent, header.noteFlags, header.follow, header.amount,
                                 offset, last, times.frameTime, reserve, reserveArg);
                continue;
            }
            uint8_t *room = reserve(reserveArg, p, header.port, offset, header.length);
            if (!room) {
                if (written == 0) {
                    /* never fits: dropped */
                    ring.pop(header);
                    self->droppedOut++;
                    continue;
                }
                if (header.length <= 3) {
                    /* tried again next cycle: not a copy then */
                    uint8_t bytes[3];
                    ring.data(header, bytes);
                    self->noteUnplaced(p, header.port, bytes, header.length, header.noteId);
                }
                break; /* the rest next cycle */
            }
            ring.data(header, room);
            ring.pop(header);
            if (self->toRing(p, header.port)) {
                self->ringRecord(times.frameTime + offset, room, header.length, header.noteId,
                                 header.parent, header.noteFlags);
            }
            last = offset;
            written++;
            self->eventsOut++;
            if (header.length <= 3) {
                self->followNote(p, header.port, room, header.length, header.noteId,
                                 header.parent, header.noteFlags, header.follow, header.amount,
                                 offset, last, times.frameTime, reserve, reserveArg);
            }
        }
        /* the cycle's rest of the parents' expressions, to their children */
        self->followUpTo(p, 0, true, last, times.frameTime, reserve, reserveArg);
        if (listNext > 0) {
            /* the placed ones out of the staging (no allocation) */
            memmove(list, list + listNext, (listCount - listNext) * sizeof(Staged));
            listCount -= listNext;
        }
    }
    self->framesRun += nframes;
    /* (the outputs' time at the cycle's end: the firmware's timeline) */
    self->follow.endCycle(cycleStart - latency + (uint64_t)nframes * 1000000 / rate);
    self->mpeCount();
}

void MidiCycle::send(int port, const uint8_t *message, size_t length)
{
    /* midi_out: one port's, or the music's merged (not the SysEx API, not
     * the USB HOST ports) */
    const bool main = impl->options.mainOut < 0 ? (port != 2 && port < boardPorts)
                                                : port == impl->options.mainOut;
    sendRouted(port, message, length, true, main);
}

void MidiCycle::sendAt(int port, const uint8_t *message, size_t length, uint64_t monotonicUs,
                       double beats, uint32_t gen, uint64_t ahead)
{
    const bool main = impl->options.mainOut < 0 ? (port != 2 && port < boardPorts)
                                                : port == impl->options.mainOut;
    sendRouted(port, message, length, true, main, monotonicUs, beats, gen, ahead);
}

void MidiCycle::sendRouted(int port, const uint8_t *message, size_t length, bool own, bool chain,
                           uint64_t monotonicUs, double beats, uint32_t gen, uint64_t ahead)
{
    Impl *self = impl;
    if (!self->started || port < 0 || port >= outPorts || length == 0 || length > 0xFFFFFF) {
        return;
    }
    if (monotonicUs == 0) {
        ahead = 0;
    }
    Ring *const *rings = ahead != 0          ? self->aheadRings
                         : monotonicUs != 0 ? self->timedRings
                                            : self->outRings;
    RecordHeader header = {};
    header.length = (uint32_t)length;
    header.port = (uint8_t)port;
    /* the note's id (the sink's, hostMidiOutputNote) */
    header.noteId = hostMidiOutputNote(&header.parent, &header.noteFlags);
    /* (API 27) the parent's expressions it follows */
    header.follow = hostMidiOutputFollow(&header.amount);
    if (monotonicUs != 0) {
        /* stamped: the timed rings, at its frame */
        header.timeUs = monotonicUs;
        header.beats = beats;
        header.gen = ahead != 0 ? 0 : gen;
        header.ahead = ahead;
        header.noteOn = length == 3 && (message[0] & 0xF0) == 0x90 && message[2] > 0;
    } else {
        header.timeUs = monotonicMicros();
    }
    if (own && rings[port] && !rings[port]->write(header, message)) {
        self->droppedOut++;
    }
    if (chain && !rings[outPorts]->write(header, message)) {
        self->droppedOut++;
    }
}

void MidiCycle::sendExpression(int port, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                               float value, uint64_t monotonicUs, uint64_t ahead)
{
    const bool main = impl->options.mainOut < 0 ? (port != 2 && port < boardPorts)
                                                : port == impl->options.mainOut;
    sendExpressionRouted(port, id, channel, key, kind, value, true, main, monotonicUs, ahead);
}

void MidiCycle::sendExpressionRouted(int port, uint32_t id, uint8_t channel, uint8_t key,
                                     uint8_t kind, float value, bool own, bool chain,
                                     uint64_t monotonicUs, uint64_t ahead)
{
    Impl *self = impl;
    if (!self->started || port < 0 || port >= outPorts || kind == HostExprNone
        || kind >= hostExprKinds) {
        return;
    }
    /* stamped: made ahead (not in time order: the staging) */
    Ring *const *rings = monotonicUs != 0 ? self->aheadRings : self->outRings;
    RecordHeader header = {};
    header.length = 0;
    header.port = (uint8_t)port;
    header.noteId = id;
    header.exprKind = kind;
    header.exprChannel = channel & 0x0F;
    header.exprKey = key & 0x7F;
    header.exprValue = value;
    if (monotonicUs != 0) {
        header.timeUs = monotonicUs;
        header.ahead = ahead != 0 ? ahead : midiAheadWord(0, 0);
    } else {
        header.timeUs = monotonicMicros();
    }
    if (own && rings[port] && !rings[port]->write(header, nullptr)) {
        self->droppedOut++;
    }
    if (chain && !rings[outPorts]->write(header, nullptr)) {
        self->droppedOut++;
    }
}

void MidiCycle::setEncoding(int port, int encoding)
{
    if (port >= 0 && port < outPorts && encoding >= 0 && encoding <= MidiEncodingIds) {
        impl->encodings[port].store((uint8_t)encoding, std::memory_order_relaxed);
    }
}

void MidiCycle::setMpeOut(int port, uint64_t settings)
{
    if (port >= 0 && port < outPorts) {
        impl->mpeOutAsked[port].store(settings, std::memory_order_relaxed);
    }
}

void MidiCycle::setMpeIn(int port, uint64_t settings)
{
    if (port >= 0 && port < boardPorts) {
        impl->mpeInAsked[port].store(settings, std::memory_order_relaxed);
    }
}

int MidiCycle::encoding(int port) const
{
    return impl->encodingOf((uint8_t)port);
}

bool MidiCycle::setNoteRings(void *outRing, void *inRing)
{
    zynring *out = (zynring *)outRing;
    zynring *in = (zynring *)inRing;
    if ((out && zynring_check(out, ZYNRING_VERSION, sizeof(zynring_midi)) != 0)
        || (in && zynring_check(in, ZYNRING_VERSION, sizeof(zynring_midi)) != 0)) {
        return false;
    }
    Impl *self = impl;
    /* the ring read: let go and taken here, under the cycle's flag (a
     * cycle holds it a few microseconds; one that finds it taken skips the
     * ring that cycle): the caller may free the old ring on return; the
     * cycle claims its cursor on the new one */
    while (self->inRingBusy.exchange(true, std::memory_order_acquire)) {
        struct timespec us = { 0, 50000 };
        nanosleep(&us, nullptr);
    }
    self->inRingAsked.store(in, std::memory_order_seq_cst);
    if (self->inRingHeld != in) {
        self->dropRingIn();
        self->inRingHeld = in;
    }
    self->inRingBusy.store(false, std::memory_order_release);
    zynring *old = self->outRingAsked.exchange(out, std::memory_order_seq_cst);
    if (old == out) {
        return true;
    }
    /* a cycle under way may write the old one still: its end (a cycle that
     * starts from now on takes the new one) */
    const uint64_t seen = self->ringCycles.load(std::memory_order_seq_cst);
    for (int i = 0; i < 1000 && self->inCycle.load(std::memory_order_seq_cst)
                    && self->ringCycles.load(std::memory_order_seq_cst) == seen;
         i++) {
        struct timespec ms = { 0, 1000000 };
        nanosleep(&ms, nullptr);
    }
    return true;
}

void *MidiCycle::noteOutRing(void) const
{
    return impl->outRingAsked.load(std::memory_order_acquire);
}

void MidiCycle::markShutDown(void)
{
    impl->shutDown = true;
}

void MidiCycle::countXrun(void)
{
    impl->xruns++;
}

uint32_t MidiCycle::periodUs(void) const
{
    return impl->started ? impl->periodUs.load(std::memory_order_relaxed) : 0;
}

std::string MidiCycle::name(void) const
{
    return impl->clientName;
}

const MidiCycleOptions &MidiCycle::options(void) const
{
    return impl->options;
}

MidiCycleStats MidiCycle::stats(void) const
{
    MidiCycleStats stats;
    stats.running = impl->started;
    stats.shutDown = impl->shutDown;
    stats.xruns = impl->xruns;
    stats.cycles = impl->cycles;
    stats.eventsIn = impl->eventsIn;
    stats.eventsOut = impl->eventsOut;
    stats.droppedIn = impl->droppedIn;
    stats.droppedOut = impl->droppedOut;
    stats.aheadPlaced = impl->aheadPlaced;
    stats.aheadLate = impl->aheadLate;
    stats.aheadDropped = impl->aheadDropped;
    stats.idsIn = impl->idsIn;
    stats.expressionPlaced = impl->expressionPlaced;
    stats.expressionDropped = impl->expressionDropped;
    stats.expressionOrphaned = impl->expressionOrphaned;
    stats.ringAttached = impl->outRingAsked.load() != nullptr;
    stats.ringRecords = impl->ringRecords;
    stats.ringDropped = impl->ringDropped;
    stats.ringNoReader = impl->ringNoReader;
    stats.ringEvicted = impl->ringEvicted;
    stats.ringInAttached = impl->inRingAsked.load() != nullptr;
    stats.ringInLive = impl->inLive.load();
    stats.ringInRecords = impl->ringInRecords;
    stats.ringInStale = impl->ringInStale;
    stats.ringInDuplicates = impl->ringInDuplicates;
    stats.ringInPortOnly = impl->ringInPortOnly;
    stats.ringInSkipped = impl->ringInSkipped;
    stats.ringInResumes = impl->ringInResumes;
    stats.ringInRefused = impl->ringInRefused;
    stats.ringInDetaches = impl->ringInDetaches;
    stats.ringExpressions = impl->ringExpressions;
    stats.ringClamped = impl->ringClamped;
    stats.ringWaited = impl->ringWaited;
    stats.ringUnmatched = impl->ringUnmatched;
    stats.ringEnded = impl->ringEnded;
    stats.ringInExpressions = impl->ringInExpressions;
    stats.ringInUnknown = impl->ringInUnknown;
    stats.mpeExpressionsIn = impl->mpeExpressionsIn;
    stats.mpeZoneChanges = impl->mpeZoneChanges;
    stats.mpeMarked = impl->mpeMarked;
    for (int q = 0; q < boardPorts; q++) {
        stats.mpeZones[q] = impl->mpeZones[q];
    }
    stats.mpeNotes = impl->mpeNotes;
    stats.mpeSteals = impl->mpeSteals;
    stats.mpeSetups = impl->mpeSetups;
    stats.mpeExpressionsOut = impl->mpeExpressionsOut;
    stats.mpeUnmatched = impl->mpeUnmatched;
    stats.mpeEnds = impl->mpeEnds;
    stats.mpeFreed = impl->mpeFreed;
    stats.mpeDropped = impl->mpeDropped;
    stats.mpeWaited = impl->mpeWaited;
    stats.mpeActive = impl->mpeActive;
    stats.dupOns = impl->dupOns;
    stats.dupOffs = impl->dupOffs;
    stats.dupExpressions = impl->dupExpressions;
    stats.dupEvicted = impl->dupEvicted;
    stats.followParents = impl->followParents;
    stats.followEvicted = impl->followEvicted;
    stats.followChildren = impl->followChildren;
    stats.followFull = impl->followFull;
    stats.followStarts = impl->followStarts;
    stats.followPassed = impl->followPassed;
    stats.followOverflow = impl->followOverflow;
    stats.followWide = impl->followWide;
    stats.followGroupsEvicted = impl->followGroupsEvicted;
    stats.followSounding = impl->followSounding;
    stats.followSoundingChildren = impl->followSoundingChildren;
    stats.followAfterEnd = impl->followAfterEnd;
    stats.followAfterEndOffs = impl->followAfterEndOffs;
    stats.pulses = pulses;
    stats.bpm = impl->options.transport ? transportBpm.load() : 0.0f;
    stats.rolling = impl->options.transport && transportRolling;
    return stats;
}

/* --- the follower's side for the firmware thread --- */

void midiCyclePoll(void)
{
    MidiCycle::Impl *owner = nullptr;
    int down = 0;
    {
        std::lock_guard<std::mutex> guard(registryLock);
        if (registry.empty() && applied < 0) {
            return;
        }
        owner = transportOwner.load();
        for (MidiCycle::Impl *client : registry) {
            if (client->shutDown && !client->reported) {
                client->reported = true;
                down++;
            }
        }
    }
    const float bpm = owner ? transportBpm.load() : 0.0f;
    if (bpm != applied) {
        applied = bpm;
        hostSetTransportClock(bpm, transportClockPort);
    }
    for (int i = 0; i < down; i++) {
        hostLogHost("host: the JACK server shut a client down: no JACK MIDI from it from now on");
    }
}

void midiCycleTransportJoin(int tag)
{
    if (tag < 1 || tag > 72) {
        return;
    }
    joinWords[(tag - 1) / 64].fetch_or(1ull << ((tag - 1) % 64), std::memory_order_acq_rel);
}

void midiCycleNoteBbt(int bar, int beat, int tick)
{
    transportBar.store(bar, std::memory_order_relaxed);
    transportBeat.store(beat, std::memory_order_relaxed);
    transportTick.store(tick, std::memory_order_relaxed);
}

MidiTransportStats midiCycleTransportStats(void)
{
    MidiTransportStats stats;
    {
        std::lock_guard<std::mutex> guard(registryLock);
        MidiCycle::Impl *owner = transportOwner.load();
        stats.following = owner != nullptr;
        if (owner) {
            stats.client = owner->clientName;
        }
    }
    stats.rolling = stats.following && transportRolling;
    stats.bpm = stats.following ? transportBpm.load() : 0.0f;
    stats.quarter = transportQuarter;
    stats.bar = transportBar;
    stats.beat = transportBeat;
    stats.tick = transportTick;
    stats.pulses = pulses;
    stats.starts = starts;
    stats.stops = stops;
    stats.continues = continues;
    stats.relocations = relocations;
    stats.joins = joins;
    stats.interpolatedCycles = interpolatedCycles;
    stats.stalls = stalls;
    return stats;
}
