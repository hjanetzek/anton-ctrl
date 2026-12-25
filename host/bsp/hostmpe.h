/*
 * hostmpe.h - MPE in and out on the host (docs/mpe-plan.md B2, B3), built on
 * zynthian's zynmpe (third_party/zynmpe, vendored byte for byte: mpe_zones,
 * mpe_decode, mpe_alloc, mpe_encode). Fixed size, no allocation, no lock:
 * each object belongs to one thread (an audio thread's input stage or output
 * placing, the firmware thread's delivery).
 *
 * HostMpeDecoder (B2): an input's zones (set, or learned from the device's
 * MCM) and its notes, fed every channel message of the input with the id
 * the input stage gave it (a note ring's record's, else the plain decoder's
 * stand-in: hostnotes.h, origin 4). A member channel's pitch bend, channel
 * pressure and CC 74 become an expression of the newest note sounding on
 * that channel (pitch in semitones over the channel's bend range, pressure
 * and timbre 0..1); a master channel's stay the channel's (zone-wide, no
 * note's); plain channels as before. zynmpe's readings as they are (MPE
 * 1.0): RPN 0 on a member channel sets the bend range of every member
 * channel of its zone (§2.4), All Notes Off / All Sound Off end their
 * channel's notes (a zone master's: the zone's), MPE_EV_ZONES says when an
 * MCM changed the zones.
 *
 * The router's marks (a note ring's record's flags, zynring.h
 * ZYNRING_MIDI_MPE, ZYNRING_MIDI_MASTER: the router knows its device): a
 * message flagged MASTER is its zone's master's (mpe_zones_mark: the zone
 * becomes known, 15 members or what the other zone leaves), one flagged MPE
 * a member channel's (the channel becomes a member, with the members' bend
 * range); both before the message is decoded, on top of the zones set or
 * learned, and even with decoding off: the marks win where they say
 * something. A channel keeps its role after (unflagged messages on it as
 * the zones are then); a reconfiguration sets the zones afresh.
 *
 * HostMpeEncoder (B3): an output's notes onto member channels of one zone
 * (lower: master channel 1, members 2..; upper: master 16, members 15
 * down: mpe_encode_set_zone), zynmpe's allocator (release tails, stealing)
 * and encoder (the MCM and RPN 0 setup on the zone's master, per-voice
 * bend, pressure, CC 74); the messages it makes
 * returned to the caller, who places them at the frame of what made them.
 */
#pragma once

#include "hostnotes.h"

#include "../../third_party/zynmpe/mpe_alloc.h"
#include "../../third_party/zynmpe/mpe_decode.h"
#include "../../third_party/zynmpe/mpe_encode.h"
#include "../../third_party/zynmpe/mpe_zones.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* --- settings: packed in a word, so that a thread hands them to another
 * with one atomic store --- */

/* an input's MPE decoding (the port map's inputs.ID.mpe) */
struct HostMpeInSettings {
    bool decode = true;   /* false: plain MIDI only (no zones, no learning) */
    bool learn = true;    /* an MCM on channel 1 or 16 sets its zone */
    uint8_t lower = 0;    /* the zones it starts with (member channels; 0 none) */
    uint8_t upper = 0;
    uint16_t memberCents = 4800; /* bend ranges in cents (48, 2 semitones) */
    uint16_t masterCents = 200;

    uint64_t pack(void) const
    {
        return (uint64_t)1 | (decode ? 2u : 0u) | (learn ? 4u : 0u) | ((uint64_t)(lower & 15) << 4)
               | ((uint64_t)(upper & 15) << 8) | ((uint64_t)(memberCents & 0x3FFF) << 12)
               | ((uint64_t)(masterCents & 0x3FFF) << 26);
    }
    static HostMpeInSettings unpack(uint64_t w)
    {
        HostMpeInSettings s;
        if (!(w & 1)) {
            return s; /* never set: the defaults */
        }
        s.decode = (w & 2) != 0;
        s.learn = (w & 4) != 0;
        s.lower = (uint8_t)((w >> 4) & 15);
        s.upper = (uint8_t)((w >> 8) & 15);
        s.memberCents = (uint16_t)((w >> 12) & 0x3FFF);
        s.masterCents = (uint16_t)((w >> 26) & 0x3FFF);
        return s;
    }
};

/* an output's MPE encoding (the port map's outputs.ID.mpe) */
struct HostMpeOutSettings {
    bool upper = false;        /* the upper zone (master 16), else the lower (master 1) */
    uint8_t members = 15;      /* member channels, the voices (1-15) */
    uint16_t memberCents = 4800; /* the members' bend range (cents, 0-9600) */
    uint16_t masterCents = 200;  /* the master's */
    bool sendBend = true;      /* RPN 0 after the MCM */
    bool choke = false;        /* CC 120 on a voice taken while it sounds */
    uint16_t releaseMs = 500;  /* a released voice's tail (0-60000) */

    uint64_t pack(void) const
    {
        return (uint64_t)1 | (upper ? 2u : 0u) | (sendBend ? 4u : 0u) | (choke ? 8u : 0u)
               | ((uint64_t)(members & 15) << 4) | ((uint64_t)(memberCents & 0x3FFF) << 8)
               | ((uint64_t)(masterCents & 0x3FFF) << 22) | ((uint64_t)releaseMs << 36);
    }
    static HostMpeOutSettings unpack(uint64_t w)
    {
        HostMpeOutSettings s;
        if (!(w & 1)) {
            return s;
        }
        s.upper = (w & 2) != 0;
        s.sendBend = (w & 4) != 0;
        s.choke = (w & 8) != 0;
        s.members = (uint8_t)((w >> 4) & 15);
        s.memberCents = (uint16_t)((w >> 8) & 0x3FFF);
        s.masterCents = (uint16_t)((w >> 22) & 0x3FFF);
        s.releaseMs = (uint16_t)((w >> 36) & 0xFFFF);
        if (s.members < 1) {
            s.members = 1;
        }
        return s;
    }
};

/* --- decoding (B2) --- */

/* a channel-wide expression (API 28, hostfollow.h): a zone master's bend,
 * pressure or CC 74 (MPE 1.0: the whole zone's), or a plain channel's; its
 * group (hostMpeGroupOf), kind (HostExpr*) and value (pitch in semitones
 * over that channel's bend range) */
struct HostMpeWide {
    uint8_t group;
    uint8_t kind;
    float value;
};
/* the groups: a plain channel 0-15, the lower zone, the upper */
static const uint8_t hostMpeGroupLower = 16;
static const uint8_t hostMpeGroupUpper = 17;
static const int hostMpeGroups = 18;
/* at most per message (CC 121: all three) */
static const int hostMpeMaxWide = 3;

struct HostMpeDecoder {
    mpe_decoder d;
    bool on = true;
    uint64_t applied = ~0ull;
    /* the expressions given notes, the zone changes learned, the channels
     * whose role a record's flags set (marked) */
    uint64_t expressions = 0, zoneChanges = 0, marked = 0;
    /* (API 28) the channel-wide expressions given (decode's wide) */
    uint64_t wides = 0;

    HostMpeDecoder()
    {
        configure(0);
    }

    /* the settings (HostMpeInSettings::pack; 0 the defaults); the notes
     * kept, the zones as the settings say */
    void configure(uint64_t word)
    {
        if (word == applied) {
            return;
        }
        const bool first = applied == ~0ull;
        applied = word;
        const HostMpeInSettings s = HostMpeInSettings::unpack(word);
        if (first) {
            mpe_decode_init(&d, MPE_DEC_NOTES, nullptr, hostNoteOrigin, s.masterCents / 100.0,
                            s.memberCents / 100.0);
        }
        on = s.decode;
        mpe_zones_set_ranges(&d.zones, s.masterCents / 100.0, s.memberCents / 100.0);
        d.zones.learn = (s.decode && s.learn) ? 1 : 0;
        mpe_zones_set(&d.zones, s.decode ? s.lower : 0, s.decode ? s.upper : 0);
    }

    void reset(void)
    {
        mpe_decode_reset(&d);
    }

    /* the zones as lower | upper << 8 */
    int zones(void) const
    {
        return mpe_zones_get(&d.zones);
    }

    /* the router's mark of a message on chan (0-15): its zone's master's
     * (master), else a member channel's */
    void mark(uint8_t chan, bool master)
    {
        chan &= 0x0F;
        const int role = mpe_zones_role(&d.zones, chan);
        if (master) {
            /* (MPE's masters are channels 1 and 16) */
            if (role != MPE_ROLE_MASTER && (chan == 0 || chan == 15)) {
                mpe_zones_mark(&d.zones, chan, 1);
                marked++;
            }
        } else if (role != MPE_ROLE_MEMBER) {
            /* (the router's word over a master the port map set) */
            d.zones.role[chan] = MPE_ROLE_MEMBER;
            d.zones.bend_range[chan] = d.zones.member_range;
            marked++;
        }
    }

    /* the group of a note or message on chan (0-15): its zone's (a member
     * or master channel: hostMpeGroupLower, hostMpeGroupUpper), else the
     * plain channel's own (0-15) */
    uint8_t groupOf(uint8_t chan) const
    {
        chan &= 0x0F;
        if (mpe_zones_role(&d.zones, chan) == MPE_ROLE_PLAIN) {
            return chan;
        }
        return mpe_zones_zone_of(&d.zones, chan) ? hostMpeGroupUpper : hostMpeGroupLower;
    }

    /* a channel message (1-3 bytes) of the input with its note's id (0
     * none) and its record's flags (0: none, or not from a ring): the
     * expression it gives a note (a member channel's bend, pressure, CC 74:
     * the newest note on the channel), its id, kind (HostExpr*) and value;
     * false none. wide (hostMpeMaxWide, may be null): the channel-wide
     * expressions it gives (a zone master's: its zone's; a plain
     * channel's: that channel's, with decoding off too), their number into
     * *wideCount */
    bool decode(const uint8_t *data, size_t length, uint32_t id, uint32_t *noteId, uint8_t *kind,
                float *value, uint8_t flags = 0, HostMpeWide *wide = nullptr,
                int *wideCount = nullptr)
    {
        if (wideCount) {
            *wideCount = 0;
        }
        if (length < 2 || data[0] < 0x80 || data[0] >= 0xF0) {
            return false;
        }
        const bool flagged = (flags & (hostNoteFlagMpe | hostNoteFlagMaster)) != 0;
        if (!on && !flagged && !wide) {
            return false;
        }
        const uint8_t type = data[0] & 0xF0;
        const uint8_t chan = data[0] & 0x0F;
        if (flagged) {
            mark(chan, (flags & hostNoteFlagMaster) != 0);
        }
        /* (decoding off: no zones, every channel plain; decoded for the
         * channels' own values and bend ranges only) */
        const bool member = (on || flagged) && mpe_zones_role(&d.zones, chan) == MPE_ROLE_MEMBER;
        mpe_event events[MPE_DEC_MAX_EVENTS];
        const int n = mpe_decode(&d, data, (uint32_t)length, id, events, nullptr);
        for (int i = 0; i < n; i++) {
            const mpe_event &e = events[i];
            if (e.kind == MPE_EV_ZONES && (e.changed & MPE_CC_ZONES)) {
                zoneChanges++;
            }
            const bool plain = e.kind == MPE_EV_EXPR
                               && mpe_zones_role(&d.zones, e.chan) == MPE_ROLE_PLAIN;
            if (wide && wideCount && *wideCount < hostMpeMaxWide
                && (e.kind == MPE_EV_MASTER || plain) && e.dim < 3) {
                HostMpeWide &w = wide[(*wideCount)++];
                w.group = e.kind == MPE_EV_MASTER
                              ? (e.zone ? hostMpeGroupUpper : hostMpeGroupLower)
                              : (uint8_t)(e.chan & 0x0F);
                w.kind = (uint8_t)(HostExprPitch + e.dim);
                w.value = (float)e.value;
                wides++;
            }
        }
        if (!member || (type != 0xE0 && type != 0xD0 && type != 0xB0)) {
            return false;
        }
        /* the channel's newest note's (the events come oldest first) */
        for (int i = n - 1; i >= 0; i--) {
            const mpe_event &e = events[i];
            if (e.kind == MPE_EV_NOTE_EXPR && !e.master && !e.on && e.chan == chan && e.id != 0) {
                *noteId = e.id;
                *kind = (uint8_t)(HostExprPitch + e.dim);
                *value = (float)e.value;
                expressions++;
                return true;
            }
        }
        return false;
    }
};

/* --- encoding (B3) --- */

/* the messages of one call at most (a note on stealing a voice: its off,
 * the resets, the choke and the on; the pedal lifted: two per voice; the
 * end; the setup) */
static const int hostMpeMaxMessages = MPE_ENC_MAX_SETUP_MSGS + 2 * ZM_ALLOC_MAX_VOICES + 8;

struct HostMpeEncoder {
    zm_allocator alloc;
    mpe_encoder enc;
    HostMpeOutSettings s;
    uint64_t applied = 0;
    bool active = false;
    uint32_t request = 0; /* the setup asked for (the encoder's served) */
    /* the frame each releasing voice's tail ends */
    uint64_t tailEnd[ZM_ALLOC_MAX_VOICES] = {};
    /* what each member channel has now (-1 unknown): bend (14 bits),
     * pressure, CC 74 */
    int sent[ZM_ALLOC_MAX_VOICES][3];
    /* counts (waited: expressions that came before their note's on and
     * went after it, parked) */
    uint64_t notes = 0, steals = 0, setups = 0, expressions = 0, unmatched = 0, ends = 0,
             freed = 0, waited = 0;
    /* an expression for a note whose on is not placed yet (a note placed by
     * its beat on the host's transport lands a few frames, at the
     * transport's start up to a cycle, after the time its expression was
     * made for): kept, the latest of each kind, until the note's on (then
     * after it) or parkFrames (then unmatched) (API 26) */
    struct Parked {
        bool used;
        uint8_t kind;
        uint32_t id;
        float value;
        uint64_t until;
    };
    static const int maxParked = 32;
    Parked parked[maxParked] = {};
    uint64_t parkFrames = 480;

    HostMpeEncoder()
    {
        memset(&enc, 0, sizeof enc);
        init(0);
    }

    /* the settings (HostMpeOutSettings::pack): a new zone or voice count
     * ends what sounds (into out, their number), a new bend range asks for
     * the setup */
    int configure(uint64_t word, mpe_msg *out)
    {
        if (word == applied) {
            return 0;
        }
        const HostMpeOutSettings next = HostMpeOutSettings::unpack(word);
        int n = 0;
        if (next.upper != s.upper || next.members != s.members) {
            n = active ? end(out) : 0;
            init(word);
            request++;
            return n;
        }
        applied = word;
        s = next;
        if (mpe_encode_set_bend(&enc, s.sendBend, s.memberCents / 100.0, s.masterCents / 100.0)) {
            request++;
        }
        return 0;
    }

    /* the output starts encoding (the setup before its next message) or
     * stops (every note off, the bends centred: into out) */
    int setActive(bool on, mpe_msg *out)
    {
        if (on == active) {
            return 0;
        }
        active = on;
        if (on) {
            init(applied);
            request++;
            return 0;
        }
        const int n = end(out);
        init(applied);
        return n;
    }

    /* the setup if due (the MCM, RPN 0), into out */
    int setup(mpe_msg *out)
    {
        if (!active || !mpe_encode_due(&enc, request)) {
            return 0;
        }
        const int n = mpe_encode_setup(&enc, request, out);
        for (auto &v : sent) {
            v[0] = v[1] = v[2] = -1;
        }
        setups++;
        return n;
    }

    /* the parked expressions whose note never came by frame now: unmatched */
    void expireParked(uint64_t now)
    {
        for (Parked &e : parked) {
            if (e.used && (int64_t)(now - e.until) >= 0) {
                e.used = false;
                unmatched++;
            }
        }
    }

    /* the voices whose tails have ended by frame now: free */
    void tails(uint64_t now)
    {
        for (int v = 0; v < alloc.voice_count; v++) {
            if (zm_alloc_voice_state(&alloc, v) == ZM_VS_RELEASED && (int64_t)(now - tailEnd[v]) >= 0) {
                zm_alloc_end(&alloc, v);
                freed++;
            }
        }
    }

    /* a message sent on the output (its note's id, 0 none) at frame now:
     * its MPE messages into out */
    int message(const uint8_t *data, size_t length, uint32_t id, uint64_t now, mpe_msg *out)
    {
        if (length == 0) {
            return 0;
        }
        const uint8_t status = data[0];
        if (status >= 0xF0 || status < 0x80) {
            /* system messages as they are (SysEx, running status: not
             * here, the caller's), System Reset ends the notes */
            int n = 0;
            if (status == 0xFF) {
                n = end(out);
                init(applied);
                request++;
            }
            if (length <= 3) {
                memcpy(out[n].data, data, length);
                out[n].size = (uint8_t)length;
                n++;
            }
            return n;
        }
        const uint8_t type = status & 0xF0;
        const uint8_t chan = status & 0x0F;
        const uint8_t d1 = length > 1 ? data[1] & 0x7F : 0;
        const uint8_t d2 = length > 2 ? data[2] & 0x7F : 0;
        zm_voice_event events[ZM_ALLOC_MAX_EVENTS];
        int k = 0;
        if (type == 0x90 && d2 > 0) {
            k = zm_alloc_note_on_id(&alloc, chan, d1, d2, id, events);
            notes++;
            int n = voiceEvents(events, k, now, out);
            /* (its expressions that came first, after it) */
            for (Parked &e : parked) {
                if (e.used && id && e.id == id) {
                    e.used = false;
                    const int m = expression(id, chan, d1, e.kind, e.value, out + n, now);
                    n += m;
                    waited++;
                }
            }
            return n;
        } else if (type == 0x80 || type == 0x90) {
            k = zm_alloc_note_off_id(&alloc, chan, d1, type == 0x80 ? d2 : ZM_RELEASE_VEL, id,
                                     events);
        } else if (type == 0xA0) {
            /* poly pressure: the note's member channel's pressure */
            return expression(id, chan, d1, HostExprPressure, d2 / 127.0f, out);
        } else if (type == 0xB0 && (d1 == 120 || d1 == 123)) {
            /* the channel's notes off (the other channels' sound on) */
            int n = 0;
            for (int v = 0; v < alloc.voice_count; v++) {
                const int state = zm_alloc_voice_state(&alloc, v);
                if ((state == ZM_VS_HELD || state == ZM_VS_SUSTAINED)
                    && (alloc.v_key[v] >> 7) == chan) {
                    k = zm_alloc_note_off_id(&alloc, chan, (uint8_t)(alloc.v_key[v] & 0x7F),
                                             ZM_RELEASE_VEL, alloc.v_id[v], events);
                    n += voiceEvents(events, k, now, out + n);
                }
            }
            return n;
        } else if (type == 0xB0 && d1 == 64) {
            k = zm_alloc_sustain(&alloc, d2 >= 64, events);
            int n = voiceEvents(events, k, now, out);
            n += toMaster(data, length, out + n);
            return n;
        } else {
            /* the rest of the channel messages: the zone's, on its master
             * channel */
            return toMaster(data, length, out);
        }
        return voiceEvents(events, k, now, out);
    }

    /* an expression of a note (its id; without one its channel and key)
     * into out */
    int expression(uint32_t id, uint8_t chan, uint8_t key, uint8_t kind, float value, mpe_msg *out,
                   uint64_t now = 0)
    {
        /* (by its key only without an id: an ended note's id must not
         * move a newer note of its key) */
        int v = id ? zm_alloc_voice_of_id(&alloc, id)
                   : zm_alloc_voice_of_key(&alloc, chan & 0x0F, key & 0x7F);
        if (v < 0 && id) {
            /* its note off out, its voice in its tail: the member channel
             * still the note's (MPE: a note's expression goes on through its
             * release; a per-note envelope's release, API 26) */
            for (int k = 0; k < alloc.voice_count && k < ZM_ALLOC_MAX_VOICES; k++) {
                if (zm_alloc_voice_state(&alloc, k) == ZM_VS_RELEASED && alloc.v_id[k] == id) {
                    v = k;
                    break;
                }
            }
        }
        if (v < 0 && id && now && kind != HostExprNone && kind < hostExprKinds) {
            /* no voice yet: parked for its note's on (the latest of its
             * kind) */
            Parked *slot = nullptr;
            for (Parked &e : parked) {
                if (e.used && e.id == id && e.kind == kind) {
                    slot = &e;
                    break;
                }
                if (!e.used && !slot) {
                    slot = &e;
                }
            }
            if (slot) {
                slot->used = true;
                slot->id = id;
                slot->kind = kind;
                slot->value = value;
                slot->until = now + parkFrames;
                return 0;
            }
        }
        if (v < 0 || v >= ZM_ALLOC_MAX_VOICES || kind == HostExprNone || kind >= hostExprKinds) {
            unmatched++;
            return 0;
        }
        const int dim = kind - HostExprPitch;
        static const int kinds[3] = { MPE_ENC_PITCH, MPE_ENC_PRESSURE, MPE_ENC_CC };
        int q = 0;
        mpe_msg m;
        m.size = (uint8_t)mpe_encode_expr(kinds[dim], MPE_TIMBRE_CC, value, s.memberCents / 100.0,
                                          mpe_encode_chan(&enc, v), m.data, &q);
        if (sent[v][dim] == q) {
            return 0; /* (what the channel has) */
        }
        sent[v][dim] = q;
        expressions++;
        out[0] = m;
        return 1;
    }

    /* every sounding note off and the bends centred (into out) */
    int end(mpe_msg *out)
    {
        const int n = mpe_encode_end(&enc, out);
        if (n) {
            ends++;
        }
        for (auto &v : sent) {
            v[0] = 8192;
        }
        return n;
    }

    /* the member channel (0-15) of a voice, the master channel */
    uint8_t channelOf(int voice) const
    {
        return mpe_encode_chan(&enc, voice);
    }
    uint8_t master(void) const
    {
        return mpe_encode_master(&enc);
    }

private:
    void init(uint64_t word)
    {
        applied = word;
        s = HostMpeOutSettings::unpack(word);
        zm_alloc_init_poly(&alloc, s.members, 0);
        /* (the request served carried on: a setup is due when asked) */
        const uint32_t served = enc.served;
        mpe_encode_init(&enc, s.members);
        mpe_encode_set_zone(&enc, s.upper ? MPE_ENC_UPPER : MPE_ENC_LOWER);
        enc.served = served;
        mpe_encode_set_bend(&enc, s.sendBend, s.memberCents / 100.0, s.masterCents / 100.0);
        for (auto &v : sent) {
            v[0] = v[1] = v[2] = -1;
        }
        memset(tailEnd, 0, sizeof tailEnd);
        memset(parked, 0, sizeof parked);
    }

    int toMaster(const uint8_t *data, size_t length, mpe_msg *out) const
    {
        out[0].size = (uint8_t)mpe_pass_master(data, (uint32_t)length, master(), out[0].data);
        return 1;
    }

    int voiceEvents(const zm_voice_event *events, int k, uint64_t now, mpe_msg *out)
    {
        int n = 0;
        for (int i = 0; i < k; i++) {
            const zm_voice_event &e = events[i];
            const int v = e.voice;
            if (v < 0 || v >= ZM_ALLOC_MAX_VOICES) {
                continue;
            }
            if (e.kind == ZM_VEV_OFF && !e.steal) {
                tailEnd[v] = now + tailFrames;
            }
            if (e.kind == ZM_VEV_ON) {
                if (e.steal) {
                    steals++;
                }
                if (!e.legato) {
                    /* the member channel at rest before its new note: bend
                     * centred (unknown too), pressure 0, CC 74 centred */
                    const uint8_t ch = mpe_encode_chan(&enc, v);
                    if (sent[v][0] != 8192) {
                        out[n].data[0] = (uint8_t)(0xE0 | ch);
                        out[n].data[1] = 0;
                        out[n].data[2] = 0x40;
                        out[n++].size = 3;
                        sent[v][0] = 8192;
                    }
                    if (sent[v][1] != 0) {
                        out[n].data[0] = (uint8_t)(0xD0 | ch);
                        out[n].data[1] = 0;
                        out[n++].size = 2;
                        sent[v][1] = 0;
                    }
                    if (sent[v][2] >= 0 && sent[v][2] != 64) {
                        out[n].data[0] = (uint8_t)(0xB0 | ch);
                        out[n].data[1] = MPE_TIMBRE_CC;
                        out[n].data[2] = 64;
                        out[n++].size = 3;
                        sent[v][2] = 64;
                    }
                }
            }
            n += mpe_encode_voice(&enc, &e, s.choke, out + n);
        }
        return n;
    }

public:
    /* a released voice's tail in frames (the caller's rate) */
    uint64_t tailFrames = 24000;
};
