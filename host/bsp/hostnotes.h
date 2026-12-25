/*
 * hostnotes.h - note ids and per-note expression on the host
 * (docs/mpe-plan.md A1, A2; docs/note-ids-plan.md §3).
 *
 * A note's id is zynthian's (zynring.h, the note-ids design §2): origin << 28
 * | counter, bit 31 clear, counter not 0; Anton's origin is 4. The counter's
 * bit 27 says who gave it: clear, the firmware thread at a send (the
 * outputs: hostNoteIdOut), set, the input stage (an audio thread or the
 * firmware's delivery: hostNoteIdIn, a stand-in until N2 reads the ids
 * zynthian gives). So the two never collide and need no lock between them.
 *
 * HostNoteTable: the notes sounding in one stream, a FIFO per (group,
 * channel, key) (zynthian's rule: a note off ends the oldest sounding note
 * of its key; poly pressure belongs to the newest). Fixed size, no
 * allocation, no lock: one thread per table (the audio thread's input
 * stage, the firmware thread's output side). Full: the oldest entry goes.
 *
 * The plain decoder (hostNoteDecodePlain): a note on a new id, a note off
 * its key's oldest, poly pressure the newest's id and a pressure
 * expression (value / 127); All Notes Off and All Sound Off end the
 * channel's notes. Everything else carries no id.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* the origin of Anton's ids (zynring.h ZYNRING_ID_ANTON) */
static const uint32_t hostNoteOrigin = 4;
static const uint32_t hostNoteCounterMask = 0x0FFFFFFFu;
/* the counter's bit of the input stage's ids */
static const uint32_t hostNoteInputBit = 0x08000000u;

/* the expression kinds (docs/mpe-plan.md A1): pitch in semitones (off the
 * note's key), pressure and timbre 0..1 */
enum : uint8_t {
    HostExprNone = 0,
    HostExprPitch = 1,
    HostExprPressure = 2,
    HostExprTimbre = 3,
};
static const int hostExprKinds = 4;

/* the flags of a note's record (zynring_midi's, REPLAY among them); MPE
 * and MASTER: the router's marks of an MPE device's message (a member
 * channel's, a zone master's) */
static const uint8_t hostNoteFlagMpe = 0x01;
static const uint8_t hostNoteFlagMaster = 0x02;
static const uint8_t hostNoteFlagDerived = 0x04;
static const uint8_t hostNoteFlagStandin = 0x08;
static const uint8_t hostNoteFlagReplay = 0x20;

/* "pitch", "pressure", "timbre" (nullptr for none); and back (0 none) */
static inline const char *hostExprName(uint8_t kind)
{
    switch (kind) {
        case HostExprPitch:
            return "pitch";
        case HostExprPressure:
            return "pressure";
        case HostExprTimbre:
            return "timbre";
        default:
            return nullptr;
    }
}

template <size_t N>
struct HostNoteTable {
    struct Entry {
        uint32_t id = 0;
        uint32_t seq = 0;
        uint16_t group = 0;
        uint8_t channel = 0; /* 0-15 */
        uint8_t key = 0;
        bool used = false;
    };
    Entry entries[N];
    uint32_t seq = 0;
    uint64_t evicted = 0;

    void clear(void)
    {
        for (Entry &e : entries) {
            e.used = false;
        }
    }

    /* a note on: id sounding on (group, channel, key) */
    void on(uint16_t group, uint8_t channel, uint8_t key, uint32_t id)
    {
        Entry *slot = nullptr;
        Entry *oldest = nullptr;
        for (Entry &e : entries) {
            if (!e.used) {
                slot = &e;
                break;
            }
            if (!oldest || (int32_t)(e.seq - oldest->seq) < 0) {
                oldest = &e;
            }
        }
        if (!slot) {
            slot = oldest;
            evicted++;
        }
        slot->used = true;
        slot->id = id;
        slot->seq = ++seq;
        slot->group = group;
        slot->channel = channel;
        slot->key = key;
    }

    Entry *find(uint16_t group, uint8_t channel, uint8_t key, bool newest)
    {
        Entry *best = nullptr;
        for (Entry &e : entries) {
            if (e.used && e.group == group && e.channel == channel && e.key == key
                && (!best || (newest ? (int32_t)(e.seq - best->seq) > 0
                                     : (int32_t)(e.seq - best->seq) < 0))) {
                best = &e;
            }
        }
        return best;
    }

    /* a note off: the oldest note sounding on its key ended, its id (0:
     * none) */
    uint32_t off(uint16_t group, uint8_t channel, uint8_t key)
    {
        Entry *e = find(group, channel, key, false);
        if (!e) {
            return 0;
        }
        e->used = false;
        return e->id;
    }

    /* a note off for a given id (its sender knows it): that note ended if it
     * sounds on the key, else the key's oldest; the id ended */
    uint32_t offId(uint16_t group, uint8_t channel, uint8_t key, uint32_t id)
    {
        for (Entry &e : entries) {
            if (e.used && e.id == id && e.group == group && e.channel == channel && e.key == key) {
                e.used = false;
                return id;
            }
        }
        return off(group, channel, key);
    }

    /* poly pressure: the newest note sounding on the key, 0 none */
    uint32_t newest(uint16_t group, uint8_t channel, uint8_t key)
    {
        Entry *e = find(group, channel, key, true);
        return e ? e->id : 0;
    }

    /* All Notes Off, All Sound Off: the channel's notes ended */
    void endChannel(uint16_t group, uint8_t channel)
    {
        for (Entry &e : entries) {
            if (e.used && e.group == group && e.channel == channel) {
                e.used = false;
            }
        }
    }

    size_t sounding(void) const
    {
        size_t n = 0;
        for (const Entry &e : entries) {
            n += e.used ? 1 : 0;
        }
        return n;
    }
};

/* what the plain decoder made of a message */
struct HostNoteDecoded {
    uint32_t id = 0;     /* the note's id, 0 none */
    uint8_t kind = 0;    /* an expression it carries (HostExpr*), 0 none */
    float value = 0;     /* the expression's value */
};

/* the plain decoder: ids for a message on group (an input port) from the
 * table, new ones from next() */
template <size_t N, typename Next>
HostNoteDecoded hostNoteDecodePlain(HostNoteTable<N> &table, uint16_t group, const uint8_t *data,
                                    size_t length, Next next)
{
    HostNoteDecoded out;
    if (length < 3 || data[0] < 0x80 || data[0] >= 0xF0) {
        return out;
    }
    const uint8_t type = data[0] & 0xF0;
    const uint8_t channel = data[0] & 0x0F;
    const uint8_t key = data[1] & 0x7F;
    if (type == 0x90 && data[2] > 0) {
        out.id = next();
        table.on(group, channel, key, out.id);
    } else if (type == 0x80 || type == 0x90) {
        out.id = table.off(group, channel, key);
    } else if (type == 0xA0) {
        out.id = table.newest(group, channel, key);
        if (out.id) {
            out.kind = HostExprPressure;
            out.value = (float)(data[2] & 0x7F) / 127.0f;
        }
    } else if (type == 0xB0 && (key == 123 || key == 120)) {
        table.endChannel(group, channel);
    }
    return out;
}

/*
 * HostIdDedupe (API 27, docs/note-ids-plan.md "As built: one note on per
 * id"): zynthian's contract on a stream of ids (the note ring, an MPE
 * encoder's voices) is one note on per id. One input note the firmware's
 * router forwards to two outputs that both feed the chain (a port map
 * routing usbhost1 to "chain" as well as midi1), or a preset's send on all
 * interfaces reaching two such outputs, arrives on one output twice with
 * the same id. Per output: a note on whose id is already known there is a
 * copy (dropped), and so is each note off of that id after the first (the
 * copy's); an expression the same (id, kind, value) as the last one placed
 * for that id within a millisecond (window frames) is the copy's
 * (dropped). Notes without an id pass. Fixed size; an id is kept after its
 * note off (a late copy's on and off are still dropped) until its entry is
 * reused: the oldest done one first, else the oldest (evicted). One thread
 * (the audio thread's placing).
 */
template <size_t N>
struct HostIdDedupe {
    struct Entry {
        uint32_t id = 0;
        uint32_t seq = 0;
        uint16_t ons = 0;
        uint16_t offs = 0;
        uint64_t exprFrame[hostExprKinds] = {};
        float exprValue[hostExprKinds] = {};
        uint8_t exprSeen = 0;
    };
    Entry entries[N];
    uint32_t seq = 0;
    /* the copies dropped, entries reused while their note sounded */
    uint64_t ons = 0, offs = 0, expressions = 0, evicted = 0;

    void clear(void)
    {
        for (Entry &e : entries) {
            e = Entry();
        }
    }

    Entry *find(uint32_t id)
    {
        for (Entry &e : entries) {
            if (e.id == id) {
                return &e;
            }
        }
        return nullptr;
    }

    /* a note on of id: true to place it, false a copy */
    bool noteOn(uint32_t id)
    {
        if (id == 0) {
            return true;
        }
        Entry *e = find(id);
        if (e) {
            e->ons++;
            e->seq = ++seq;
            ons++;
            return false;
        }
        Entry *slot = nullptr;
        Entry *oldestDone = nullptr;
        Entry *oldest = nullptr;
        for (Entry &x : entries) {
            if (x.id == 0) {
                slot = &x;
                break;
            }
            if (x.offs >= x.ons && (!oldestDone || (int32_t)(x.seq - oldestDone->seq) < 0)) {
                oldestDone = &x;
            }
            if (!oldest || (int32_t)(x.seq - oldest->seq) < 0) {
                oldest = &x;
            }
        }
        if (!slot) {
            slot = oldestDone ? oldestDone : oldest;
            if (!oldestDone) {
                evicted++;
            }
        }
        *slot = Entry();
        slot->id = id;
        slot->ons = 1;
        slot->seq = ++seq;
        return true;
    }

    /* a note off of id: true to place it (the first), false a copy's */
    bool noteOff(uint32_t id)
    {
        if (id == 0) {
            return true;
        }
        Entry *e = find(id);
        if (!e) {
            return true;
        }
        e->offs++;
        if (e->offs == 1) {
            return true;
        }
        offs++;
        return false;
    }

    /* a note message noteOn/noteOff said to place that could not be placed
     * (no room in the output buffer: it is tried again next cycle): undone,
     * so the retry is not taken for a copy */
    void unplaced(uint32_t id, bool on)
    {
        Entry *e = id ? find(id) : nullptr;
        if (!e) {
            return;
        }
        if (on) {
            if (e->ons == 1 && e->offs == 0) {
                *e = Entry();
            } else if (e->ons > 0) {
                e->ons--;
            }
        } else if (e->offs > 0) {
            e->offs--;
        }
    }

    /* an expression of id at frame (a running count): true to place it */
    bool expression(uint32_t id, uint8_t kind, float value, uint64_t frame, uint64_t window)
    {
        if (id == 0 || kind == HostExprNone || kind >= hostExprKinds) {
            return true;
        }
        Entry *e = find(id);
        if (!e) {
            return true;
        }
        const uint8_t bit = (uint8_t)(1u << kind);
        if ((e->exprSeen & bit) && e->exprValue[kind] == value
            && frame - e->exprFrame[kind] <= window) {
            expressions++;
            return false;
        }
        e->exprSeen |= bit;
        e->exprValue[kind] = value;
        e->exprFrame[kind] = frame;
        return true;
    }
};
