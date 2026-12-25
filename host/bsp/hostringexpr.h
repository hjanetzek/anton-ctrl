/*
 * hostringexpr.h - N3 (API 28, docs/note-ids-plan.md "As built (N3)"): a
 * note's expression as its own record in zynthian's note rings, one MIDI 2.0
 * UMP message addressed by the record's id (zynring.h "Per-note
 * expression"), the tables the audio thread keeps for it. Fixed size, no
 * allocation, one thread each (the audio thread's).
 *
 *   - HostRingNotes: the ids whose note on a ring has carried (out: Anton's
 *     ring; in: the router's), each with its channel and key, ended once its
 *     note off came. An expression record follows its id's note on; a
 *     record for an id not there (none yet, or ended) is the consumer's to
 *     drop.
 *   - HostRingPending: out, the expressions of ids whose note on has not
 *     gone into the ring yet (a note on the host's transport is placed by
 *     its beat, a few frames after the time its expressions are placed by):
 *     the latest of each kind, until the note on (then right after it) or
 *     a deadline (then counted unmatched).
 */
#pragma once

#include "hostnotes.h"

#include <stddef.h>
#include <stdint.h>

/* HostExpr* (1-3) <-> zynring.h's ZYNRING_EXPR_* (0-2) */
static inline int hostExprToZynring(uint8_t kind)
{
    return (kind >= HostExprPitch && kind <= HostExprTimbre) ? (int)kind - HostExprPitch : -1;
}
static inline uint8_t hostExprFromZynring(int kind)
{
    return (kind >= 0 && kind <= 2) ? (uint8_t)(kind + HostExprPitch) : HostExprNone;
}

template <size_t N>
struct HostRingNotes {
    struct Note {
        uint32_t id = 0;
        uint32_t seq = 0;
        uint8_t channel = 0;
        uint8_t key = 0;
        bool ended = false;
    };
    Note notes[N];
    uint32_t seq = 0;
    uint64_t evicted = 0; /* sounding notes let go (the table full) */

    void clear(void)
    {
        for (Note &n : notes) {
            n = Note();
        }
        seq = 0;
    }

    Note *find(uint32_t id)
    {
        if (id == 0) {
            return nullptr;
        }
        for (Note &n : notes) {
            if (n.id == id) {
                return &n;
            }
        }
        return nullptr;
    }

    /* a note on of id (again: sounding again, its channel and key now) */
    void on(uint32_t id, uint8_t channel, uint8_t key)
    {
        if (id == 0) {
            return;
        }
        Note *n = find(id);
        if (!n) {
            Note *oldestEnded = nullptr, *oldest = nullptr;
            for (Note &x : notes) {
                if (x.id == 0) {
                    n = &x;
                    break;
                }
                if (x.ended && (!oldestEnded || (int32_t)(x.seq - oldestEnded->seq) < 0)) {
                    oldestEnded = &x;
                }
                if (!oldest || (int32_t)(x.seq - oldest->seq) < 0) {
                    oldest = &x;
                }
            }
            if (!n) {
                n = oldestEnded ? oldestEnded : oldest;
                if (!oldestEnded) {
                    evicted++;
                }
            }
        }
        n->id = id;
        n->seq = ++seq;
        n->channel = channel & 0x0F;
        n->key = key & 0x7F;
        n->ended = false;
    }

    void off(uint32_t id)
    {
        Note *n = find(id);
        if (n) {
            n->ended = true;
        }
    }

    /* All Sound Off, All Notes Off (and the mode messages) on channel */
    void channelOff(uint8_t channel)
    {
        for (Note &n : notes) {
            if (n.id && n.channel == (channel & 0x0F)) {
                n.ended = true;
            }
        }
    }

    void allOff(void)
    {
        for (Note &n : notes) {
            n.ended = true;
        }
    }

    /* a sounding note of id (its note on carried, its off not), else null */
    const Note *sounding(uint32_t id)
    {
        const Note *n = find(id);
        return (n && !n->ended) ? n : nullptr;
    }

    /* a note message (1-3 bytes) as the ring carries it, with its id */
    void message(const uint8_t *data, uint32_t length, uint32_t id)
    {
        if (length == 0) {
            return;
        }
        const uint8_t status = data[0];
        const uint8_t type = status & 0xF0;
        if (status == 0xFF) {
            allOff(); /* System Reset */
            return;
        }
        if (status >= 0xF0 || length < 3) {
            return;
        }
        if (type == 0x90 && data[2] > 0) {
            on(id, status & 0x0F, data[1]);
        } else if (type == 0x80 || type == 0x90) {
            off(id);
        } else if (type == 0xB0 && data[1] >= 120) {
            channelOff(status & 0x0F);
        }
    }
};

template <size_t N>
struct HostRingPending {
    struct Entry {
        uint32_t id = 0;
        uint8_t channel = 0;
        uint8_t key = 0;
        uint8_t kinds = 0; /* bit kind: a value waiting */
        float value[hostExprKinds] = {};
        uint64_t deadline = 0; /* frames run */
    };
    Entry entries[N];
    /* expressions kept (a new one, or the latest of its kind), those let go
     * without their note on (the deadline, the table full) */
    uint64_t kept = 0, unmatched = 0;

    void clear(void)
    {
        for (Entry &e : entries) {
            e = Entry();
        }
    }

    /* an expression of id waiting for its note on, until deadline */
    void keep(uint32_t id, uint8_t channel, uint8_t key, uint8_t kind, float value,
              uint64_t deadline)
    {
        if (id == 0 || kind == HostExprNone || kind >= hostExprKinds) {
            return;
        }
        Entry *slot = nullptr, *soonest = nullptr;
        for (Entry &e : entries) {
            if (e.id == id) {
                slot = &e;
                break;
            }
            if (!slot && e.id == 0) {
                slot = &e;
            }
            if (e.id && (!soonest || e.deadline < soonest->deadline)) {
                soonest = &e;
            }
        }
        if (!slot) {
            /* full: the one nearest its deadline let go */
            for (uint8_t k = 0; k < hostExprKinds; k++) {
                if (soonest->kinds & (1u << k)) {
                    unmatched++;
                }
            }
            *soonest = Entry();
            slot = soonest;
        }
        if (slot->id != id) {
            *slot = Entry();
            slot->id = id;
        }
        slot->channel = channel;
        slot->key = key;
        slot->kinds |= (uint8_t)(1u << kind);
        slot->value[kind] = value;
        slot->deadline = deadline;
        kept++;
    }

    /* the waiting expressions of id, given to send(kind, value) in kind
     * order and forgotten; how many */
    template <typename F>
    int take(uint32_t id, F send)
    {
        if (id == 0) {
            return 0;
        }
        for (Entry &e : entries) {
            if (e.id != id) {
                continue;
            }
            int n = 0;
            const Entry was = e;
            e = Entry();
            for (uint8_t k = HostExprPitch; k < hostExprKinds; k++) {
                if (was.kinds & (1u << k)) {
                    send(k, was.value[k]);
                    n++;
                }
            }
            return n;
        }
        return 0;
    }

    /* those whose deadline has passed (now: frames run) let go, counted */
    void expire(uint64_t now)
    {
        for (Entry &e : entries) {
            if (e.id && e.deadline < now) {
                for (uint8_t k = 0; k < hostExprKinds; k++) {
                    if (e.kinds & (1u << k)) {
                        unmatched++;
                    }
                }
                e = Entry();
            }
        }
    }

    bool any(void) const
    {
        for (const Entry &e : entries) {
            if (e.id) {
                return true;
            }
        }
        return false;
    }
};
