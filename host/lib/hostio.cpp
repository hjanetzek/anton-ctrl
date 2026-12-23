/*
 * hostio.cpp - libanton's host-I/O backend (see hostio.h and
 * include/anton_hostio.h).
 *
 * A port is a MidiCycle (midicycle.cpp: the rings, the delivery thread, the
 * rendering at frames, the transport follower) fed from the caller's
 * anton_hostio_cycle instead of a JACK process callback:
 *   - the cycle's times from the process's shared cycle (below): its frame
 *     counter (the position's identity in hosttransport.cpp, the same for
 *     every port in the cycle, as jack_last_frame_time is for the JACK
 *     clients) and its start on CLOCK_MONOTONIC through a delay-locked
 *     loop;
 *   - the transport from the caller's position, carried on by the frames
 *     between the positions a host gives (jalv: only at a change), as the
 *     abstract input of hosttransport.h: a BBT that is exact for frame 0
 *     (bbtOffsetValid with an offset of 0);
 *   - the output: only midi_out (what the port map routes to the chain),
 *     into the caller's arrays.
 * Real-time safe: atomics, the rings, no lock, no allocation.
 */
#include "hostio.h"
#include "hostapi.h"
#include "hosttransport.h"

#include <algorithm>
#include <atomic>
#include <math.h>
#include <stddef.h>
#include <string.h>
#include <time.h>

namespace
{

uint64_t monotonicMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* --- the process's shared cycle: a sequence lock of atomic words --- */

struct SharedCycle {
    uint64_t index = 0;      /* 0: none yet */
    uint32_t frameTime = 0;  /* the frame counter at its frame 0 */
    uint32_t nframes = 0;
    uint32_t rate = 48000;
    uint32_t pad = 0;
    uint64_t entryUs = 0;    /* when its first port was called */
    double cycleStart = 0;   /* its start (us, smoothed) */
    double usPerFrame = 0;   /* the frames' rate on CLOCK_MONOTONIC */
    double meanFrames = 0;   /* the cycles' mean length */
};

constexpr size_t Words = (sizeof(SharedCycle) + 7) / 8;
std::atomic<uint32_t> sequence{ 0 };
std::atomic<uint64_t> words[Words];
/* the cycle index claimed last (the one being made, or made) */
std::atomic<uint64_t> claimed{ 0 };
std::atomic<uint64_t> resets{ 0 }, joined{ 0 }, waits{ 0 };

void publish(const SharedCycle &cycle)
{
    uint64_t packed[Words] = {};
    memcpy(packed, &cycle, sizeof cycle);
    const uint32_t s = sequence.load(std::memory_order_relaxed);
    sequence.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    for (size_t i = 0; i < Words; i++) {
        words[i].store(packed[i], std::memory_order_relaxed);
    }
    sequence.store(s + 2, std::memory_order_release);
}

SharedCycle readShared(void)
{
    uint64_t packed[Words];
    SharedCycle out;
    for (int attempt = 0; attempt < 1000; attempt++) {
        const uint32_t s1 = sequence.load(std::memory_order_acquire);
        if (s1 & 1) {
            continue;
        }
        for (size_t i = 0; i < Words; i++) {
            packed[i] = words[i].load(std::memory_order_relaxed);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (sequence.load(std::memory_order_relaxed) == s1) {
            memcpy(&out, packed, sizeof out);
            return out;
        }
    }
    return out;
}

/* the delay-locked loop's gains (per cycle): the start moved a twentieth
 * of the way to where the call came, the rate a little (about a 1 Hz
 * bandwidth at a few ms a cycle) */
const double gainStart = 0.05;
const double gainRate = 0.0012;

/* the next cycle after prev, begun by a call at now */
SharedCycle nextCycle(const SharedCycle &prev, uint64_t now, uint32_t nframes, uint32_t rate)
{
    SharedCycle next;
    next.index = prev.index + 1;
    next.nframes = nframes;
    next.rate = rate;
    next.entryUs = now;
    const double nominal = 1e6 / rate;
    bool fresh = prev.index == 0 || prev.rate != rate || prev.usPerFrame <= 0;
    if (!fresh) {
        const double predicted = prev.cycleStart + prev.nframes * prev.usPerFrame;
        const double error = (double)now - predicted;
        /* more than two periods (and 5 ms) off: the host stopped calling
         * (deactivated, freewheeling): afresh */
        if (fabs(error) > std::max(2 * prev.meanFrames * prev.usPerFrame, 5000.0)) {
            fresh = true;
        } else {
            next.cycleStart = predicted + gainStart * error;
            next.usPerFrame = prev.usPerFrame + gainRate * error / std::max<uint32_t>(prev.nframes, 1);
            next.usPerFrame = std::min(std::max(next.usPerFrame, nominal * 0.99), nominal * 1.01);
            next.meanFrames = prev.meanFrames * 0.9 + nframes * 0.1;
        }
    }
    if (fresh) {
        if (prev.index != 0) {
            resets++;
        }
        next.cycleStart = (double)now;
        next.usPerFrame = nominal;
        next.meanFrames = nframes;
    }
    next.frameTime = prev.frameTime + prev.nframes;
    return next;
}

/* the shared cycle this port's call is in (the port's lastCycle the one it
 * ran in last) */
SharedCycle sharedCycle(uint64_t &lastCycle, uint64_t now, uint32_t nframes, uint32_t rate)
{
    SharedCycle current = readShared();
    const bool begins =
        current.index == 0 || lastCycle == current.index
        || (double)((int64_t)now - (int64_t)current.entryUs)
               > 0.5 * current.nframes * current.usPerFrame;
    if (!begins) {
        joined++;
        lastCycle = current.index;
        return current;
    }
    uint64_t expected = current.index;
    if (claimed.compare_exchange_strong(expected, current.index + 1, std::memory_order_acq_rel)) {
        const SharedCycle next = nextCycle(current, now, nframes, rate);
        publish(next);
        lastCycle = next.index;
        return next;
    }
    /* another port begins it at the same moment: its, once published (a
     * moment), else this one's own reckoning (not published) */
    waits++;
    for (int spin = 0; spin < 20000; spin++) {
        const SharedCycle made = readShared();
        if (made.index > current.index) {
            lastCycle = made.index;
            return made;
        }
        if ((spin & 255) == 255 && monotonicMicros() - now > 300) {
            break;
        }
    }
    const SharedCycle own = nextCycle(current, now, nframes, rate);
    lastCycle = own.index;
    return own;
}

/* --- the transport --- */

HostTransportInput queryTransport(void *arg)
{
    const HostIo::Transport &t = *(const HostIo::Transport *)arg;
    HostTransportInput in;
    in.rolling = t.rolling;
    in.frame = t.frame > 0 ? (uint64_t)llround(t.frame) : 0;
    in.bbt = t.bbt;
    if (t.bbt) {
        const double beats = std::max(t.beats, 0.0);
        const double perBar = t.beatsPerBar > 0 ? t.beatsPerBar : 4;
        const double whole = floor(beats + 1e-9);
        const double bar = floor(whole / perBar + 1e-9);
        in.bar = (int32_t)bar + 1;
        in.beat = (int32_t)(whole - bar * perBar) + 1;
        in.tick = std::max((beats - whole) * 1920.0, 0.0);
        in.ticksPerBeat = 1920;
        in.beatsPerBar = perBar;
        in.beatType = t.beatUnit;
        in.bpm = t.bpm;
        /* exact at frame 0 */
        in.bbtOffsetValid = true;
        in.bbtOffset = 0;
    }
    return in;
}

/* a position given for frame 0 of the cycle */
HostIo::Transport positionOf(const anton_hostio_position &p, uint32_t rate,
                             const HostIo::Transport &before)
{
    HostIo::Transport t;
    t.have = true;
    t.rolling = p.rolling != 0;
    t.frame = p.frame;
    t.bbt = p.bbt != 0 && p.bpm > 0 && p.beats_per_bar > 0 && p.beat_unit > 0;
    t.bpm = before.bpm;
    if (t.bbt) {
        t.beatsPerBar = p.beats_per_bar;
        t.beatUnit = p.beat_unit;
        t.bpm = p.bpm;
        t.beats = p.bar * p.beats_per_bar + p.bar_beat;
        /* a host whose beat is a tick's (jalv: JACK's BBT, its tick a whole
         * number): from the frames at the tempo when those fall within a
         * tick of it (a constant tempo since frame 0, as zynseq's and most
         * timebase masters' are), which are exact */
        const double fromFrames = p.frame / rate * p.bpm / 60.0;
        if (fabs(fromFrames - t.beats) < 1.0 / 960) {
            t.beats = fromFrames;
        }
    }
    if (t.rolling && p.at_frame) {
        /* where it was at frame 0 */
        t.frame -= p.at_frame;
        if (t.bbt) {
            t.beats -= p.at_frame / (double)rate * t.bpm / 60.0;
        }
    }
    return t;
}

/* the output into the caller's arrays */
uint8_t *reserveOut(void *arg, int output, int port, uint32_t frame, uint32_t length)
{
    HostIo *io = (HostIo *)arg;
    anton_hostio_cycle_args *args = io->out;
    if (output != midiCycleMergedOut || !args || !args->out || !args->out_bytes
        || args->out_count >= args->out_max || length > args->out_bytes_size - io->outUsed) {
        return nullptr;
    }
    uint8_t *room = args->out_bytes + io->outUsed;
    anton_hostio_event &e = args->out[args->out_count++];
    e.frame = frame;
    e.port = port;
    e.size = length;
    e.data = room;
    io->outUsed += length;
    return room;
}

} // namespace

HostIoSharedStats hostIoSharedStats(void)
{
    HostIoSharedStats stats;
    const SharedCycle current = readShared();
    stats.cycles = current.index;
    stats.resets = resets;
    stats.joined = joined;
    stats.waits = waits;
    stats.usPerFrame = current.usPerFrame;
    stats.meanFrames = current.meanFrames;
    return stats;
}

HostIo::HostIo()
{
}

HostIo::~HostIo()
{
    stop();
}

bool HostIo::start(const MidiCycleOptions &options, uint32_t sampleRate, uint32_t block)
{
    rate = sampleRate;
    maxBlock = block;
    transport = Transport();
    lastCycle = 0;
    return core.start(options);
}

void HostIo::stop(void)
{
    core.stop();
}

int HostIo::cycle(anton_hostio_cycle_args *args)
{
    /* the caller's audio thread for the cycle: real time (T0) */
    HostRealtimeScope realtime;
    const uint64_t now = monotonicMicros();
    const uint32_t nframes = args->nframes;
    args->out_count = 0;
    const SharedCycle shared = sharedCycle(lastCycle, now, nframes, rate);

    /* the transport at frame 0: carried on by the last cycle's frames, a
     * new position taken (one within a frame and a tick of where it was
     * carried to is the same: the carried one kept, smoother) */
    Transport &t = transport;
    if (t.have && t.rolling && t.lastFrames) {
        t.frame += t.lastFrames;
        if (t.bbt) {
            t.beats += t.lastFrames / (double)rate * t.bpm / 60.0;
        }
    }
    if (args->position) {
        positions.fetch_add(1, std::memory_order_relaxed);
        const Transport given = positionOf(*args->position, rate, t);
        const bool same = t.have && given.rolling == t.rolling && given.bbt == t.bbt
                          && fabs(given.frame - t.frame) < 1.5
                          && (!t.bbt
                              || (given.bpm == t.bpm && given.beatsPerBar == t.beatsPerBar
                                  && given.beatUnit == t.beatUnit
                                  && fabs(given.beats - t.beats) < 1.0 / 1920));
        if (same) {
            positionsKept.fetch_add(1, std::memory_order_relaxed);
        } else {
            t = given;
        }
    }
    t.lastFrames = nframes;

    MidiCycleTimes times;
    times.frameTime = shared.frameTime;
    times.nframes = nframes;
    times.rate = rate;
    times.cycleStart = (uint64_t)llround(shared.cycleStart);
    times.latency = (uint64_t)llround(shared.meanFrames * shared.usPerFrame);

    size_t count = 0;
    const size_t maxInputs = sizeof inputs / sizeof inputs[0];
    for (int i = 0; i < args->in_count && count < maxInputs; i++) {
        const anton_hostio_event &e = args->in[i];
        if (!e.data || e.size == 0) {
            continue;
        }
        MidiCycleInput &in = inputs[count++];
        in.frame = std::min(e.frame, nframes - 1);
        in.port = e.port;
        in.data = e.data;
        in.length = e.size;
    }
    if ((size_t)args->struct_size
        >= offsetof(anton_hostio_cycle_args, us_per_frame) + sizeof(double)) {
        args->start_us = shared.cycleStart;
        args->us_per_frame = shared.usPerFrame;
    }
    out = args;
    outUsed = 0;
    core.cycle(times, true, queryTransport, &t, inputs, count, reserveOut, this);
    out = nullptr;
    return ANTON_OK;
}
