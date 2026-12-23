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
#include "midi.h"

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
    uint8_t pad[5];
    uint64_t ahead;   /* out, made ahead: hostMidiOutputAhead's word (0: not) */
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
};
const size_t maxCycleEvents = 1024;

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

    /* the audio thread's own */
    CycleEvent cycleEvents[maxCycleEvents];
    size_t cycleCount = 0;

    void addEvent(uint64_t timeUs, uint8_t port, const uint8_t *data, uint32_t length)
    {
        if (cycleCount >= maxCycleEvents) {
            droppedIn++;
            return;
        }
        CycleEvent &e = cycleEvents[cycleCount++];
        e.timeUs = timeUs;
        e.port = port;
        e.tag = 0;
        e.data = data;
        e.length = length;
    }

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
                                           self->options.source, header.timeUs)) {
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

MidiCycle::MidiCycle() : impl(new Impl)
{
}

MidiCycle::~MidiCycle()
{
    stop();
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
                           &self->aheadLate, &self->aheadDropped }) {
        *counter = 0;
    }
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
    const uint32_t nframes = times.nframes;
    const uint32_t rate = times.rate ? times.rate : 48000;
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

    /* in: what came in, and the transport's */
    self->cycleCount = 0;
    for (size_t i = 0; i < inCount; i++) {
        const MidiCycleInput &e = in[i];
        if (e.port < 0 || e.port >= boardPorts || e.length == 0 || !e.data
            || (e.port == 2 && !self->options.ctrlIn)) {
            continue;
        }
        self->addEvent(cycleStart + latency + (uint64_t)e.frame * 1000000 / rate, (uint8_t)e.port,
                       e.data, e.length);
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
            if (self->inRing->write(header, e.data ? e.data : e.own)) {
                self->eventsIn++;
            } else {
                self->droppedIn++;
            }
        }
        sem_post(&self->inReady);
    }

    /* out: what the firmware sent, a period later at its frame; the timed
     * messages at theirs (a pattern's note on the transport where this
     * cycle's transport reaches its beat), the two merged in time order */
    for (int p = 0; p <= outPorts; p++) {
        Ring *rings[2] = { self->outRings[p], self->timedRings[p] };
        if (!rings[0] && !rings[1]) {
            continue;
        }
        self->stage(p);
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
                uint8_t *room = reserve(reserveArg, p, e.port, offset, e.length);
                if (!room) {
                    if (written == 0) {
                        listNext++;
                        self->droppedOut++;
                        continue;
                    }
                    break;
                }
                memcpy(room, e.data, e.length);
                if (stagedFrame < 0) {
                    /* after its cycle: at frame 0, counted */
                    self->aheadLate++;
                }
                listNext++;
                last = offset;
                written++;
                self->eventsOut++;
                self->aheadPlaced++;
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
            uint8_t *room = reserve(reserveArg, p, header.port, offset, header.length);
            if (!room) {
                if (written == 0) {
                    /* never fits: dropped */
                    ring.pop(header);
                    self->droppedOut++;
                    continue;
                }
                break; /* the rest next cycle */
            }
            ring.data(header, room);
            ring.pop(header);
            last = offset;
            written++;
            self->eventsOut++;
        }
        if (listNext > 0) {
            /* the placed ones out of the staging (no allocation) */
            memmove(list, list + listNext, (listCount - listNext) * sizeof(Staged));
            listCount -= listNext;
        }
    }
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
