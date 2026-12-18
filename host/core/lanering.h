/*
 * lanering.h - the timestamped lane samples (libanton's
 * anton_read_lane_samples, include/anton.h): every sample a data pipe
 * carried, with its time, in one ring for all lanes.
 *
 * LaneSampleRing: a single producer (the firmware thread: the pipe tap,
 * called from pipe.send and from the modulation engine's tick in the
 * timer "interrupt") and any number of consumers, each with a cursor of
 * its own (its read position: API 14's readers; one thread at a time per
 * cursor, the callers lock among themselves). The producer never waits,
 * never locks and never allocates: it writes the next slot whatever the
 * consumers have read, and knows nothing of them. A consumer that falls
 * more than Capacity samples behind loses the oldest ones (it skips ahead
 * and says how many it lost); the others lose nothing by it.
 * Each slot is a seqlock of atomics (its number, written last with
 * release; the consumer checks it before and after the copy), so a slot
 * the producer overwrites while it is being read is seen as lost, never
 * torn, and nothing is a data race (TSan).
 *
 * Each sample carries its lane's own count (laneSeq, API 14: given by the
 * tap under the lane table's lock, as the id is), so a reader can tell
 * which lanes an overflow hit. The selection of lanes and the decimation
 * (anton_lane_rules) are each reader's, applied as it reads: the producer
 * does no more for them.
 *
 * API next (lane lookahead, docs/lane-lookahead-plan.md): each record also
 * carries its lane's revision and its kind (a sample made ahead of its
 * time, one made at it, or a revision marker), given by the tap as the
 * laneSeq is.
 *
 * LaneClock: the firmware's stamps (micros(), 32 bits, counting from the
 * host's first look at CLOCK_MONOTONIC: host/bsp/hostcore.cpp) as
 * CLOCK_MONOTONIC microseconds. The offset is learnt from the pairs of
 * readings (micros() first, then the monotonic clock: the smallest
 * difference is the exact offset), producer side only.
 */
#pragma once

#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

extern "C" uint32_t micros(void);

/* a record's kind (LaneRingSample.flags, API next): the anton_lane_slim
 * flags ANTON_LANE_AHEAD, ANTON_LANE_LIVE and ANTON_LANE_MARKER as they are
 * (include/anton.h) */
struct LaneRingSample {
    uint64_t seq;    /* 0, 1, 2 ... over all lanes: the producer's count */
    uint64_t timeUs; /* CLOCK_MONOTONIC, us */
    uint64_t laneSeq; /* 0, 1, 2 ... the lane's own count (API 14; markers included) */
    uint32_t laneId;
    float value;
    uint32_t rev;   /* the lane's revision (API next) */
    uint32_t flags; /* AHEAD, LIVE or MARKER (API next) */
};

class LaneSampleRing
{
public:
    /* 8 lanes at 1 kHz for a second: a 100 ms read interval has 10 x the room */
    static const size_t Capacity = 8192;

    /* the producer (one thread) */
    void push(uint32_t laneId, uint64_t laneSeq, float value, uint64_t timeUs, uint32_t rev = 0,
              uint32_t flags = 0)
    {
        const uint64_t n = written.load(std::memory_order_relaxed);
        Slot &slot = slots[n & (Capacity - 1)];
        slot.stamp.store(0, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        slot.timeUs.store(timeUs, std::memory_order_relaxed);
        slot.laneSeq.store(laneSeq, std::memory_order_relaxed);
        uint32_t bits;
        memcpy(&bits, &value, sizeof bits);
        slot.idValue.store(((uint64_t)laneId << 32) | bits, std::memory_order_relaxed);
        slot.revFlags.store(((uint64_t)rev << 32) | flags, std::memory_order_relaxed);
        slot.stamp.store(n + 1, std::memory_order_release);
        written.store(n + 1, std::memory_order_release);
    }

    /* a consumer's read position and its figures */
    struct Cursor {
        uint64_t readPos = 0;
        uint64_t lostTotal = 0;
    };

    /* a cursor from now on (the samples written before it not read) */
    void start(Cursor &cursor) const
    {
        cursor.readPos = written.load(std::memory_order_acquire);
        cursor.lostTotal = 0;
    }

    /* a consumer (one thread at a time per cursor): up to max samples,
     * oldest first; *lost gets the number of samples skipped since the
     * cursor's last read (overwritten before they were read) */
    size_t read(Cursor &cursor, LaneRingSample *out, size_t max, uint64_t *lost) const
    {
        uint64_t &readPos = cursor.readPos;
        size_t n = 0;
        uint64_t skipped = 0;
        while (n < max) {
            const uint64_t w = written.load(std::memory_order_acquire);
            if (w - readPos > Capacity) {
                skipped += w - Capacity - readPos;
                readPos = w - Capacity;
            }
            if (readPos == w) {
                break;
            }
            const Slot &slot = slots[readPos & (Capacity - 1)];
            const uint64_t before = slot.stamp.load(std::memory_order_acquire);
            const uint64_t timeUs = slot.timeUs.load(std::memory_order_relaxed);
            const uint64_t laneSeq = slot.laneSeq.load(std::memory_order_relaxed);
            const uint64_t idValue = slot.idValue.load(std::memory_order_relaxed);
            const uint64_t revFlags = slot.revFlags.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint64_t after = slot.stamp.load(std::memory_order_relaxed);
            if (before != readPos + 1 || after != before) {
                /* overwritten meanwhile: lapped, the next pass skips ahead */
                skipped++;
                readPos++;
                continue;
            }
            LaneRingSample &sample = out[n++];
            sample.seq = readPos;
            sample.timeUs = timeUs;
            sample.laneSeq = laneSeq;
            sample.laneId = (uint32_t)(idValue >> 32);
            const uint32_t bits = (uint32_t)idValue;
            memcpy(&sample.value, &bits, sizeof bits);
            sample.rev = (uint32_t)(revFlags >> 32);
            sample.flags = (uint32_t)revFlags;
            readPos++;
        }
        cursor.lostTotal += skipped;
        if (lost) {
            *lost = skipped;
        }
        return n;
    }

    /* the figures (a cursor's: its consumer's thread or under its lock) */
    uint64_t pushed(void) const
    {
        return written.load(std::memory_order_relaxed);
    }
    uint64_t queued(const Cursor &cursor) const
    {
        const uint64_t w = written.load(std::memory_order_relaxed);
        return w - cursor.readPos > Capacity ? Capacity : w - cursor.readPos;
    }

private:
    struct Slot {
        std::atomic<uint64_t> stamp{ 0 }; /* the sample's number + 1; 0 while written */
        std::atomic<uint64_t> timeUs{ 0 };
        std::atomic<uint64_t> laneSeq{ 0 };
        std::atomic<uint64_t> idValue{ 0 }; /* the lane id << 32 | the float's bits */
        std::atomic<uint64_t> revFlags{ 0 }; /* the revision << 32 | the flags */
    };
    Slot slots[Capacity];
    std::atomic<uint64_t> written{ 0 };
};

class LaneClock
{
public:
    /* a firmware stamp (micros(), up to 35 minutes either side of now) as
     * CLOCK_MONOTONIC us; the producer's thread only */
    uint64_t monotonicOf(uint32_t stampUs)
    {
        const uint32_t fw = micros();
        timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const uint64_t now = (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
        /* the offset's low 32 bits (all the arithmetic needs): the smallest
         * difference seen; a later reading is never earlier than the clock */
        const uint32_t offset = (uint32_t)now - fw;
        if (!known || (int32_t)(offset - origin) < 0) {
            origin = offset;
            known = true;
        }
        const int32_t age = (int32_t)((uint32_t)now - origin - stampUs);
        return (uint64_t)((int64_t)now - age);
    }

private:
    uint32_t origin = 0;
    bool known = false;
};
