/*
 * jackmidi.cpp - the JACK MIDI client (see jackmidi.h).
 *
 * Three threads meet here:
 *   - JACK's process thread (real time): reads the input ports and the
 *     transport, writes the output ports. It takes no lock and allocates
 *     nothing.
 *   - the firmware thread: what the firmware sends (jackMidiSend, from the
 *     MIDI sink) and the tempo into the firmware (jackMidiPoll).
 *   - the delivery thread: hands what came in (and the transport's clock)
 *     to the board's ports, each at its time.
 * Between them single-producer single-consumer rings of records (Ring
 * below, std::atomic indices): one from the process thread to the delivery
 * thread, one per output port from the firmware thread to the process
 * thread. A semaphore wakes the delivery thread (sem_post is safe in real
 * time).
 *
 * The transport (--transport jack): each cycle the process thread reads
 * jack_transport_query(). Its position in quarter notes comes from the BBT
 * fields when the timebase master gives them (zynseq does: bar, beat, tick,
 * ticks_per_beat, beats_per_bar, beats_per_minute; beat_type when it is a
 * power of two, else a beat is a quarter note), else from the frame and
 * the last tempo (120 BPM before any). The clock it feeds:
 *   - stopped -> rolling: Start (FA) when the transport starts at frame 0 or
 *     on the first beat of a bar, otherwise Song Position (F2, the next
 *     sixteenth) and Continue (FB);
 *   - rolling: a Clock (F8) at every 1/24 quarter note of the position, at
 *     its frame: phase-locked to the bar, at the transport's tempo;
 *   - a jump while rolling (a relocation, more than a pulse off): Stop, Song
 *     Position, Continue;
 *   - rolling -> stopped: Stop (FC).
 * The tempo (beats_per_minute while BBT is valid, 0 otherwise) goes to the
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
    uint8_t pad[3];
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

    size_t capacity(void) const
    {
        return (buffer.size());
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

/* --- the client --- */

const int boardPorts = hostMidiPorts; /* 0-4 */
const char *const portStems[boardPorts] = { "Port 1", "Port 2", "CTRL", "MIDI 1", "MIDI 2" };

jack_client_t *client = nullptr;
JackMidiOptions options;
std::string clientName;
jack_port_t *mergedOut = nullptr;
jack_port_t *inPorts[boardPorts] = {};
jack_port_t *outPorts[boardPorts] = {};

Ring *inRing = nullptr;                 /* process thread -> delivery thread */
Ring *outRings[boardPorts + 1] = {};    /* firmware thread -> process thread; [5] merged */
sem_t inReady;
std::atomic<bool> stopping{ false };
std::atomic<bool> shutDown{ false };

/* statistics, for "jack" */
std::atomic<uint64_t> eventsIn{ 0 };
std::atomic<uint64_t> eventsOut{ 0 };
std::atomic<uint64_t> droppedIn{ 0 };
std::atomic<uint64_t> droppedOut{ 0 };
std::atomic<uint64_t> pulses{ 0 };
std::atomic<uint64_t> cycles{ 0 };
std::atomic<uint64_t> xruns{ 0 };
/* the firmware thread's: the tempo it was given last, the shutdown told */
float applied = -1;
bool reported = false;
/* the delivery thread, joined at the stop */
std::thread deliverer;

/* the transport, as the process thread last saw it */
std::atomic<float> transportBpm{ 0 };   /* 0: no BBT */
std::atomic<bool> transportRolling{ false };
std::atomic<double> transportQuarter{ 0 };
std::atomic<int> transportBar{ 0 };
std::atomic<int> transportBeat{ 0 };
std::atomic<int> transportTick{ 0 };

/* the process thread's own */
struct TransportFollower {
    bool wasRolling = false;
    double lastEnd = 0;     /* quarter notes at the end of the last cycle */
    int64_t nextPulse = 0;  /* the next pulse to send, in 1/24 quarter notes */
    double fallbackBpm = 120;
} follower;

/* the events of one cycle, sorted by time before they go into the ring */
struct CycleEvent {
    uint64_t timeUs;
    uint8_t port;
    const uint8_t *data;
    uint32_t length;
    uint8_t own[3];
};
const size_t maxCycleEvents = 1024;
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
    e.data = data;
    e.length = length;
}

/* a message of the transport's own (1-3 bytes) */
void addOwn(uint64_t timeUs, uint8_t b0, int b1 = -1, int b2 = -1)
{
    if (cycleCount >= maxCycleEvents) {
        droppedIn++;
        return;
    }
    CycleEvent &e = cycleEvents[cycleCount++];
    e.timeUs = timeUs;
    e.port = (uint8_t)(options.clockPort | 0x80);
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

bool isPowerOfTwoBeat(float beatType)
{
    return beatType == 1 || beatType == 2 || beatType == 4 || beatType == 8 || beatType == 16
           || beatType == 32;
}

void songPosition(uint64_t timeUs, int64_t sixteenths)
{
    if (sixteenths < 0) {
        sixteenths = 0;
    }
    if (sixteenths > 16383) {
        sixteenths = 16383;
    }
    addOwn(timeUs, 0xF2, (int)(sixteenths & 0x7F), (int)((sixteenths >> 7) & 0x7F));
}

void followTransport(jack_nframes_t nframes, jack_nframes_t rate, uint64_t cycleStart,
                     uint64_t latency)
{
    jack_position_t position;
    const jack_transport_state_t state = jack_transport_query(client, &position);
    const bool rolling = state == JackTransportRolling;
    const bool bbt = (position.valid & JackPositionBBT) && position.beats_per_minute > 0
                     && position.ticks_per_beat > 0 && position.beats_per_bar > 0;

    double quarterPerBeat = 1;
    double bpm = follower.fallbackBpm;
    double start;
    if (bbt) {
        if (isPowerOfTwoBeat(position.beat_type)) {
            quarterPerBeat = 4.0 / position.beat_type;
        }
        bpm = position.beats_per_minute;
        follower.fallbackBpm = bpm;
        start = ((position.bar - 1) * (double)position.beats_per_bar + (position.beat - 1)
                 + position.tick / position.ticks_per_beat)
                * quarterPerBeat;
        transportBar = position.bar;
        transportBeat = position.beat;
        transportTick = position.tick;
    } else {
        start = position.frame / (double)rate * bpm / 60.0;
    }
    const double perFrame = bpm / 60.0 / rate * quarterPerBeat; /* quarter notes */
    const double end = start + nframes * perFrame;
    transportBpm = bbt ? (float)position.beats_per_minute : 0.0f;
    transportRolling = rolling;
    transportQuarter = start;

    const uint64_t at = cycleStart + latency; /* frame 0 of this cycle, delivered */
    if (rolling && !follower.wasRolling) {
        const bool fromTheTop =
            position.frame == 0 || start < 1e-9
            || (bbt && position.beat == 1 && position.tick * 48.0 < position.ticks_per_beat);
        if (fromTheTop) {
            /* the next pulse on the grid: the start of the bar */
            int64_t first = (int64_t)ceil(start * 24 - 1e-6);
            addOwn(at, 0xFA);
            follower.nextPulse = first;
        } else {
            int64_t sixteenth = (int64_t)ceil(start * 4 - 1e-6);
            songPosition(at, sixteenth);
            addOwn(at, 0xFB);
            follower.nextPulse = sixteenth * 6;
        }
    } else if (!rolling && follower.wasRolling) {
        addOwn(at, 0xFC);
    } else if (rolling && fabs(start - follower.lastEnd) > 2.0 / 24 + nframes * perFrame) {
        /* relocated while rolling (a cycle that repeats or skips a period's
         * position, as at the start of a roll, is not one: the pulses
         * already sent are not sent again, the ones missed go out late) */
        int64_t sixteenth = (int64_t)ceil(start * 4 - 1e-6);
        addOwn(at, 0xFC);
        songPosition(at, sixteenth);
        addOwn(at, 0xFB);
        follower.nextPulse = sixteenth * 6;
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
            addOwn(at + (uint64_t)(frame * 1e6 / rate), 0xF8);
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

int process(jack_nframes_t nframes, void *)
{
    cycles++;
    const jack_nframes_t rate = jack_get_sample_rate(client);
    /* when this cycle began, on CLOCK_MONOTONIC */
    jack_nframes_t currentFrames;
    jack_time_t currentUsecs, nextUsecs;
    float periodUsecs;
    uint64_t cycleStart;
    const uint64_t now = monotonicMicros();
    if (jack_get_cycle_times(client, &currentFrames, &currentUsecs, &nextUsecs, &periodUsecs)
        == 0) {
        const int64_t offset = (int64_t)now - (int64_t)jack_get_time();
        cycleStart = (uint64_t)((int64_t)currentUsecs + offset);
    } else {
        cycleStart = now - (uint64_t)jack_frames_since_cycle_start(client) * 1000000 / rate;
    }
    const uint64_t latency = (uint64_t)nframes * 1000000 / rate;

    /* in: every input port's events, and the transport's */
    cycleCount = 0;
    for (int p = 0; p < boardPorts; p++) {
        void *buffer = jack_port_get_buffer(inPorts[p], nframes);
        const uint32_t count = jack_midi_get_event_count(buffer);
        for (uint32_t i = 0; i < count; i++) {
            jack_midi_event_t event;
            if (jack_midi_event_get(&event, buffer, i) == 0 && event.size > 0) {
                addEvent(cycleStart + latency + (uint64_t)event.time * 1000000 / rate,
                         (uint8_t)p, event.buffer, (uint32_t)event.size);
            }
        }
    }
    if (options.transport) {
        followTransport(nframes, rate, cycleStart, latency);
    }
    if (cycleCount) {
        std::stable_sort(cycleEvents, cycleEvents + cycleCount,
                         [](const CycleEvent &a, const CycleEvent &b) {
                             return a.timeUs < b.timeUs;
                         });
        for (size_t i = 0; i < cycleCount; i++) {
            const CycleEvent &e = cycleEvents[i];
            RecordHeader header = {};
            header.timeUs = e.timeUs;
            header.length = e.length;
            header.port = e.port;
            if (inRing->write(header, e.data ? e.data : e.own)) {
                eventsIn++;
            } else {
                droppedIn++;
            }
        }
        sem_post(&inReady);
    }

    /* out: what the firmware sent, a period later at its frame */
    for (int p = 0; p <= boardPorts; p++) {
        jack_port_t *port = p < boardPorts ? outPorts[p] : mergedOut;
        void *buffer = jack_port_get_buffer(port, nframes);
        jack_midi_clear_buffer(buffer);
        Ring &ring = *outRings[p];
        jack_nframes_t last = 0;
        int written = 0;
        RecordHeader header;
        while (ring.peek(header)) {
            int64_t frame = ((int64_t)(header.timeUs + latency) - (int64_t)cycleStart)
                            * (int64_t)rate / 1000000;
            if (frame >= (int64_t)nframes) {
                break; /* next cycle's */
            }
            jack_nframes_t offset = frame < (int64_t)last ? last : (jack_nframes_t)frame;
            jack_midi_data_t *room = jack_midi_event_reserve(buffer, offset, header.length);
            if (!room) {
                if (written == 0) {
                    /* never fits: dropped */
                    ring.pop(header);
                    droppedOut++;
                    continue;
                }
                break; /* the rest next cycle */
            }
            ring.data(header, room);
            ring.pop(header);
            last = offset;
            written++;
            eventsOut++;
        }
    }
    return 0;
}

void onShutdown(void *)
{
    shutDown = true;
}

int onXrun(void *)
{
    xruns++;
    return 0;
}

void deliverThread(void)
{
    std::vector<uint8_t> bytes;
    while (!stopping) {
        timespec wait;
        clock_gettime(CLOCK_REALTIME, &wait);
        wait.tv_nsec += 100 * 1000000;
        if (wait.tv_nsec >= 1000000000) {
            wait.tv_sec++;
            wait.tv_nsec -= 1000000000;
        }
        if (sem_timedwait(&inReady, &wait) != 0 && errno != ETIMEDOUT && errno != EINTR) {
            continue;
        }
        RecordHeader header;
        while (inRing->peek(header)) {
            const uint64_t now = monotonicMicros();
            if (header.timeUs > now + 50) {
                timespec due;
                due.tv_sec = (time_t)(header.timeUs / 1000000);
                due.tv_nsec = (long)(header.timeUs % 1000000) * 1000;
                clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &due, nullptr);
            }
            bytes.resize(header.length);
            inRing->data(header, bytes.data());
            inRing->pop(header);
            if (header.port & 0x80) {
                midiFromTransport(header.port & 0x7F, bytes.data(), bytes.size());
            } else {
                midiFromOutside(header.port, bytes.data(), bytes.size(), "jack");
            }
        }
    }
}

void freeRings(void)
{
    delete inRing;
    inRing = nullptr;
    for (auto &ring : outRings) {
        delete ring;
        ring = nullptr;
    }
}

} // namespace

bool jackMidiStart(const JackMidiOptions &requested)
{
    /* the rings and JACK's own are the host's, not the firmware's heap */
    HostHeapUncounted host;
    if (client) {
        hostLogf("host: JACK: a client runs already (\"%s\")", clientName.c_str());
        return false;
    }
    options = requested;
    /* a client started again after a stop (the library's sources) */
    stopping = false;
    shutDown = false;
    applied = -1;
    reported = false;
    follower = TransportFollower();
    transportBpm = 0;
    transportRolling = false;
    for (auto *counter : { &eventsIn, &eventsOut, &droppedIn, &droppedOut, &pulses, &cycles, &xruns }) {
        *counter = 0;
    }
    jack_status_t status;
    client = jack_client_open(options.clientName.c_str(),
                              (jack_options_t)(JackNoStartServer | JackUseExactName), &status);
    if (!client) {
        if (status & JackNameNotUnique) {
            hostLogf("host: JACK client name \"%s\" is taken", options.clientName.c_str());
        } else {
            hostLogf("host: no JACK server (status 0x%x)", (unsigned)status);
        }
        return false;
    }
    clientName = jack_get_client_name(client);

    inRing = new Ring(1 << 20);
    for (int p = 0; p <= boardPorts; p++) {
        /* CTRL carries the SysEx API's replies: room for a large one */
        outRings[p] = new Ring(p == 2 ? (1 << 20) : (1 << 16));
    }
    sem_init(&inReady, 0, 0);

    /* the order is the contract: the first output and the first input are
     * what zynthian's autoconnect connects */
    mergedOut = jack_port_register(client, "midi_out", JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput, 0);
    for (int p = 0; p < boardPorts; p++) {
        std::string in = std::string(portStems[p]) + " in";
        std::string out = std::string(portStems[p]) + " out";
        inPorts[p] = jack_port_register(client, in.c_str(), JACK_DEFAULT_MIDI_TYPE, JackPortIsInput, 0);
        outPorts[p] = jack_port_register(client, out.c_str(), JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput, 0);
    }
    bool ok = mergedOut != nullptr;
    for (int p = 0; p < boardPorts; p++) {
        ok = ok && inPorts[p] && outPorts[p];
    }
    if (!ok) {
        hostLogf("host: JACK: cannot register the ports");
        jack_client_close(client);
        client = nullptr;
        freeRings();
        return false;
    }
    jack_set_process_callback(client, process, nullptr);
    jack_on_shutdown(client, onShutdown, nullptr);
    jack_set_xrun_callback(client, onXrun, nullptr);
    deliverer = std::thread(deliverThread);
    if (jack_activate(client) != 0) {
        hostLogf("host: JACK: cannot activate the client");
        jack_client_close(client);
        client = nullptr;
        stopping = true;
        deliverer.join();
        freeRings();
        return false;
    }
    hostLogf("host: JACK client \"%s\" (%u Hz, %u frames): midi_out (%s), %s in/out, %s in/out, "
                    "%s in/out, %s in/out, %s in/out; transport %s",
            clientName.c_str(), jack_get_sample_rate(client), jack_get_buffer_size(client),
            options.mainOut < 0 ? "merged" : portStems[options.mainOut], portStems[0], portStems[1], portStems[2], portStems[3], portStems[4],
            options.transport ? "followed" : "ignored");
    return true;
}

void jackMidiSend(int port, const uint8_t *message, size_t length)
{
    if (!client || port < 0 || port >= boardPorts || length == 0 || length > 0xFFFFFF) {
        return;
    }
    RecordHeader header = {};
    header.timeUs = monotonicMicros();
    header.length = (uint32_t)length;
    header.port = (uint8_t)port;
    if (!outRings[port]->write(header, message)) {
        droppedOut++;
    }
    /* midi_out: one port's, or the music's merged (not the SysEx API) */
    const bool main = options.mainOut < 0 ? port != 2 : port == options.mainOut;
    if (main && !outRings[boardPorts]->write(header, message)) {
        droppedOut++;
    }
}

void jackMidiPoll(void)
{
    if (!client) {
        return;
    }
    const float bpm = options.transport ? transportBpm.load() : 0.0f;
    if (bpm != applied) {
        applied = bpm;
        hostSetTransportClock(bpm, options.clockPort);
    }
    if (shutDown && !reported) {
        reported = true;
        hostLogHost("host: the JACK server shut the client down: no JACK MIDI from now on");
    }
}

std::string jackMidiClientName(void)
{
    return clientName;
}

std::string jackMidiDescribe(void)
{
    if (!client) {
        return "jack: not running (--midi jack)";
    }
    char text[512];
    snprintf(text, sizeof text,
             "jack client %s rate %u period %u transport %s %s bpm %.3f quarter %.4f bar %d "
             "beat %d tick %d pulses %llu cycles %llu in %llu out %llu dropped-in %llu "
             "dropped-out %llu%s",
             clientName.c_str(), jack_get_sample_rate(client), jack_get_buffer_size(client),
             options.transport ? "followed" : "ignored",
             transportRolling ? "rolling" : "stopped", (double)transportBpm.load(),
             transportQuarter.load(), transportBar.load(), transportBeat.load(),
             transportTick.load(), (unsigned long long)pulses.load(),
             (unsigned long long)cycles.load(), (unsigned long long)eventsIn.load(),
             (unsigned long long)eventsOut.load(), (unsigned long long)droppedIn.load(),
             (unsigned long long)droppedOut.load(), shutDown ? " shut-down" : "");
    return text;
}

void jackMidiStop(void)
{
    if (client) {
        HostHeapUncounted host;
        jack_deactivate(client);
        jack_client_close(client);
        client = nullptr;
        stopping = true;
        sem_post(&inReady);
        if (deliverer.joinable()) {
            deliverer.join();
        }
        sem_destroy(&inReady);
        freeRings();
        clientName.clear();
    }
}

JackMidiStats jackMidiStats(void)
{
    JackMidiStats stats;
    stats.running = client != nullptr;
    stats.shutDown = shutDown;
    stats.xruns = xruns;
    stats.cycles = cycles;
    stats.eventsIn = eventsIn;
    stats.eventsOut = eventsOut;
    stats.droppedIn = droppedIn;
    stats.droppedOut = droppedOut;
    stats.pulses = pulses;
    stats.bpm = transportBpm;
    stats.rolling = transportRolling;
    return stats;
}
