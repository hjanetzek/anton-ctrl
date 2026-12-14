/*
 * jackmidi.cpp - JACK MIDI clients and the transport follower (see
 * jackmidi.h).
 *
 * Threads, per client:
 *   - JACK's process thread (real time): reads the input ports, writes the
 *     output ports, and in one client (the transport's owner) follows the
 *     transport. It takes no lock and allocates nothing.
 *   - the firmware thread: what the firmware sends (send(), from the MIDI
 *     sink or the library's output tap) and the tempo into the firmware
 *     (jackMidiPoll).
 *   - the delivery thread: hands what came in (and the transport's clock)
 *     to the board's ports or the tagged input, each at its time.
 * Between them single-producer single-consumer rings of records (Ring
 * below, std::atomic indices): one from the process thread to the delivery
 * thread, one per output port from the firmware thread to the process
 * thread. A semaphore wakes the delivery thread (sem_post is safe in real
 * time).
 *
 * The transport (--transport jack; the library's ANTON_TRANSPORT_JACK): one
 * follower for the process, whatever the number of clients. It runs in the
 * process callback of the client that owns it (transportOwner: the first
 * client started that follows the transport; when it stops, after its
 * deactivation, another one that follows takes it over, the follower's
 * state carried on). Each cycle it reads jack_transport_query(). Its
 * position in quarter notes comes from the BBT fields when the timebase
 * master gives them (zynseq does: bar, beat, tick, ticks_per_beat,
 * beats_per_bar, beats_per_minute; beat_type when it is a power of two,
 * else a beat is a quarter note), else from the frame and the last tempo
 * (120 BPM before any). A master whose BBT does not move from one cycle to
 * the next while the transport rolls (stock zynseq does not advance its
 * tick within a beat) is taken as stalled: the position is the last one the
 * BBT gave plus the frames since, at the tempo, until the BBT moves again
 * and the follower locks onto it. A tick of 0 tells nothing of where in the
 * beat the transport is: a master that sets JackBBTFrameOffset says how many
 * frames before the cycle its BBT was (bbt_offset: then the position is the
 * BBT plus those frames at the tempo, exact after any tempo change, and the
 * BBT counts as moving every cycle); without it the phase comes from the
 * frames at the tempo when they fall inside the beat the BBT names (a
 * constant tempo since frame 0, as zynseq's timebase gives it), else it is
 * the beat's start (bar_start_tick does not help: it counts the ticks to
 * the bar, not the frame the bar began at). The clock it feeds:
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
 *   - a join (jackTransportJoin: a preset that has run its onReady while
 *     the transport rolls): Song Position and Continue for that context
 *     only, just before the downbeat clock of the next bar.
 * All of these reach every context (tag 0) but a join's and the clock,
 * which reaches every context but those loaded since the last Start or
 * Continue that reached every one, until their join (hostMidiTagTransport:
 * a preset counting clocks from its load is not out of phase meanwhile).
 * The tempo
 * (beats_per_minute while BBT is valid, 0 otherwise) goes to the
 * firmware's transport (hostSetTransportClock): transport.getTempo(),
 * getBpm() and the presets' internal clocks follow it.
 */
#include "jackmidi.h"
#include "hostapi.h"
#include "midi.h"

#include <jack/jack.h>
#include <jack/midiport.h>
#include <jack/transport.h>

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
    uint32_t length;  /* bytes after the header */
    uint8_t port;     /* board port; in: | 0x80 for the transport's own */
    uint8_t tag;      /* in, the transport's own: its context, 0 all, 0xFF the clock */
    uint8_t pad[2];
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

const int boardPorts = hostMidiPorts; /* 0-4: the inputs, and the first outputs */
const char *const portStems[boardPorts] = { "Port 1", "Port 2", "CTRL", "MIDI 1", "MIDI 2" };
/* the outputs: the board's five, then the USB HOST ports as such (5, 6) */
const int outPorts = boardPorts + 2;
const char *const outNames[outPorts] = { "Port 1 out", "Port 2 out", "CTRL out", "MIDI 1 out",
                                         "MIDI 2 out", "usbhost1",   "usbhost2" };
/* the port map's ids (docs/port-map-plan.md): each output's alias
 * CLIENT:ID, the name of the two new ones */
const char *const outIds[outPorts] = { "usbdev1", "usbdev2", "ctrl", "midi1",
                                       "midi2",   "usbhost1", "usbhost2" };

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

} // namespace

/* --- a client --- */

struct JackMidiClient::Impl {
    jack_client_t *client = nullptr;
    JackMidiOptions options;
    std::string clientName;
    jack_port_t *mergedOut = nullptr;
    jack_port_t *inPorts[boardPorts] = {};
    jack_port_t *outPortsOf[outPorts] = {};

    Ring *inRing = nullptr;            /* process thread -> delivery thread */
    Ring *outRings[outPorts + 1] = {}; /* firmware thread -> process thread; [7] merged */
    /* the same, messages stamped with a time ahead (the modulation engine's
     * patterns, sendRoutedAt): in time order, each placed at its frame,
     * merged with the others */
    Ring *timedRings[outPorts + 1] = {};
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

    /* the process thread's own */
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
};

namespace
{

/* --- the clients, and the transport follower --- */

std::mutex registryLock; /* the list; the clients' own threads never take it */
std::vector<JackMidiClient::Impl *> registry;

/* the client whose process thread runs the follower */
std::atomic<JackMidiClient::Impl *> transportOwner{ nullptr };
/* taken by the owner's process thread for the cycle: what the follower
 * kept is handed from one owner to the next through it */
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

/* the follower's state: the owner's process thread's (followerBusy) */
struct TransportFollower {
    bool wasRolling = false;
    double lastEnd = 0;     /* quarter notes at the end of the last cycle */
    int64_t nextPulse = 0;  /* the next pulse to send, in 1/24 quarter notes */
    double fallbackBpm = 120;
    /* the last BBT seen, and where it was last seen to move */
    bool haveBbt = false;
    int32_t lastBar = 0, lastBeat = 0, lastTick = 0;
    double anchorQuarter = 0;
    jack_nframes_t anchorFrame = 0;
    bool interpolating = false;
    /* joins waiting for the next bar */
    uint64_t pendingJoins[2] = { 0, 0 };
    /* pulses in a bar (the BBT's meter; 4/4 without one) */
    int64_t pulsesPerBar = 96;
} follower;

bool isPowerOfTwoBeat(float beatType)
{
    return beatType == 1 || beatType == 2 || beatType == 4 || beatType == 8 || beatType == 16
           || beatType == 32;
}

void songPosition(JackMidiClient::Impl *self, uint64_t timeUs, uint8_t tag, int64_t sixteenths)
{
    if (sixteenths < 0) {
        sixteenths = 0;
    }
    if (sixteenths > 16383) {
        sixteenths = 16383;
    }
    self->addOwn(timeUs, tag, 0xF2, (int)(sixteenths & 0x7F), (int)((sixteenths >> 7) & 0x7F));
}

void followTransport(JackMidiClient::Impl *self, jack_nframes_t nframes, jack_nframes_t rate,
                     uint64_t cycleStart, uint64_t latency)
{
    if (followerFresh.exchange(false, std::memory_order_acq_rel)) {
        follower = TransportFollower();
    }
    jack_position_t position;
    const jack_transport_state_t state = jack_transport_query(self->client, &position);
    const bool rolling = state == JackTransportRolling;
    const bool bbt = (position.valid & JackPositionBBT) && position.beats_per_minute > 0
                     && position.ticks_per_beat > 0 && position.beats_per_bar > 0;

    double quarterPerBeat = 1;
    double beatsPerBar = 4;
    double bpm = follower.fallbackBpm;
    double start;
    if (bbt) {
        if (isPowerOfTwoBeat(position.beat_type)) {
            quarterPerBeat = 4.0 / position.beat_type;
        }
        bpm = position.beats_per_minute;
        follower.fallbackBpm = bpm;
        beatsPerBar = position.beats_per_bar;
        const double beatStart =
            (position.bar - 1) * (double)position.beats_per_bar + (position.beat - 1);
        double beats = beatStart + position.tick / position.ticks_per_beat;
        /* the BBT of a frame before this cycle's (JackBBTFrameOffset): that
         * many frames at the tempo since */
        const bool offset = (position.valid & JackBBTFrameOffset) != 0;
        if (offset) {
            beats += position.bbt_offset / (double)rate * bpm / 60.0;
        } else if (position.tick == 0) {
            /* a tick at the beat's start may be one that does not advance
             * (stock zynseq): where in the beat the transport is, from the
             * frames at the tempo, when that falls inside the beat the BBT
             * names (a master that changed tempo before does not: then the
             * beat's start). The rest of the position says no more:
             * bar_start_tick counts the ticks to the bar's start, not the
             * frame it began at (and pipewire's JACK passes it on only
             * while stopped) */
            const double fromFrames = position.frame / (double)rate * bpm / 60.0;
            if (fromFrames >= beatStart && fromFrames < beatStart + 1) {
                beats = fromFrames;
            }
        }
        const double fromBbt = beats * quarterPerBeat;
        const double perFrameNow = bpm / 60.0 / rate * quarterPerBeat;
        /* a stalled tick: the BBT as in the cycle before while the frames
         * roll on (with a frame offset the BBT says where the transport is
         * every cycle) */
        const bool moved = offset || !follower.haveBbt || position.bar != follower.lastBar
                           || position.beat != follower.lastBeat
                           || position.tick != follower.lastTick || !rolling
                           || !follower.wasRolling;
        if (moved) {
            follower.anchorQuarter = fromBbt;
            follower.anchorFrame = position.frame;
            follower.interpolating = false;
            start = fromBbt;
        } else if (position.frame > follower.anchorFrame) {
            start = follower.anchorQuarter
                    + (double)(position.frame - follower.anchorFrame) * perFrameNow;
            if (!follower.interpolating) {
                stalls++;
            }
            follower.interpolating = true;
            interpolatedCycles++;
        } else {
            start = fromBbt;
        }
        follower.haveBbt = true;
        follower.lastBar = position.bar;
        follower.lastBeat = position.beat;
        follower.lastTick = position.tick;
        transportBar = position.bar;
        transportBeat = position.beat;
        transportTick = position.tick;
    } else {
        follower.haveBbt = false;
        follower.interpolating = false;
        start = position.frame / (double)rate * bpm / 60.0;
    }
    const double perFrame = bpm / 60.0 / rate * quarterPerBeat; /* quarter notes */
    const double end = start + nframes * perFrame;
    {
        const double barPulses = beatsPerBar * quarterPerBeat * 24;
        follower.pulsesPerBar =
            (barPulses >= 1 && fabs(barPulses - floor(barPulses + 0.5)) < 1e-6)
                ? (int64_t)floor(barPulses + 0.5)
                : 96;
    }
    transportBpm = bbt ? (float)position.beats_per_minute : 0.0f;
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
    if (rolling && !follower.wasRolling) {
        /* a roll that starts at a bar, or less than a pulse or a cycle
         * after it (a master that starts a cycle late), starts from the
         * top */
        const double late = std::max(1.0 / 24, nframes * perFrame) + 1e-9;
        const double barStart =
            bbt ? (position.bar - 1) * (double)position.beats_per_bar * quarterPerBeat : 0;
        const bool nearBar = start - barStart > -1e-9 && start - barStart < late;
        const bool fromTheTop = nearBar || position.frame == 0 || start < 1e-9;
        if (fromTheTop) {
            /* MIDI: the first Clock after Start is the downbeat. Near a bar
             * that is the bar's pulse, not the next pulse after the position
             * (a roll that began a fraction of a pulse into the bar had every
             * source started then a pulse behind the grid, and so behind a
             * source that joined later); a pulse already past goes out at
             * once */
            self->addOwn(at, 0, 0xFA);
            follower.nextPulse = nearBar ? (int64_t)floor(barStart * 24 + 1e-6)
                                         : (int64_t)ceil(start * 24 - 1e-6);
            starts++;
        } else {
            int64_t sixteenth = (int64_t)ceil(start * 4 - 1e-6);
            songPosition(self, at, 0, sixteenth);
            self->addOwn(at, 0, 0xFB);
            follower.nextPulse = sixteenth * 6;
            continues++;
        }
        everyoneTold = true;
    } else if (!rolling && follower.wasRolling) {
        self->addOwn(at, 0, 0xFC);
        stops++;
    } else if (rolling && fabs(start - follower.lastEnd) > 2.0 / 24 + nframes * perFrame) {
        /* relocated while rolling (a cycle that repeats or skips a period's
         * position, as at the start of a roll, is not one: the pulses
         * already sent are not sent again, the ones missed go out late) */
        int64_t sixteenth = (int64_t)ceil(start * 4 - 1e-6);
        self->addOwn(at, 0, 0xFC);
        songPosition(self, at, 0, sixteenth);
        self->addOwn(at, 0, 0xFB);
        follower.nextPulse = sixteenth * 6;
        relocations++;
        everyoneTold = true;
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
            if (follower.nextPulse % follower.pulsesPerBar == 0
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
    follower.wasRolling = rolling;
    follower.lastEnd = end;
}

int process(jack_nframes_t nframes, void *arg)
{
    JackMidiClient::Impl *self = (JackMidiClient::Impl *)arg;
    self->cycles++;
    const jack_nframes_t rate = jack_get_sample_rate(self->client);
    /* when this cycle began, on CLOCK_MONOTONIC */
    jack_nframes_t currentFrames;
    jack_time_t currentUsecs, nextUsecs;
    float periodUsecs;
    uint64_t cycleStart;
    const uint64_t now = monotonicMicros();
    if (jack_get_cycle_times(self->client, &currentFrames, &currentUsecs, &nextUsecs,
                             &periodUsecs)
        == 0) {
        const int64_t offset = (int64_t)now - (int64_t)jack_get_time();
        cycleStart = (uint64_t)((int64_t)currentUsecs + offset);
    } else {
        cycleStart = now - (uint64_t)jack_frames_since_cycle_start(self->client) * 1000000 / rate;
    }
    const uint64_t latency = (uint64_t)nframes * 1000000 / rate;

    /* in: every input port's events, and the transport's */
    self->cycleCount = 0;
    for (int p = 0; p < boardPorts; p++) {
        void *buffer = jack_port_get_buffer(self->inPorts[p], nframes);
        if (p == 2 && !self->options.ctrlIn) {
            continue;
        }
        const uint32_t count = jack_midi_get_event_count(buffer);
        for (uint32_t i = 0; i < count; i++) {
            jack_midi_event_t event;
            if (jack_midi_event_get(&event, buffer, i) == 0 && event.size > 0) {
                self->addEvent(cycleStart + latency + (uint64_t)event.time * 1000000 / rate,
                               (uint8_t)p, event.buffer, (uint32_t)event.size);
            }
        }
    }
    if (self->options.transport && transportOwner.load(std::memory_order_acquire) == self
        && !followerBusy.exchange(true, std::memory_order_acquire)) {
        followTransport(self, nframes, rate, cycleStart, latency);
        followerBusy.store(false, std::memory_order_release);
    }
    if (self->cycleCount) {
        std::stable_sort(self->cycleEvents, self->cycleEvents + self->cycleCount,
                         [](const CycleEvent &a, const CycleEvent &b) {
                             return a.timeUs < b.timeUs;
                         });
        for (size_t i = 0; i < self->cycleCount; i++) {
            const CycleEvent &e = self->cycleEvents[i];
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
     * messages at theirs, the two merged in time order */
    for (int p = 0; p <= outPorts; p++) {
        jack_port_t *port = p < outPorts ? self->outPortsOf[p] : self->mergedOut;
        void *buffer = jack_port_get_buffer(port, nframes);
        jack_midi_clear_buffer(buffer);
        Ring *rings[2] = { self->outRings[p], self->timedRings[p] };
        jack_nframes_t last = 0;
        int written = 0;
        RecordHeader header;
        for (;;) {
            /* the earlier of the two rings' next ones */
            RecordHeader heads[2];
            const bool have[2] = { rings[0]->peek(heads[0]), rings[1] && rings[1]->peek(heads[1]) };
            if (!have[0] && !have[1]) {
                break;
            }
            const int which =
                !have[0] ? 1 : !have[1] ? 0 : (heads[1].timeUs < heads[0].timeUs ? 1 : 0);
            Ring &ring = *rings[which];
            header = heads[which];
            int64_t frame = ((int64_t)(header.timeUs + latency) - (int64_t)cycleStart)
                            * (int64_t)rate / 1000000;
            if (frame >= (int64_t)nframes) {
                break; /* next cycle's (the other ring's next is later still) */
            }
            jack_nframes_t offset = frame < (int64_t)last ? last : (jack_nframes_t)frame;
            jack_midi_data_t *room = jack_midi_event_reserve(buffer, offset, header.length);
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
    }
    return 0;
}

void onShutdown(void *arg)
{
    ((JackMidiClient::Impl *)arg)->shutDown = true;
}

int onXrun(void *arg)
{
    ((JackMidiClient::Impl *)arg)->xruns++;
    return 0;
}

void deliverThread(JackMidiClient::Impl *self)
{
    /* JACK's own process threads are libjack's (pipewire names them) */
    pthread_setname_np(pthread_self(), "anton-jackin");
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
                                           "jack")) {
                    self->droppedIn++;
                }
            } else {
                midiFromOutside(port, bytes.data(), bytes.size(), "jack");
            }
        }
    }
}

} // namespace

void JackMidiClient::Impl::addOwn(uint64_t timeUs, uint8_t tag, uint8_t b0, int b1, int b2)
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

void JackMidiClient::Impl::freeRings(void)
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
}

JackMidiClient::JackMidiClient() : impl(new Impl)
{
}

JackMidiClient::~JackMidiClient()
{
    stop();
    delete impl;
}

bool JackMidiClient::start(const JackMidiOptions &requested)
{
    /* the rings and JACK's own are the host's, not the firmware's heap */
    HostHeapUncounted host;
    Impl *self = impl;
    if (self->client) {
        hostLogf("host: JACK: the client \"%s\" runs already", self->clientName.c_str());
        return false;
    }
    self->options = requested;
    /* a client started again after a stop (the library's sources) */
    self->stopping = false;
    self->shutDown = false;
    self->reported = false;
    for (auto *counter : { &self->eventsIn, &self->eventsOut, &self->droppedIn,
                           &self->droppedOut, &self->cycles, &self->xruns }) {
        *counter = 0;
    }
    jack_status_t status;
    self->client = jack_client_open(self->options.clientName.c_str(),
                                    (jack_options_t)(JackNoStartServer | JackUseExactName),
                                    &status);
    if (!self->client) {
        if (status & JackNameNotUnique) {
            hostLogf("host: JACK client name \"%s\" is taken", self->options.clientName.c_str());
        } else {
            hostLogf("host: no JACK server (status 0x%x)", (unsigned)status);
        }
        return false;
    }
    self->clientName = jack_get_client_name(self->client);

    self->inRing = new Ring(1 << 20);
    for (int p = 0; p <= outPorts; p++) {
        /* CTRL carries the SysEx API's replies: room for a large one */
        self->outRings[p] = new Ring(p == 2 ? (1 << 20) : (1 << 16));
        self->timedRings[p] = new Ring(1 << 14);
    }
    sem_init(&self->inReady, 0, 0);

    /* the order is the contract: the first output and the first input are
     * what zynthian's autoconnect connects */
    self->mergedOut =
        jack_port_register(self->client, "midi_out", JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput, 0);
    for (int p = 0; p < boardPorts; p++) {
        std::string in = std::string(portStems[p]) + " in";
        self->inPorts[p] =
            jack_port_register(self->client, in.c_str(), JACK_DEFAULT_MIDI_TYPE, JackPortIsInput, 0);
        self->outPortsOf[p] = jack_port_register(self->client, outNames[p],
                                                 JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput, 0);
    }
    /* after M3's ports, so their order stays: the USB HOST ports, named by
     * the port map's ids */
    for (int p = boardPorts; p < outPorts; p++) {
        self->outPortsOf[p] = jack_port_register(self->client, outNames[p],
                                                 JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput, 0);
    }
    bool ok = self->mergedOut != nullptr;
    for (int p = 0; p < boardPorts; p++) {
        ok = ok && self->inPorts[p];
    }
    for (int p = 0; p < outPorts; p++) {
        ok = ok && self->outPortsOf[p];
    }
    if (ok) {
        /* M3's outputs also answer to the port map's technical names
         * (CLIENT:usbdev1 ...), as aliases, where the server keeps them
         * (jackd2 finds a port by an alias; pipewire-jack 1.6 keeps none).
         * A server that refuses them changes nothing */
        for (int p = 0; p < boardPorts; p++) {
            const std::string alias = self->clientName + ":" + outIds[p];
            jack_port_set_alias(self->outPortsOf[p], alias.c_str());
        }
    }
    if (!ok) {
        hostLogf("host: JACK: cannot register the ports");
        jack_client_close(self->client);
        self->client = nullptr;
        self->freeRings();
        sem_destroy(&self->inReady);
        return false;
    }
    jack_set_process_callback(self->client, process, self);
    jack_on_shutdown(self->client, onShutdown, self);
    jack_set_xrun_callback(self->client, onXrun, self);
    self->deliverer = std::thread(deliverThread, self);
    {
        std::lock_guard<std::mutex> guard(registryLock);
        registry.push_back(self);
    }
    /* the transport's follower: this client's, if none has it */
    bool owner = false;
    if (self->options.transport) {
        transportClockPort = self->options.clockPort;
        Impl *none = nullptr;
        owner = transportOwner.compare_exchange_strong(none, self);
    }
    if (jack_activate(self->client) != 0) {
        hostLogf("host: JACK: cannot activate the client");
        if (owner) {
            transportOwner = nullptr;
            followerFresh = true;
        }
        {
            std::lock_guard<std::mutex> guard(registryLock);
            registry.erase(std::remove(registry.begin(), registry.end(), self), registry.end());
        }
        jack_client_close(self->client);
        self->client = nullptr;
        self->stopping = true;
        self->deliverer.join();
        self->freeRings();
        sem_destroy(&self->inReady);
        return false;
    }
    hostLogf("host: JACK client \"%s\" (%u Hz, %u frames): midi_out (%s), %s in/out, %s in/out, "
             "%s in/out, %s in/out, %s in/out, usbhost1, usbhost2; transport %s%s",
             self->clientName.c_str(), jack_get_sample_rate(self->client),
             jack_get_buffer_size(self->client),
             self->options.mainOut < 0 ? "merged" : portStems[self->options.mainOut], portStems[0],
             portStems[1], portStems[2], portStems[3], portStems[4],
             self->options.transport ? "followed" : "ignored",
             owner ? " (this client runs the follower)" : "");
    return true;
}

void JackMidiClient::stop(void)
{
    Impl *self = impl;
    if (!self->client) {
        return;
    }
    HostHeapUncounted host;
    /* no process cycle after this one */
    jack_deactivate(self->client);
    {
        std::lock_guard<std::mutex> guard(registryLock);
        registry.erase(std::remove(registry.begin(), registry.end(), self), registry.end());
        if (transportOwner.load() == self) {
            /* the follower to another client that follows, its state with
             * it; none: the next one starts afresh */
            Impl *next = nullptr;
            for (Impl *other : registry) {
                if (other->options.transport && other->client) {
                    next = other;
                    break;
                }
            }
            if (!next) {
                followerFresh = true;
                transportRolling = false;
                transportBpm = 0;
            }
            transportOwner = next;
            if (next) {
                hostLogf("host: JACK: the transport follower moves to \"%s\"",
                         next->clientName.c_str());
            }
        }
    }
    jack_client_close(self->client);
    self->client = nullptr;
    self->stopping = true;
    sem_post(&self->inReady);
    if (self->deliverer.joinable()) {
        self->deliverer.join();
    }
    sem_destroy(&self->inReady);
    self->freeRings();
    self->clientName.clear();
}

void JackMidiClient::send(int port, const uint8_t *message, size_t length)
{
    /* midi_out: one port's, or the music's merged (not the SysEx API, not
     * the USB HOST ports) */
    const bool main = impl->options.mainOut < 0 ? (port != 2 && port < boardPorts)
                                                : port == impl->options.mainOut;
    sendRouted(port, message, length, true, main);
}

void JackMidiClient::sendAt(int port, const uint8_t *message, size_t length,
                            uint64_t monotonicUs)
{
    const bool main = impl->options.mainOut < 0 ? (port != 2 && port < boardPorts)
                                                : port == impl->options.mainOut;
    sendRouted(port, message, length, true, main, monotonicUs);
}

void JackMidiClient::sendRouted(int port, const uint8_t *message, size_t length, bool own,
                                bool chain, uint64_t monotonicUs)
{
    Impl *self = impl;
    if (!self->client || port < 0 || port >= outPorts || length == 0 || length > 0xFFFFFF) {
        return;
    }
    if (monotonicUs != 0) {
        /* stamped: the timed rings, at its frame */
        RecordHeader header = {};
        header.timeUs = monotonicUs;
        header.length = (uint32_t)length;
        header.port = (uint8_t)port;
        if (own && !self->timedRings[port]->write(header, message)) {
            self->droppedOut++;
        }
        if (chain && !self->timedRings[outPorts]->write(header, message)) {
            self->droppedOut++;
        }
        return;
    }
    RecordHeader header = {};
    header.timeUs = monotonicMicros();
    header.length = (uint32_t)length;
    header.port = (uint8_t)port;
    if (own && !self->outRings[port]->write(header, message)) {
        self->droppedOut++;
    }
    if (chain && !self->outRings[outPorts]->write(header, message)) {
        self->droppedOut++;
    }
}

const char *jackMidiOutputName(int port)
{
    return port >= 0 && port < outPorts ? outNames[port] : "";
}

bool JackMidiClient::running(void) const
{
    return impl->client != nullptr;
}

std::string JackMidiClient::name(void) const
{
    return impl->clientName;
}

const JackMidiOptions &JackMidiClient::options(void) const
{
    return impl->options;
}

JackMidiStats JackMidiClient::stats(void) const
{
    JackMidiStats stats;
    stats.running = impl->client != nullptr;
    stats.shutDown = impl->shutDown;
    stats.xruns = impl->xruns;
    stats.cycles = impl->cycles;
    stats.eventsIn = impl->eventsIn;
    stats.eventsOut = impl->eventsOut;
    stats.droppedIn = impl->droppedIn;
    stats.droppedOut = impl->droppedOut;
    stats.pulses = pulses;
    stats.bpm = impl->options.transport ? transportBpm.load() : 0.0f;
    stats.rolling = impl->options.transport && transportRolling;
    return stats;
}

std::string JackMidiClient::describe(void) const
{
    Impl *self = impl;
    if (!self->client) {
        return "jack: not running (--midi jack)";
    }
    char text[512];
    snprintf(text, sizeof text,
             "jack client %s rate %u period %u transport %s %s bpm %.3f quarter %.4f bar %d "
             "beat %d tick %d pulses %llu cycles %llu in %llu out %llu dropped-in %llu "
             "dropped-out %llu%s",
             self->clientName.c_str(), jack_get_sample_rate(self->client),
             jack_get_buffer_size(self->client), self->options.transport ? "followed" : "ignored",
             transportRolling ? "rolling" : "stopped", (double)transportBpm.load(),
             transportQuarter.load(), transportBar.load(), transportBeat.load(),
             transportTick.load(), (unsigned long long)pulses.load(),
             (unsigned long long)self->cycles.load(), (unsigned long long)self->eventsIn.load(),
             (unsigned long long)self->eventsOut.load(),
             (unsigned long long)self->droppedIn.load(),
             (unsigned long long)self->droppedOut.load(), self->shutDown ? " shut-down" : "");
    return text;
}

/* --- the follower's side for the firmware thread --- */

void jackMidiPoll(void)
{
    JackMidiClient::Impl *owner = nullptr;
    std::vector<JackMidiClient::Impl *> down;
    {
        std::lock_guard<std::mutex> guard(registryLock);
        if (registry.empty() && applied < 0) {
            return;
        }
        owner = transportOwner.load();
        for (JackMidiClient::Impl *client : registry) {
            if (client->shutDown && !client->reported) {
                client->reported = true;
                down.push_back(client);
            }
        }
    }
    const float bpm = owner ? transportBpm.load() : 0.0f;
    if (bpm != applied) {
        applied = bpm;
        hostSetTransportClock(bpm, transportClockPort);
    }
    for (size_t i = 0; i < down.size(); i++) {
        hostLogHost("host: the JACK server shut a client down: no JACK MIDI from it from now on");
    }
}

void jackTransportJoin(int tag)
{
    if (tag < 1 || tag > 72) {
        return;
    }
    joinWords[(tag - 1) / 64].fetch_or(1ull << ((tag - 1) % 64), std::memory_order_acq_rel);
}

JackTransportStats jackTransportStats(void)
{
    JackTransportStats stats;
    {
        std::lock_guard<std::mutex> guard(registryLock);
        JackMidiClient::Impl *owner = transportOwner.load();
        stats.following = owner != nullptr;
        if (owner) {
            stats.client = owner->clientName;
        }
    }
    stats.rolling = stats.following && transportRolling;
    stats.bpm = stats.following ? transportBpm.load() : 0.0f;
    stats.quarter = transportQuarter;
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

/* --- the standalone's one client --- */

namespace
{
JackMidiClient &standalone(void)
{
    /* kept to the end of the process: its threads must not outlive it */
    static JackMidiClient *client = new JackMidiClient;
    return *client;
}
} // namespace

bool jackMidiStart(const JackMidiOptions &options)
{
    return standalone().start(options);
}

void jackMidiSend(int port, const uint8_t *message, size_t length)
{
    standalone().send(port, message, length);
}

void jackMidiSendAt(int port, const uint8_t *message, size_t length, uint64_t monotonicUs)
{
    standalone().sendAt(port, message, length, monotonicUs);
}

std::string jackMidiClientName(void)
{
    return standalone().name();
}

std::string jackMidiDescribe(void)
{
    return standalone().describe();
}

void jackMidiStop(void)
{
    standalone().stop();
}

JackMidiStats jackMidiStats(void)
{
    return standalone().stats();
}

bool jackMidiFramesAt(const uint64_t *monotonicUs, uint32_t *frames, size_t count)
{
    std::lock_guard<std::mutex> guard(registryLock);
    for (JackMidiClient::Impl *self : registry) {
        if (!self->client || self->shutDown) {
            continue;
        }
        /* jack_get_time is CLOCK_MONOTONIC with pipewire-jack but
         * CLOCK_MONOTONIC_RAW with jackd2 (apart by NTP's slewing since the
         * boot, a second in a VM): the offset, as process() takes it */
        const int64_t offset = (int64_t)monotonicMicros() - (int64_t)jack_get_time();
        for (size_t i = 0; i < count; i++) {
            frames[i] = jack_time_to_frames(self->client,
                                            (jack_time_t)((int64_t)monotonicUs[i] - offset));
        }
        return true;
    }
    return false;
}
