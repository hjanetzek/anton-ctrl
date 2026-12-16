/*
 * hosttransport.cpp - the host's transport as a position at a frame (see
 * hosttransport.h), and the modulation engine's anchor on it
 * (luaTransport.h transportHostAnchor).
 *
 * The position (moved here from the JACK follower, host/linux/jackmidi.cpp,
 * which now makes its clock from it): in quarter notes from the BBT fields
 * when the host gives them (bar, beat, tick, ticks_per_beat, beats_per_bar,
 * beats_per_minute; beat_type when it is a power of two, else a beat is a
 * quarter note), else from the frame and the last tempo (120 BPM before
 * any). A BBT that does not move from one cycle to the next while the
 * transport rolls (stock zynseq does not advance its tick within a beat) is
 * taken as stalled: the position is the last one the BBT gave plus the
 * frames since, at the tempo, until the BBT moves again. A tick of 0 tells
 * nothing of where in the beat the transport is: a host that gives a frame
 * offset says how many frames before the cycle its BBT was (then the
 * position is the BBT plus those frames at the tempo, exact after any tempo
 * change, and the BBT counts as moving every cycle); without it the phase
 * comes from the frames at the tempo when they fall inside the beat the BBT
 * names (a constant tempo since frame 0, as zynseq's timebase gives it),
 * else it is the beat's start.
 *
 * Shared by the process: one computation a cycle (the first client in it
 * that can query the transport claims the cycle), published through a
 * sequence lock of atomic words, so every client of the cycle (JACK may
 * run them in parallel) places its messages by the same position, and the
 * firmware thread reads the latest as the engine's anchor.
 */
#include "hosttransport.h"
#include "hostapi.h"
#include "luaTransport.h"

#include <algorithm>
#include <atomic>
#include <math.h>
#include <string.h>
#include <time.h>

namespace
{

/* --- the published position: a sequence lock of atomic words --- */

constexpr size_t Words = (sizeof(HostTransportPosition) + 7) / 8;
std::atomic<uint32_t> sequence{ 0 };
std::atomic<uint64_t> words[Words];

void publish(const HostTransportPosition &position)
{
    uint64_t packed[Words] = {};
    memcpy(packed, &position, sizeof position);
    const uint32_t s = sequence.load(std::memory_order_relaxed);
    sequence.store(s + 1, std::memory_order_relaxed);
    for (size_t i = 0; i < Words; i++) {
        words[i].store(packed[i], std::memory_order_release);
    }
    sequence.store(s + 2, std::memory_order_release);
}

bool readPublished(HostTransportPosition &out)
{
    uint64_t packed[Words];
    for (int attempt = 0; attempt < 1000; attempt++) {
        const uint32_t s1 = sequence.load(std::memory_order_acquire);
        if (s1 & 1) {
            continue;
        }
        for (size_t i = 0; i < Words; i++) {
            packed[i] = words[i].load(std::memory_order_acquire);
        }
        if (sequence.load(std::memory_order_relaxed) == s1) {
            memcpy(&out, packed, sizeof out);
            return out.valid;
        }
    }
    return false;
}

/* the cycle being computed or computed last: its frame time + 1 (0 none) */
std::atomic<uint64_t> claimed{ 0 };
/* the next computation starts afresh (hostTransportReset) */
std::atomic<bool> fresh{ true };

std::atomic<uint64_t> placedCount{ 0 }, lateCount{ 0 }, droppedCount{ 0 }, waitCount{ 0 },
    carriedCount{ 0 };

/* --- the computation: the claimant's alone --- */

struct Tracker {
    /* rolling or starting: the transport goes on from where it is */
    bool wasRolling = false;
    double lastEnd = 0;
    double fallbackBpm = 120;
    /* the last BBT seen, and where it was last seen to move */
    bool haveBbt = false;
    int32_t lastBar = 0, lastBeat = 0;
    double lastTick = 0;
    double anchorQuarter = 0;
    uint64_t anchorFrame = 0;
    bool interpolating = false;
    double origin = 0;
    uint32_t gen = 0;
    double genBeats = 0;
    uint64_t genUs = 0;
    uint32_t prevGen = 0;
    double prevEnd = 0;
} tracker;

bool isPowerOfTwoBeat(double beatType)
{
    return beatType == 1 || beatType == 2 || beatType == 4 || beatType == 8 || beatType == 16
           || beatType == 32;
}

HostTransportPosition compute(const HostCycle &cycle, const HostTransportInput &in)
{
    if (fresh.exchange(false, std::memory_order_acq_rel)) {
        tracker = Tracker();
    }
    Tracker &t = tracker;
    HostTransportPosition out;
    const double rate = cycle.rate > 0 ? cycle.rate : 48000;
    /* starting: as rolling for the changes (the start is now), but the
     * position does not move on in this cycle */
    const bool starting = in.starting && !in.rolling;
    const bool rolling = in.rolling || starting;
    const bool bbt = in.bbt && in.bpm > 0 && in.ticksPerBeat > 0 && in.beatsPerBar > 0;

    double quarterPerBeat = 1;
    double beatsPerBar = 4;
    double bpm = t.fallbackBpm;
    double start;
    if (bbt) {
        if (isPowerOfTwoBeat(in.beatType)) {
            quarterPerBeat = 4.0 / in.beatType;
        }
        bpm = in.bpm;
        t.fallbackBpm = bpm;
        beatsPerBar = in.beatsPerBar;
        const double beatStart = (in.bar - 1) * in.beatsPerBar + (in.beat - 1);
        double beats = beatStart + in.tick / in.ticksPerBeat;
        /* how much later the transport may be than the BBT says: a tick
         * (JACK's is a whole number: the master's position cut down to
         * it, a quarter of a millisecond at 1920 a beat and 120 BPM) */
        double width = 1.0 / in.ticksPerBeat;
        /* the BBT of a frame before this cycle's: that many frames at the
         * tempo since */
        if (in.bbtOffsetValid) {
            beats += in.bbtOffset / rate * bpm / 60.0;
            width = 0;
        } else if (in.tick == 0) {
            /* a tick at the beat's start may be one that does not advance
             * (stock zynseq): where in the beat the transport is, from the
             * frames at the tempo, when that falls inside the beat the BBT
             * names (a master that changed tempo before does not: then the
             * beat's start). bar_start_tick does not help: it counts the
             * ticks to the bar's start, not the frame it began at */
            const double fromFrames = in.frame / rate * bpm / 60.0;
            if (fromFrames >= beatStart && fromFrames < beatStart + 1) {
                beats = fromFrames;
                width = 0;
            }
        }
        const double perFrameNow = bpm / 60.0 / rate * quarterPerBeat;
        double fromBbt = beats * quarterPerBeat;
        if (width > 0) {
            /* the position is somewhere in the tick: the last cycle's end
             * where that is in it (rolling on at the tempo: every cycle's
             * tick narrows it down, to within a few frames), else the
             * tick's middle */
            const double lower = fromBbt;
            const double upper = fromBbt + width * quarterPerBeat * (1 - 1e-9);
            const bool continuing = rolling && t.wasRolling && t.haveBbt
                                    && fabs(t.lastEnd - lower) < 4 * width * quarterPerBeat;
            fromBbt = continuing ? std::min(std::max(t.lastEnd, lower), upper)
                                 : lower + width * quarterPerBeat / 2;
        }
        /* a stalled tick: the BBT as in the cycle before while the frames
         * roll on (with a frame offset the BBT says where the transport is
         * every cycle) */
        const bool moved = in.bbtOffsetValid || !t.haveBbt || in.bar != t.lastBar
                           || in.beat != t.lastBeat || in.tick != t.lastTick || !rolling
                           || !t.wasRolling;
        if (moved) {
            t.anchorQuarter = fromBbt;
            t.anchorFrame = in.frame;
            t.interpolating = false;
            start = fromBbt;
        } else if (in.frame > t.anchorFrame) {
            start = t.anchorQuarter + (double)(in.frame - t.anchorFrame) * perFrameNow;
            t.interpolating = true;
        } else {
            start = fromBbt;
        }
        t.haveBbt = true;
        t.lastBar = in.bar;
        t.lastBeat = in.beat;
        t.lastTick = in.tick;
    } else {
        t.haveBbt = false;
        t.interpolating = false;
        start = in.frame / rate * bpm / 60.0;
    }
    const double perFrame = bpm / 60.0 / rate * quarterPerBeat; /* quarter notes */
    /* where the next cycle begins (stopped or starting: here) */
    const double end = (rolling && !starting) ? start + cycle.nframes * perFrame : start;
    const double barStart = bbt ? (in.bar - 1) * in.beatsPerBar * quarterPerBeat : 0;
    {
        const double barPulses = beatsPerBar * quarterPerBeat * 24;
        out.pulsesPerBar = (barPulses >= 1 && fabs(barPulses - floor(barPulses + 0.5)) < 1e-6)
                               ? (int64_t)floor(barPulses + 0.5)
                               : 96;
    }

    uint8_t change = HostTransportSame;
    int64_t startPulse = 0;
    const double oldOrigin = t.origin;
    if (rolling && !t.wasRolling) {
        /* a roll that starts at a bar, or less than a pulse or a cycle
         * after it (a master that starts a cycle late), starts from the
         * top: the bar's downbeat pulse is the first (MIDI: the first Clock
         * after Start is the downbeat; a pulse already past goes out at
         * once) */
        const double late = std::max(1.0 / 24, cycle.nframes * perFrame) + 1e-9;
        const bool nearBar = start - barStart > -1e-9 && start - barStart < late;
        if (nearBar || in.frame == 0 || start < 1e-9) {
            change = HostTransportStart;
            startPulse = nearBar ? (int64_t)floor(barStart * 24 + 1e-6)
                                 : (int64_t)ceil(start * 24 - 1e-6);
            t.origin = startPulse / 24.0;
            t.genBeats = 0;
        } else {
            change = HostTransportContinue;
            startPulse = (int64_t)ceil(start * 4 - 1e-6) * 6;
            t.origin = 0;
            t.genBeats = startPulse / 24.0;
        }
    } else if (!rolling && t.wasRolling) {
        change = HostTransportStop;
        t.genBeats = start - t.origin;
    } else if (rolling && fabs(start - t.lastEnd) > 2.0 / 24 + cycle.nframes * perFrame) {
        /* relocated while rolling (a cycle that repeats or skips a period's
         * position, as at the start of a roll, is not one) */
        change = HostTransportRelocate;
        startPulse = (int64_t)ceil(start * 4 - 1e-6) * 6;
        t.origin = 0;
        t.genBeats = startPulse / 24.0;
    }
    /* where the transport is at usAt0 (starting: at the next cycle's) */
    const uint64_t at =
        cycle.usAt0 + (starting ? (uint64_t)llround(cycle.nframes * 1e6 / rate) : 0);
    if (change != HostTransportSame || t.gen == 0) {
        t.prevGen = t.gen;
        t.prevEnd = t.lastEnd - oldOrigin;
        t.gen = cycle.frameTime | 1;
        if (t.gen == t.prevGen) {
            t.gen += 2;
        }
        t.genUs = at;
        if (change == HostTransportSame) {
            /* the first cycle: where it stands, or rolls */
            t.genBeats = start - t.origin;
        }
    }

    out.valid = true;
    out.rolling = rolling && !starting;
    out.starting = starting;
    out.bbt = bbt;
    out.interpolating = t.interpolating;
    out.change = change;
    out.frameTime = cycle.frameTime;
    out.nframes = cycle.nframes;
    out.rate = (uint32_t)rate;
    out.usAt0 = cycle.usAt0;
    out.clockPort = cycle.clockPort;
    out.start = start;
    out.perFrame = perFrame;
    out.lastEnd = t.lastEnd;
    out.bpm = bbt ? in.bpm : 0;
    out.barStart = barStart;
    out.startPulse = startPulse;
    out.origin = t.origin;
    out.beats = start - t.origin;
    out.gen = t.gen;
    out.genBeats = t.genBeats;
    out.genUs = t.genUs;
    out.prevGen = t.prevGen;
    out.prevEnd = t.prevEnd;

    t.wasRolling = rolling;
    t.lastEnd = end;
    return out;
}

/* the last position carried on to this cycle by the frames */
void carry(HostTransportPosition &p, const HostCycle &cycle)
{
    const int32_t frames = (int32_t)(cycle.frameTime - p.frameTime);
    if (p.rolling) {
        p.start += frames * p.perFrame;
        p.beats += frames * p.perFrame;
        p.lastEnd = p.start;
    } else if (p.starting) {
        /* rolling by now, as far as one can tell */
        p.starting = false;
        p.rolling = true;
        p.start += (frames - (int32_t)p.nframes) * p.perFrame;
        p.beats += (frames - (int32_t)p.nframes) * p.perFrame;
        p.lastEnd = p.start;
    }
    p.usAt0 = cycle.usAt0;
    p.frameTime = cycle.frameTime;
    p.nframes = cycle.nframes;
    p.change = HostTransportSame;
}

uint64_t monotonicNow(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

} // namespace

bool hostTransportCycle(const HostCycle &cycle,
                        bool canQuery,
                        HostTransportInput (*query)(void *arg),
                        void *arg,
                        HostTransportPosition &out)
{
    const uint64_t mine = (uint64_t)cycle.frameTime + 1;
    if (canQuery && query) {
        uint64_t seen = claimed.load(std::memory_order_acquire);
        if (seen != mine && claimed.compare_exchange_strong(seen, mine, std::memory_order_acq_rel)) {
            out = compute(cycle, query(arg));
            publish(out);
            return true;
        }
    }
    /* another client's: computed, being computed (a moment), or none */
    uint64_t waitedSince = 0;
    for (int spin = 0;; spin++) {
        HostTransportPosition latest;
        const bool have = readPublished(latest);
        if (have && latest.frameTime == cycle.frameTime) {
            out = latest;
            /* this client's own cycle (the same frame, its own mapping) */
            out.usAt0 = cycle.usAt0;
            return true;
        }
        if (claimed.load(std::memory_order_acquire) != mine) {
            if (!have) {
                return false;
            }
            carry(latest, cycle);
            out = latest;
            carriedCount++;
            return true;
        }
        if ((spin & 63) == 0) {
            const uint64_t now = monotonicNow();
            if (waitedSince == 0) {
                waitedSince = now;
                waitCount++;
            } else if (now - waitedSince > 300) {
                /* the claimant is held up: the last one carried on */
                if (!have) {
                    return false;
                }
                carry(latest, cycle);
                out = latest;
                carriedCount++;
                return true;
            }
        }
    }
}

bool hostTransportLatest(HostTransportPosition &out)
{
    return readPublished(out);
}

void hostTransportReset(void)
{
    fresh = true;
    claimed = 0;
    publish(HostTransportPosition());
}

int64_t hostTransportPlace(const HostTransportPosition &cycle,
                           double beats,
                           uint32_t gen,
                           bool noteOn,
                           bool *late)
{
    if (late) {
        *late = false;
    }
    if (gen == cycle.gen) {
        if (cycle.starting) {
            /* rolls from the next cycle on */
            return HostPlaceLater;
        }
        if (!cycle.rolling || cycle.perFrame <= 0) {
            if (noteOn) {
                droppedCount++;
                return HostPlaceDrop;
            }
            return 0;
        }
        const double frame = (beats - cycle.beats) / cycle.perFrame;
        if (frame >= (double)cycle.nframes - 0.5) {
            return HostPlaceLater;
        }
        placedCount++;
        if (frame < -0.5) {
            lateCount++;
            if (late) {
                *late = true;
            }
            return 0;
        }
        return std::min<int64_t>(std::max<int64_t>(llround(frame), 0), cycle.nframes - 1);
    }
    /* made for a position since left (a stop, a relocation): what was due
     * before it still plays, now; the note ons after it do not; the rest
     * (note offs) now */
    if (gen == cycle.prevGen && beats < cycle.prevEnd - 1e-9) {
        lateCount++;
        if (late) {
            *late = true;
        }
        return 0;
    }
    if (noteOn) {
        droppedCount++;
        return HostPlaceDrop;
    }
    return 0;
}

HostTransportStats hostTransportStats(void)
{
    HostTransportStats stats;
    stats.placed = placedCount;
    stats.late = lateCount;
    stats.dropped = droppedCount;
    stats.waits = waitCount;
    stats.carried = carriedCount;
    return stats;
}

/* --- the engine's anchor (luaTransport.h) --- */

namespace
{

bool hostAnchor(HostTransportAnchor &anchor)
{
    HostTransportPosition p;
    if (!readPublished(p) || p.rate == 0) {
        return false;
    }
    /* starting: rolling from its position at the next cycle's frame 0 */
    anchor.rolling = p.rolling || p.starting;
    anchor.atUs = hostMicrosFromMonotonic(
        p.usAt0 + (p.starting ? (uint64_t)llround(p.nframes * 1e6 / p.rate) : 0));
    anchor.beats = p.beats;
    anchor.beatsPerUs = p.perFrame * p.rate / 1e6;
    anchor.gen = p.gen;
    anchor.genBeats = p.genBeats;
    anchor.genUs = hostMicrosFromMonotonic(p.genUs);
    /* the board's ports: 0-2 the USB device's cables, 3-4 the DIN ports */
    anchor.interface = (uint8_t)((p.clockPort >= 3) ? MidiInterface::Type::MidiIo
                                                    : MidiInterface::Type::MidiUsbDev);
    anchor.port = (uint8_t)((p.clockPort >= 3) ? p.clockPort - 3 : p.clockPort);
    return true;
}

struct AnchorHook {
    AnchorHook()
    {
        transportHostAnchor = hostAnchor;
    }
} anchorHook;

} // namespace
