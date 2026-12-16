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
#include "hosttransport.h"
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
    double beats;     /* out, timed, gen not 0: its beat on the host's transport */
    uint32_t length;  /* bytes after the header */
    uint32_t gen;     /* out, timed: the transport's generation it was made in (0: none) */
    uint8_t port;     /* board port; in: | 0x80 for the transport's own */
    uint8_t tag;      /* in, the transport's own: its context, 0 all, 0xFF the clock */
    uint8_t noteOn;   /* out: a note on (dropped when made for a position left) */
    uint8_t pad[5];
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
    std::atomic<uint32_t> periodUs{ 0 };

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

/* the follower's state: the owner's process thread's (followerBusy); the
 * position it follows is the process's (hosttransport.h) */
struct TransportFollower {
    int64_t nextPulse = 0;  /* the next pulse to send, in 1/24 quarter notes */
    bool interpolating = false;
    /* joins waiting for the next bar */
    uint64_t pendingJoins[2] = { 0, 0 };
} follower;

/* the transport for the shared position (hostTransportCycle), from the
 * client's process thread */
HostTransportInput queryTransport(void *arg)
{
    JackMidiClient::Impl *self = (JackMidiClient::Impl *)arg;
    jack_position_t position;
    const jack_transport_state_t state = jack_transport_query(self->client, &position);
    HostTransportInput in;
    in.rolling = state == JackTransportRolling;
    in.starting = state == JackTransportStarting;
    in.frame = position.frame;
    in.bbt = (position.valid & JackPositionBBT) != 0;
    if (in.bbt) {
        in.bar = position.bar;
        in.beat = position.beat;
        in.tick = position.tick;
        in.ticksPerBeat = position.ticks_per_beat;
        in.beatsPerBar = position.beats_per_bar;
        in.beatType = position.beat_type;
        in.bpm = position.beats_per_minute;
        transportBar = position.bar;
        transportBeat = position.beat;
        transportTick = position.tick;
    }
    in.bbtOffsetValid = (position.valid & JackBBTFrameOffset) != 0;
    in.bbtOffset = in.bbtOffsetValid ? position.bbt_offset : 0;
    return in;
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
                     uint64_t cycleStart, uint64_t latency, const HostTransportPosition &position)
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
        currentFrames = jack_last_frame_time(self->client);
    }
    const uint64_t latency = (uint64_t)nframes * 1000000 / rate;
    self->periodUs.store((uint32_t)latency, std::memory_order_relaxed);

    /* the transport's position for this cycle: the process's one (the
     * first client in the cycle that follows the transport computes it) */
    HostCycle cycle;
    cycle.frameTime = currentFrames;
    cycle.nframes = nframes;
    cycle.rate = rate;
    /* the time the output below puts at frame 0 */
    cycle.usAt0 = cycleStart - latency;
    cycle.clockPort = transportClockPort.load(std::memory_order_relaxed);
    HostTransportPosition position;
    const bool havePosition =
        hostTransportCycle(cycle, self->options.transport, queryTransport, self, position);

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
    if (self->options.transport && havePosition
        && transportOwner.load(std::memory_order_acquire) == self
        && !followerBusy.exchange(true, std::memory_order_acquire)) {
        followTransport(self, nframes, rate, cycleStart, latency, position);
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
     * messages at theirs (a pattern's note on the transport where this
     * cycle's transport reaches its beat), the two merged in time order */
    for (int p = 0; p <= outPorts; p++) {
        jack_port_t *port = p < outPorts ? self->outPortsOf[p] : self->mergedOut;
        void *buffer = jack_port_get_buffer(port, nframes);
        jack_midi_clear_buffer(buffer);
        Ring *rings[2] = { self->outRings[p], self->timedRings[p] };
        jack_nframes_t last = 0;
        int written = 0;
        RecordHeader header;
        /* a ring's next one and its frame (INT64_MAX: a later cycle's) */
        auto next = [&](Ring *ring, RecordHeader &head, int64_t &frame) {
            while (ring && ring->peek(head)) {
                if (head.gen != 0 && havePosition) {
                    const int64_t at = hostTransportPlace(position, head.beats, head.gen,
                                                          head.noteOn != 0);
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
        for (;;) {
            /* the earlier of the two rings' next ones */
            RecordHeader heads[2];
            int64_t frames[2] = { 0, 0 };
            const bool have[2] = { next(rings[0], heads[0], frames[0]),
                                   next(rings[1], heads[1], frames[1]) };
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
                                           "jack", header.timeUs)) {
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
            hostTransportReset();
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
                hostTransportReset();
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
                            uint64_t monotonicUs, double beats, uint32_t gen)
{
    const bool main = impl->options.mainOut < 0 ? (port != 2 && port < boardPorts)
                                                : port == impl->options.mainOut;
    sendRouted(port, message, length, true, main, monotonicUs, beats, gen);
}

void JackMidiClient::sendRouted(int port, const uint8_t *message, size_t length, bool own,
                                bool chain, uint64_t monotonicUs, double beats, uint32_t gen)
{
    Impl *self = impl;
    if (!self->client || port < 0 || port >= outPorts || length == 0 || length > 0xFFFFFF) {
        return;
    }
    if (monotonicUs != 0) {
        /* stamped: the timed rings, at its frame */
        RecordHeader header = {};
        header.timeUs = monotonicUs;
        header.beats = beats;
        header.gen = gen;
        header.length = (uint32_t)length;
        header.port = (uint8_t)port;
        header.noteOn = length == 3 && (message[0] & 0xF0) == 0x90 && message[2] > 0;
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

uint32_t JackMidiClient::periodUs(void) const
{
    return impl->client ? impl->periodUs.load(std::memory_order_relaxed) : 0;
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

void jackMidiSendAt(int port, const uint8_t *message, size_t length, uint64_t monotonicUs,
                    double beats, uint32_t gen)
{
    standalone().sendAt(port, message, length, monotonicUs, beats, gen);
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

uint32_t jackMidiPeriodUs(void)
{
    return standalone().periodUs();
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
