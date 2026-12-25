/*
 * hostfollow.h - native parent following (API 27; docs/note-ids-plan.md "As
 * built: parents followed", docs/modulation.md "Parents followed"): the
 * expressions of a note that came in (its parent: an arpeggiator's held
 * note) passed on to the notes made from it while they sound, by the audio
 * thread, at the parent's frames. Fixed size, no allocation, no lock: one
 * thread (the cycle of a source, MidiCycle::cycle).
 *
 * The table: hostFollowParents parents (the notes that came in: their ids,
 * as the input stage gave them, and their latest pitch, pressure and
 * timbre), each with up to hostFollowChildren sounding children (the notes
 * the source sends with that parent and a follow option: each one's
 * outputs, its channel and key there, the kinds it follows, its amount, its
 * own latest values). A parent comes with its note on (or its first
 * expression), ends with its note off, and is let go once its children
 * have ended too; full, the oldest ended parent without children goes,
 * else the oldest ended, else the oldest (counted). A child beyond 16 is
 * not followed (counted).
 *
 * Per cycle: the input stage hands the parents' expressions in at their
 * frames (inputExpression: kept for the cycle, in frame order); each
 * output's placing then passes them on in frame order with the messages
 * it places (apply): each child following that kind on that output gets
 * the parent's value at the parent's frame. A child's note on (childOn)
 * takes its parent's values as they are at its frame, sent right after it.
 * At the end of the cycle (endCycle) the parents' values are the cycle's
 * last.
 *
 * A parent's end (its note off's time on the firmware's timeline, the time
 * the input stage gives it: inputNoteOff) is kept in two places: the
 * parent's slot, which stays (with its values) until the outputs' time has
 * passed it by hostFollowHoldUs, so a child made before the end that is
 * placed after the input stage took the note off (a firmware period or two
 * later: the firmware path's latency) still gets its starting values; and
 * a ring of the latest hostFollowEnded ended parents (endedAt), from which
 * the outputs' placing drops a child made "during the parent's life" whose
 * note on comes at or after its parent's end (docs/note-ids-plan.md "As
 * built: children after their parent's end").
 *
 * Channel-wide expression (API 28): a parent belongs to a group, given
 * with its note on: its input's MPE zone (a member channel's note, or one
 * on the zone's master channel) or, the input not MPE there, its plain
 * channel (port and channel: hostFollowGroup). The input stage hands in a
 * group's channel-wide values at their frames (inputWide: a zone master's
 * bend, pressure and CC 74, MPE 1.0: the whole zone's; a plain channel's),
 * kept per group (hostFollowGroups, the oldest let go when full, counted)
 * across cycles as a channel's state is. A parent's value of a kind is
 * then: pitch its own per-note pitch plus its group's bend (semitones, each
 * 0 when there is none); pressure and timbre its own per-note value once it
 * has one, else its group's. A group's value passes on to every child of
 * every parent in the group at its frame, and starting values include it.
 *
 * Combining with a child's own expression (a per-note envelope on the
 * notes out, API 26): pitch adds (the parent's bend in semitones, times the
 * amount, on top of the child's own pitch); pressure and timbre are the
 * child's own once it has one, else the parent's times the amount.
 */
#pragma once

#include "hostnotes.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const int hostFollowParents = 16;
static const int hostFollowChildren = 16;
static const int hostFollowOutputs = 8;
/* the follow bits (MidiNoteMeta::follow): 1 << kind */
static const uint8_t hostFollowAll = (1u << HostExprPitch) | (1u << HostExprPressure)
                                     | (1u << HostExprTimbre);
/* a cycle's parent expressions kept (more: the rest not followed, counted) */
static const int hostFollowEvents = 256;
/* own values seen for notes not (yet) children: kept for their note on */
static const int hostFollowRecent = 32;
/* the ended parents remembered (their ids and end times) */
static const int hostFollowEnded = 64;
/* an ended parent's slot (its values) kept this long past its end on the
 * outputs' timeline (a child made before the end and placed late) */
static const uint64_t hostFollowHoldUs = 20000;
/* the groups (zones, plain channels) whose channel-wide values are kept */
static const int hostFollowGroups = 16;

/* a group's key: input port (0-) and group there (hostmpe.h's: a plain
 * channel 0-15, 16 the lower zone, 17 the upper); 0 none */
static inline uint16_t hostFollowGroup(uint8_t port, uint8_t group)
{
    return (uint16_t)(1 + (unsigned)port * 18u + (group < 18 ? group : 17));
}

/* the frame of the cycle (frame 0 at cycleStart - latency on the firmware's
 * timeline, as MidiCycle places what the firmware sent) that a message the
 * firmware sends at us lands on: the nearest (negative: an earlier cycle's) */
static inline int64_t hostFollowFrameOf(uint64_t us, uint64_t cycleStart, uint64_t latency,
                                        uint32_t rate)
{
    return (int64_t)floor(((double)((int64_t)(us + latency) - (int64_t)cycleStart) * rate) / 1e6
                          + 0.5);
}

struct HostFollow {
    static const uint8_t none = 0xFF;

    struct Child {
        uint32_t id = 0;
        uint8_t port[hostFollowOutputs]; /* the port it was sent on, per output (none: not there) */
        uint8_t channel = 0, key = 0;
        uint8_t follow = 0; /* bits 1 << kind */
        uint8_t own = 0;    /* bits: the kinds it has a value of its own of */
        float amount = 1;
        float ownValue[hostExprKinds] = {};
    };

    struct Parent {
        bool used = false;
        bool sounding = false;
        uint32_t id = 0;
        uint32_t seq = 0;
        uint16_t group = 0; /* its group (hostFollowGroup; 0 none) */
        uint8_t has = 0; /* bits: the kinds it has a value of */
        uint64_t endUs = 0; /* ended (not sounding): its note off's time */
        float value[hostExprKinds] = {};
        uint8_t count = 0;
        Child children[hostFollowChildren];
    };

    /* a parent's per-note expression (parent its slot, group none), or a
     * group's channel-wide one (parent none, group its slot, key its key) */
    struct Event {
        uint32_t frame;
        uint32_t id;
        uint8_t parent;
        uint8_t kind;
        float value;
        uint8_t group;
        uint16_t key;
    };

    struct Group {
        uint16_t key = 0; /* 0: unused */
        uint8_t has = 0;
        uint32_t seq = 0;
        float value[hostExprKinds] = {};
    };

    struct Recent {
        uint32_t id;
        uint8_t kind;
        float value;
    };

    struct Ended {
        uint32_t id;
        uint64_t endUs;
    };

    Parent parents[hostFollowParents];
    uint32_t seq = 0;
    Event events[hostFollowEvents];
    int eventCount = 0;
    int next[hostFollowOutputs] = {}; /* each output's events passed on so far */
    Recent recent[hostFollowRecent] = {};
    int recentNext = 0;
    Ended ended[hostFollowEnded] = {};
    int endedNext = 0;
    Group groups[hostFollowGroups];
    uint32_t groupSeq = 0;

    /* counts: parents taken in, of them evicted while sounding or with
     * children; children followed, refused (16 sounding); starting values
     * sent; parent expressions passed on to children (each child and
     * output one); a cycle's expressions beyond the table */
    uint64_t parentsIn = 0, evicted = 0, childrenIn = 0, full = 0, starts = 0, passed = 0,
             overflow = 0;
    /* (API 28) channel-wide expressions taken in; groups let go (full) */
    uint64_t widesIn = 0, groupsEvicted = 0;

    void clear(void)
    {
        for (Parent &p : parents) {
            p.used = false;
            p.count = 0;
        }
        eventCount = 0;
        memset(next, 0, sizeof next);
        memset(recent, 0, sizeof recent);
        memset(ended, 0, sizeof ended);
        endedNext = 0;
        for (Group &g : groups) {
            g = Group();
        }
    }

    int findGroup(uint16_t key) const
    {
        for (int g = 0; key && g < hostFollowGroups; g++) {
            if (groups[g].key == key) {
                return g;
            }
        }
        return -1;
    }

    int find(uint32_t id) const
    {
        for (int i = 0; id && i < hostFollowParents; i++) {
            if (parents[i].used && parents[i].id == id) {
                return i;
            }
        }
        return -1;
    }

    /* --- the input stage --- */

    void beginCycle(void)
    {
        eventCount = 0;
        memset(next, 0, sizeof next);
    }

    /* a note on that came in: a parent (its values afresh) of group
     * (hostFollowGroup; 0 none) */
    int inputNoteOn(uint32_t id, uint16_t group = 0)
    {
        if (id == 0) {
            return -1;
        }
        /* (an id that comes again: not ended) */
        for (Ended &e : ended) {
            if (e.id == id) {
                e.id = 0;
            }
        }
        int i = find(id);
        if (i >= 0) {
            parents[i].sounding = true;
            if (group) {
                parents[i].group = group;
            }
            return i;
        }
        int slot = -1, idle = -1, ended = -1, oldest = -1;
        for (int k = 0; k < hostFollowParents; k++) {
            const Parent &p = parents[k];
            if (!p.used) {
                slot = k;
                break;
            }
            auto older = [&](int other) {
                return other < 0 || (int32_t)(p.seq - parents[other].seq) < 0;
            };
            if (!p.sounding && p.count == 0 && older(idle)) {
                idle = k;
            }
            if (!p.sounding && older(ended)) {
                ended = k;
            }
            if (older(oldest)) {
                oldest = k;
            }
        }
        if (slot < 0) {
            slot = idle >= 0 ? idle : ended >= 0 ? ended : oldest;
            if (idle < 0) {
                evicted++;
            }
        }
        Parent &p = parents[slot];
        p.used = true;
        p.sounding = true;
        p.id = id;
        p.seq = ++seq;
        p.group = group;
        p.has = 0;
        p.count = 0;
        parentsIn++;
        return slot;
    }

    /* its note off came in, at endUs on the firmware's timeline (the time
     * the input stage gives the message): ended, remembered; its slot let
     * go at a cycle's end once its children have ended and the outputs'
     * time has passed endUs by hostFollowHoldUs */
    void inputNoteOff(uint32_t id, uint64_t endUs)
    {
        if (id == 0) {
            return;
        }
        const int i = find(id);
        if (i >= 0 && parents[i].sounding) {
            parents[i].sounding = false;
            parents[i].endUs = endUs;
        }
        for (const Ended &e : ended) {
            if (e.id == id) {
                return; /* (the first note off ends it) */
            }
        }
        ended[endedNext] = { id, endUs };
        endedNext = (endedNext + 1) % hostFollowEnded;
    }

    /* a note on made from parent (with flags: its record's) whose own
     * frame in the cycle is frame: whether it comes at or after its
     * parent's end ("during the parent's life" only: a REPLAY child plays
     * after its parent by design), not to be placed. The parent's end is
     * the frame its note off's time lands on (hostFollowFrameOf): what the
     * firmware sent before it comes before */
    bool afterEnd(uint32_t parent, uint8_t flags, int64_t frame, uint64_t cycleStart,
                  uint64_t latency, uint32_t rate) const
    {
        uint64_t endUs = 0;
        if (!parent || (flags & hostNoteFlagReplay) || !endedAt(parent, endUs)) {
            return false;
        }
        return frame >= hostFollowFrameOf(endUs, cycleStart, latency, rate);
    }

    /* whether parent id has ended, and when (its note off's time) */
    bool endedAt(uint32_t id, uint64_t &endUs) const
    {
        for (int i = 0; id && i < hostFollowEnded; i++) {
            if (ended[i].id == id) {
                endUs = ended[i].endUs;
                return true;
            }
        }
        return false;
    }

    /* an expression of a note that came in, at frame of the cycle */
    void inputExpression(uint32_t frame, uint32_t id, uint8_t kind, float value)
    {
        if (id == 0 || kind == HostExprNone || kind >= hostExprKinds) {
            return;
        }
        int i = find(id);
        if (i < 0) {
            /* (its note on came before: a parent from now on) */
            i = inputNoteOn(id);
        }
        if (eventCount >= hostFollowEvents) {
            overflow++;
            return;
        }
        events[eventCount++] = { frame, id, (uint8_t)i, kind, value, none, 0 };
    }

    /* a channel-wide expression of group (hostFollowGroup) at frame of the
     * cycle: a zone master's (the zone's) or a plain channel's */
    void inputWide(uint32_t frame, uint16_t group, uint8_t kind, float value)
    {
        if (!group || kind == HostExprNone || kind >= hostExprKinds) {
            return;
        }
        int g = findGroup(group);
        if (g < 0) {
            int oldest = 0;
            for (int k = 0; k < hostFollowGroups; k++) {
                if (!groups[k].key) {
                    g = k;
                    break;
                }
                if ((int32_t)(groups[k].seq - groups[oldest].seq) < 0) {
                    oldest = k;
                }
            }
            if (g < 0) {
                g = oldest;
                groupsEvicted++;
            }
            groups[g] = Group();
            groups[g].key = group;
        }
        groups[g].seq = ++groupSeq;
        widesIn++;
        if (eventCount >= hostFollowEvents) {
            overflow++;
            return;
        }
        events[eventCount++] = { frame, 0, none, kind, value, (uint8_t)g, group };
    }

    /* --- the outputs' placing --- */

    /* group's channel-wide value of kind as it is at frame (as valueAt) */
    bool groupAt(uint16_t key, uint8_t kind, uint32_t frame, float &out) const
    {
        const int g = findGroup(key);
        if (g < 0) {
            return false;
        }
        for (int e = eventCount - 1; e >= 0; e--) {
            const Event &ev = events[e];
            if (ev.parent == none && ev.group == g && ev.key == key && ev.kind == kind
                && ev.frame <= frame) {
                out = ev.value;
                return true;
            }
        }
        if (groups[g].has & (1u << kind)) {
            out = groups[g].value[kind];
            return true;
        }
        return false;
    }

    /* parent i's value of kind at frame with its group's channel-wide one:
     * pitch the two added, pressure and timbre its own, else its group's;
     * false: neither */
    bool effectiveAt(int i, uint8_t kind, uint32_t frame, float &out) const
    {
        float own = 0, wide = 0;
        const bool hasOwn = valueAt(i, kind, frame, own);
        if (hasOwn && kind != HostExprPitch) {
            out = own;
            return true;
        }
        const bool hasWide = groupAt(parents[i].group, kind, frame, wide);
        if (!hasOwn && !hasWide) {
            return false;
        }
        out = (hasOwn ? own : 0.0f) + (hasWide ? wide : 0.0f);
        return true;
    }

    /* the parent's value of kind as it is at frame (this cycle's
     * expressions up to it, else the last cycle's); false: none */
    bool valueAt(int i, uint8_t kind, uint32_t frame, float &out) const
    {
        const Parent &p = parents[i];
        for (int e = eventCount - 1; e >= 0; e--) {
            const Event &ev = events[e];
            if (ev.parent == i && ev.id == p.id && ev.kind == kind && ev.frame <= frame) {
                out = ev.value;
                return true;
            }
        }
        if (p.has & (1u << kind)) {
            out = p.value[kind];
            return true;
        }
        return false;
    }

    /* what a child of parent i sends for kind given the parent's value pv
     * (false: nothing, its own value stands) */
    static bool combine(const Child &c, uint8_t kind, float pv, float &out)
    {
        const uint8_t bit = (uint8_t)(1u << kind);
        if (!(c.follow & bit)) {
            return false;
        }
        if (kind == HostExprPitch) {
            out = ((c.own & bit) ? c.ownValue[kind] : 0.0f) + pv * c.amount;
            return true;
        }
        if (c.own & bit) {
            return false;
        }
        float v = pv * c.amount;
        out = v < 0 ? 0 : v > 1 ? 1 : v;
        return true;
    }

    /* output o's placing at frame: the parents' expressions up to it
     * passed on, each child there following its kind: send(port, id,
     * channel, key, kind, value, frame) */
    template <typename Send>
    void apply(int o, uint32_t frame, Send send)
    {
        if (o < 0 || o >= hostFollowOutputs) {
            return;
        }
        for (; next[o] < eventCount && events[next[o]].frame <= frame; next[o]++) {
            const Event &ev = events[next[o]];
            if (ev.parent == none) {
                /* a group's: every parent of it, its own value with it */
                for (int i = 0; ev.key && i < hostFollowParents; i++) {
                    const Parent &p = parents[i];
                    if (!p.used || p.group != ev.key || p.count == 0) {
                        continue;
                    }
                    float own = 0, pv = ev.value;
                    const bool hasOwn = valueAt(i, ev.kind, ev.frame, own);
                    if (ev.kind == HostExprPitch) {
                        pv += hasOwn ? own : 0.0f;
                    } else if (hasOwn) {
                        continue; /* (its own per-note value stands) */
                    }
                    passOn(o, p, ev.kind, pv, ev.frame, send);
                }
                continue;
            }
            Parent &p = parents[ev.parent];
            if (!p.used || p.id != ev.id) {
                continue;
            }
            float pv = ev.value, wide;
            if (ev.kind == HostExprPitch && groupAt(p.group, ev.kind, ev.frame, wide)) {
                pv += wide;
            }
            passOn(o, p, ev.kind, pv, ev.frame, send);
        }
    }

    /* parent p's value pv of kind at frame to its children on output o */
    template <typename Send>
    void passOn(int o, const Parent &p, uint8_t kind, float pv, uint32_t frame, Send &send)
    {
        for (int k = 0; k < p.count; k++) {
            const Child &c = p.children[k];
            float v;
            if (c.port[o] != none && combine(c, kind, pv, v)) {
                passed++;
                send(c.port[o], c.id, c.channel, c.key, kind, v, frame);
            }
        }
    }

    /* the rest of the cycle's expressions on output o (its last frame) */
    template <typename Send>
    void applyAll(int o, Send send)
    {
        apply(o, 0xFFFFFFFFu, send);
    }

    /* a note on placed on output o (sent on port, channel 0-15, key) made
     * from parent following kinds (bits) by amount: a child; its parent's
     * values at frame sent after it (send as for apply) */
    template <typename Send>
    void childOn(int o, uint32_t parent, uint32_t id, uint8_t port, uint8_t channel, uint8_t key,
                 uint8_t follow, float amount, uint32_t frame, Send send)
    {
        follow &= hostFollowAll;
        if (o < 0 || o >= hostFollowOutputs || !id || !follow) {
            return;
        }
        const int i = find(parent);
        if (i < 0) {
            return;
        }
        Parent &p = parents[i];
        Child *c = nullptr;
        for (int k = 0; k < p.count; k++) {
            if (p.children[k].id == id) {
                c = &p.children[k];
            }
        }
        if (!c) {
            if (p.count >= hostFollowChildren) {
                full++;
                return;
            }
            c = &p.children[p.count++];
            *c = Child();
            memset(c->port, none, sizeof c->port);
            c->id = id;
            c->follow = follow;
            c->amount = amount < 0 ? 0 : amount > 1 ? 1 : amount;
            /* its own values that came before its note on */
            for (const Recent &r : recent) {
                if (r.id == id && r.kind != HostExprNone && r.kind < hostExprKinds) {
                    c->own |= (uint8_t)(1u << r.kind);
                    c->ownValue[r.kind] = r.value;
                }
            }
            childrenIn++;
        }
        c->port[o] = port;
        c->channel = channel & 0x0F;
        c->key = key & 0x7F;
        for (uint8_t kind = HostExprPitch; kind < hostExprKinds; kind++) {
            float pv, v;
            if (effectiveAt(i, kind, frame, pv) && combine(*c, kind, pv, v)) {
                starts++;
                send(port, id, c->channel, c->key, kind, v, frame);
            }
        }
    }

    /* a note off of id on output o: the child ended there */
    void childOff(int o, uint32_t id)
    {
        if (o < 0 || o >= hostFollowOutputs || !id) {
            return;
        }
        for (Parent &p : parents) {
            if (!p.used) {
                continue;
            }
            for (int k = 0; k < p.count; k++) {
                Child &c = p.children[k];
                if (c.id != id) {
                    continue;
                }
                c.port[o] = none;
                bool anywhere = false;
                for (uint8_t q : c.port) {
                    anywhere = anywhere || q != none;
                }
                if (!anywhere) {
                    p.children[k] = p.children[--p.count];
                }
                return;
            }
        }
    }

    /* the child's own expression (its sender's: a per-note envelope) of
     * kind placed at frame: what goes out (pitch: the parent's added) */
    float own(uint32_t id, uint8_t kind, float value, uint32_t frame)
    {
        if (!id || kind == HostExprNone || kind >= hostExprKinds) {
            return value;
        }
        for (int i = 0; i < hostFollowParents; i++) {
            Parent &p = parents[i];
            if (!p.used) {
                continue;
            }
            for (int k = 0; k < p.count; k++) {
                Child &c = p.children[k];
                if (c.id != id) {
                    continue;
                }
                const uint8_t bit = (uint8_t)(1u << kind);
                c.own |= bit;
                c.ownValue[kind] = value;
                float pv;
                if (kind == HostExprPitch && (c.follow & bit) && effectiveAt(i, kind, frame, pv)) {
                    return value + pv * c.amount;
                }
                return value;
            }
        }
        /* not a child (yet): kept for its note on */
        recent[recentNext] = { id, kind, value };
        recentNext = (recentNext + 1) % hostFollowRecent;
        return value;
    }

    /* the cycle's end (nowUs: the outputs' time at its end, on the
     * firmware's timeline): the parents' values its last, the ended ones
     * without children let go once nowUs has passed their end by
     * hostFollowHoldUs */
    void endCycle(uint64_t nowUs)
    {
        for (int e = 0; e < eventCount; e++) {
            const Event &ev = events[e];
            if (ev.parent == none) {
                Group &g = groups[ev.group];
                if (g.key == ev.key) {
                    g.value[ev.kind] = ev.value;
                    g.has |= (uint8_t)(1u << ev.kind);
                }
                continue;
            }
            Parent &p = parents[ev.parent];
            if (p.used && p.id == ev.id) {
                p.value[ev.kind] = ev.value;
                p.has |= (uint8_t)(1u << ev.kind);
            }
        }
        eventCount = 0;
        memset(next, 0, sizeof next);
        for (Parent &p : parents) {
            if (p.used && !p.sounding && p.count == 0 && nowUs >= p.endUs + hostFollowHoldUs) {
                p.used = false;
            }
        }
    }

    int sounding(void) const
    {
        int n = 0;
        for (const Parent &p : parents) {
            n += p.used ? 1 : 0;
        }
        return n;
    }
    int childrenNow(void) const
    {
        int n = 0;
        for (const Parent &p : parents) {
            n += p.used ? p.count : 0;
        }
        return n;
    }
};
