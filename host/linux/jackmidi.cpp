/*
 * jackmidi.cpp - JACK MIDI clients (see jackmidi.h): a JACK client per
 * source, its ports, and its process callback feeding the backend-independent
 * cycle (midicycle.cpp: the rings, the delivery thread, the rendering at
 * frames, the transport follower) from the ports and jack_transport_query.
 *
 * Threads, per client: JACK's process thread (real time, MidiCycle::cycle:
 * no lock, no allocation), the firmware thread (send()), the delivery thread
 * (midicycle.cpp).
 *
 * The transport (--transport jack; the library's ANTON_TRANSPORT_JACK): the
 * process's follower (midicycle.cpp) in the cycle of the client that owns
 * it. Each cycle the client that computes the position reads
 * jack_transport_query(): bar, beat, tick, ticks_per_beat, beats_per_bar,
 * beats_per_minute, beat_type when the timebase master gives them (zynseq
 * does), JackBBTFrameOffset when it sets it; hosttransport.cpp makes the
 * position from them (a stalled tick, a tick of 0, a frame offset).
 */
#include "jackmidi.h"
#include "hostapi.h"
#include "hostnumber.h"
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

const int boardPorts = midiCycleBoardPorts; /* 0-4: the inputs, and the first outputs */
const char *const portStems[boardPorts] = { "Port 1", "Port 2", "CTRL", "MIDI 1", "MIDI 2" };
/* the outputs: the board's five, then the USB HOST ports as such (5, 6) */
const int outPorts = midiCycleOutPorts;
const char *const outNames[outPorts] = { "Port 1 out", "Port 2 out", "CTRL out", "MIDI 1 out",
                                         "MIDI 2 out", "usbhost1",   "usbhost2" };
/* the port map's ids (docs/port-map-plan.md): each output's alias
 * CLIENT:ID, the name of the two new ones */
const char *const outIds[outPorts] = { "usbdev1", "usbdev2", "ctrl", "midi1",
                                       "midi2",   "usbhost1", "usbhost2" };
const size_t maxInputs = 1024;

} // namespace

/* --- a client --- */

struct JackMidiClient::Impl {
    jack_client_t *client = nullptr;
    MidiCycle core;
    jack_port_t *mergedOut = nullptr;
    jack_port_t *inPorts[boardPorts] = {};
    jack_port_t *outPortsOf[outPorts] = {};

    /* the process thread's own: the cycle's inputs, its output buffers */
    MidiCycleInput inputs[maxInputs];
    void *outBuffers[outPorts + 1] = {};
};

namespace
{

/* the running clients */
std::mutex registryLock;
std::vector<JackMidiClient::Impl *> registry;

/* the cycle clock (jackMidiFramesAt): the latest cycle of any client of
 * the process's (they share one server: the same values), a seqlock of
 * atomics; a writer that finds another writing skips its turn */
struct CycleClock {
    uint64_t startUs = 0;  /* the cycle's start, CLOCK_MONOTONIC */
    uint64_t nextUs = 0;   /* the next one's (JACK's estimate) */
    uint32_t frames = 0;   /* the frame at its start */
    uint32_t nframes = 0;
    uint64_t publishedUs = 0;
};
std::atomic<uint32_t> cycleClockVersion{ 0 };
std::atomic<uint64_t> cycleClockStart{ 0 }, cycleClockNext{ 0 }, cycleClockPublished{ 0 };
std::atomic<uint64_t> cycleClockFrames{ 0 }; /* frames << 32 | nframes */
std::atomic<uint64_t> cycleClockJumps{ 0 };

bool readCycleClock(CycleClock &c)
{
    for (int tries = 0; tries < 64; tries++) {
        const uint32_t v1 = cycleClockVersion.load(std::memory_order_acquire);
        if (v1 & 1) {
            continue;
        }
        c.startUs = cycleClockStart.load(std::memory_order_relaxed);
        c.nextUs = cycleClockNext.load(std::memory_order_relaxed);
        const uint64_t f = cycleClockFrames.load(std::memory_order_relaxed);
        c.publishedUs = cycleClockPublished.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (cycleClockVersion.load(std::memory_order_relaxed) == v1) {
            c.frames = (uint32_t)(f >> 32);
            c.nframes = (uint32_t)f;
            return v1 != 0;
        }
    }
    return false;
}

/* a process callback's cycle (its thread): published, a jump counted */
void publishCycleClock(uint64_t startUs, uint64_t nextUs, uint32_t frames, uint32_t nframes,
                       uint32_t rate, uint64_t now)
{
    CycleClock last;
    /* (against a cycle a moment ago: one long past, a client started again
     * after none ran, is extrapolated too far to tell) */
    if (readCycleClock(last) && last.nextUs > last.startUs && startUs != last.startUs
        && startUs - last.startUs < 1000000) {
        const double perUs = (double)last.nframes / (double)(last.nextUs - last.startUs);
        const int32_t expected =
            (int32_t)(last.frames + (uint32_t)(int32_t)lrint((double)(int64_t)(startUs - last.startUs) * perUs));
        const int32_t off = (int32_t)(frames - (uint32_t)expected);
        if ((uint32_t)std::abs(off) > rate / 1000) {
            cycleClockJumps.fetch_add(1, std::memory_order_relaxed);
        }
    }
    uint32_t v = cycleClockVersion.load(std::memory_order_relaxed);
    if ((v & 1) || !cycleClockVersion.compare_exchange_strong(v, v + 1, std::memory_order_acquire)) {
        return;
    }
    std::atomic_thread_fence(std::memory_order_release);
    cycleClockStart.store(startUs, std::memory_order_relaxed);
    cycleClockNext.store(nextUs, std::memory_order_relaxed);
    cycleClockFrames.store(((uint64_t)frames << 32) | nframes, std::memory_order_relaxed);
    cycleClockPublished.store(now, std::memory_order_relaxed);
    cycleClockVersion.store(v + 2, std::memory_order_release);
}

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
        midiCycleNoteBbt(position.bar, position.beat, position.tick);
    }
    in.bbtOffsetValid = (position.valid & JackBBTFrameOffset) != 0;
    in.bbtOffset = in.bbtOffsetValid ? position.bbt_offset : 0;
    return in;
}

uint8_t *reserveOut(void *arg, int output, int, uint32_t frame, uint32_t length)
{
    JackMidiClient::Impl *self = (JackMidiClient::Impl *)arg;
    return self->outBuffers[output]
               ? jack_midi_event_reserve(self->outBuffers[output], frame, length)
               : nullptr;
}

int process(jack_nframes_t nframes, void *arg)
{
    /* JACK's process thread: real time (no Lua, no firmware: T0) */
    hostRealtimeThread = true;
    JackMidiClient::Impl *self = (JackMidiClient::Impl *)arg;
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
        publishCycleClock(cycleStart, (uint64_t)((int64_t)nextUsecs + offset), currentFrames, nframes,
                          rate, now);
    } else {
        cycleStart = now - (uint64_t)jack_frames_since_cycle_start(self->client) * 1000000 / rate;
        currentFrames = jack_last_frame_time(self->client);
        /* (no DLL estimate: the nominal period) */
        publishCycleClock(cycleStart, cycleStart + (uint64_t)nframes * 1000000 / rate, currentFrames,
                          nframes, rate, now);
    }
    MidiCycleTimes times;
    times.frameTime = currentFrames;
    times.nframes = nframes;
    times.rate = rate;
    times.cycleStart = cycleStart;
    times.latency = (uint64_t)nframes * 1000000 / rate;

    /* in: every input port's events */
    size_t count = 0;
    for (int p = 0; p < boardPorts; p++) {
        void *buffer = jack_port_get_buffer(self->inPorts[p], nframes);
        if (p == 2 && !self->core.options().ctrlIn) {
            continue;
        }
        const uint32_t events = jack_midi_get_event_count(buffer);
        for (uint32_t i = 0; i < events && count < maxInputs; i++) {
            jack_midi_event_t event;
            if (jack_midi_event_get(&event, buffer, i) == 0 && event.size > 0) {
                MidiCycleInput &in = self->inputs[count++];
                in.frame = event.time;
                in.port = p;
                in.data = event.buffer;
                in.length = (uint32_t)event.size;
            }
        }
    }
    /* out: every output port's buffer, cleared */
    for (int p = 0; p <= outPorts; p++) {
        jack_port_t *port = p < outPorts ? self->outPortsOf[p] : self->mergedOut;
        self->outBuffers[p] = jack_port_get_buffer(port, nframes);
        jack_midi_clear_buffer(self->outBuffers[p]);
    }
    self->core.cycle(times, true, queryTransport, self, self->inputs, count, reserveOut, self);
    return 0;
}

void onShutdown(void *arg)
{
    ((JackMidiClient::Impl *)arg)->core.markShutDown();
}

int onXrun(void *arg)
{
    ((JackMidiClient::Impl *)arg)->core.countXrun();
    return 0;
}

} // namespace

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
    /* JACK's own are the host's, not the firmware's heap */
    HostHeapUncounted host;
    Impl *self = impl;
    if (self->client) {
        hostLogf("host: JACK: the client \"%s\" runs already", self->core.name().c_str());
        return false;
    }
    jack_status_t status;
    self->client = jack_client_open(requested.clientName.c_str(),
                                    (jack_options_t)(JackNoStartServer | JackUseExactName),
                                    &status);
    if (!self->client) {
        if (status & JackNameNotUnique) {
            hostLogf("host: JACK client name \"%s\" is taken", requested.clientName.c_str());
        } else {
            hostLogf("host: no JACK server (status 0x%x)", (unsigned)status);
        }
        return false;
    }
    MidiCycleOptions options = requested;
    options.clientName = jack_get_client_name(self->client);
    options.ownOutputs = true;
    options.threadName = "anton-jackin";
    options.source = "jack";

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
            const std::string alias = options.clientName + ":" + outIds[p];
            jack_port_set_alias(self->outPortsOf[p], alias.c_str());
        }
    }
    if (!ok) {
        hostLogf("host: JACK: cannot register the ports");
        jack_client_close(self->client);
        self->client = nullptr;
        return false;
    }
    self->core.start(options);
    jack_set_process_callback(self->client, process, self);
    jack_on_shutdown(self->client, onShutdown, self);
    jack_set_xrun_callback(self->client, onXrun, self);
    if (jack_activate(self->client) != 0) {
        hostLogf("host: JACK: cannot activate the client");
        jack_client_close(self->client);
        self->client = nullptr;
        self->core.stop();
        return false;
    }
    {
        std::lock_guard<std::mutex> guard(registryLock);
        registry.push_back(self);
    }
    hostLogf("host: JACK client \"%s\" (%u Hz, %u frames): midi_out (%s), %s in/out, %s in/out, "
             "%s in/out, %s in/out, %s in/out, usbhost1, usbhost2; transport %s",
             options.clientName.c_str(), jack_get_sample_rate(self->client),
             jack_get_buffer_size(self->client),
             options.mainOut < 0 ? "merged" : portStems[options.mainOut], portStems[0],
             portStems[1], portStems[2], portStems[3], portStems[4],
             options.transport ? "followed" : "ignored");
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
    }
    jack_client_close(self->client);
    self->client = nullptr;
    self->core.stop();
}

void JackMidiClient::send(int port, const uint8_t *message, size_t length)
{
    impl->core.send(port, message, length);
}

void JackMidiClient::sendAt(int port, const uint8_t *message, size_t length,
                            uint64_t monotonicUs, double beats, uint32_t gen, uint64_t ahead)
{
    impl->core.sendAt(port, message, length, monotonicUs, beats, gen, ahead);
}

void JackMidiClient::sendRouted(int port, const uint8_t *message, size_t length, bool own,
                                bool chain, uint64_t monotonicUs, double beats, uint32_t gen,
                                uint64_t ahead)
{
    if (!impl->client) {
        return;
    }
    impl->core.sendRouted(port, message, length, own, chain, monotonicUs, beats, gen, ahead);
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
    return impl->client ? impl->core.periodUs() : 0;
}

std::string JackMidiClient::name(void) const
{
    return impl->core.name();
}

const JackMidiOptions &JackMidiClient::options(void) const
{
    return impl->core.options();
}

JackMidiStats JackMidiClient::stats(void) const
{
    JackMidiStats stats = impl->core.stats();
    stats.running = impl->client != nullptr;
    return stats;
}

std::string JackMidiClient::describe(void) const
{
    Impl *self = impl;
    if (!self->client) {
        return "jack: not running (--midi jack)";
    }
    const JackMidiStats stats = self->core.stats();
    const MidiTransportStats transport = midiCycleTransportStats();
    char text[512];
    snprintf(text, sizeof text,
             "jack client %s rate %u period %u transport %s %s bpm %s quarter %s bar %d "
             "beat %d tick %d pulses %llu cycles %llu in %llu out %llu dropped-in %llu "
             "dropped-out %llu%s",
             self->core.name().c_str(), jack_get_sample_rate(self->client),
             jack_get_buffer_size(self->client),
             self->core.options().transport ? "followed" : "ignored",
             stats.rolling ? "rolling" : "stopped", hostFixed(stats.bpm, 3).c_str(),
             hostFixed(transport.quarter, 4).c_str(),
             transport.bar, transport.beat, transport.tick, (unsigned long long)stats.pulses,
             (unsigned long long)stats.cycles, (unsigned long long)stats.eventsIn,
             (unsigned long long)stats.eventsOut, (unsigned long long)stats.droppedIn,
             (unsigned long long)stats.droppedOut, stats.shutDown ? " shut-down" : "");
    return text;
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

void jackMidiSetEncoding(int port, int encoding, uint64_t mpeOut)
{
    standalone().core().setEncoding(port, encoding);
    standalone().core().setMpeOut(port, mpeOut);
}

void jackMidiSend(int port, const uint8_t *message, size_t length)
{
    standalone().send(port, message, length);
}

void jackMidiSendAt(int port, const uint8_t *message, size_t length, uint64_t monotonicUs,
                    double beats, uint32_t gen, uint64_t ahead)
{
    standalone().sendAt(port, message, length, monotonicUs, beats, gen, ahead);
}

void jackMidiSendExpression(int port, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                            float value, uint64_t monotonicUs, uint64_t ahead)
{
    standalone().core().sendExpression(port, id, channel, key, kind, value, monotonicUs, ahead);
}

MidiCycle &JackMidiClient::core(void)
{
    return impl->core;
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
    CycleClock c;
    if (!readCycleClock(c) || c.nextUs <= c.startUs) {
        return false;
    }
    if ((int64_t)(monotonicMicros() - c.publishedUs) > 1000000) {
        return false;
    }
    const double perUs = (double)c.nframes / (double)(c.nextUs - c.startUs);
    for (size_t i = 0; i < count; i++) {
        frames[i] = c.frames + (uint32_t)(int32_t)lrint((double)(int64_t)(monotonicUs[i] - c.startUs) * perUs);
    }
    return true;
}

uint64_t jackMidiFrameJumps(void)
{
    return cycleClockJumps.load(std::memory_order_relaxed);
}
