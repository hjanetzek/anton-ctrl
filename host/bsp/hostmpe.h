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
 * note's); plain channels as before. Two things zynmpe does that Anton
 * reads otherwise, done here around it (docs/mpe-plan.md "As built (phase
 * B)"): RPN 0 on a member channel sets the bend range of every member
 * channel of its zone (MPE 1.0 §2.4), and All Notes Off / All Sound Off end
 * only their channel's notes.
 *
 * HostMpeEncoder (B3): an output's notes onto member channels of one zone
 * (lower: master channel 1, members 2..; upper: master 16, members 15
 * down), zynmpe's allocator (release tails, stealing) and encoder (the MCM
 * and RPN 0 setup, per-voice bend, pressure, CC 74); the messages it makes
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

struct HostMpeDecoder {
    mpe_decoder d;
    bool on = true;
    uint64_t applied = ~0ull;
    /* the expressions given notes, the zone changes learned */
    uint64_t expressions = 0, zoneChanges = 0;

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

    /* a channel message (1-3 bytes) of the input with its note's id (0
     * none): the expression it gives a note (a member channel's bend,
     * pressure, CC 74: the newest note on the channel), its id, kind
     * (HostExpr*) and value; false none */
    bool decode(const uint8_t *data, size_t length, uint32_t id, uint32_t *noteId, uint8_t *kind,
                float *value)
    {
        if (!on || length < 2 || data[0] < 0x80 || data[0] >= 0xF0) {
            return false;
        }
        const uint8_t type = data[0] & 0xF0;
        const uint8_t chan = data[0] & 0x0F;
        if (type == 0xB0 && length >= 3 && (data[1] == 120 || data[1] == 123)) {
            /* the channel's notes ended, the others' kept (zynmpe forgets
             * every channel's) */
            endChannel(chan);
            return false;
        }
        const bool member = mpe_zones_role(&d.zones, chan) == MPE_ROLE_MEMBER;
        /* RPN 0 on a member: its data entry sets the zone's members' range */
        const bool memberRange = member && type == 0xB0 && length >= 3
                                 && (data[1] == 6 || data[1] == 38) && d.zones.rpn_msb[chan] == 0
                                 && d.zones.rpn_lsb[chan] == 0;
        const int zonesBefore = mpe_zones_get(&d.zones);
        mpe_event events[MPE_DEC_MAX_EVENTS];
        const int n = mpe_decode(&d, data, (uint32_t)length, id, events, nullptr);
        if (mpe_zones_get(&d.zones) != zonesBefore) {
            zoneChanges++;
        }
        if (memberRange) {
            const int zone = mpe_zones_zone_of(&d.zones, chan);
            const double range = d.zones.bend_range[chan];
            for (int c = 0; c < 16; c++) {
                if (mpe_zones_role(&d.zones, (uint8_t)c) == MPE_ROLE_MEMBER
                    && mpe_zones_zone_of(&d.zones, (uint8_t)c) == zone) {
                    d.zones.bend_range[c] = range;
                }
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

private:
    void endChannel(uint8_t chan)
    {
        int to = 0;
        for (int i = 0; i < d.n_notes; i++) {
            if (d.n_chan[i] == chan) {
                continue;
            }
            d.n_id[to] = d.n_id[i];
            d.n_chan[to] = d.n_chan[i];
            d.n_key[to] = d.n_key[i];
            d.n_released[to] = d.n_released[i];
            to++;
        }
        d.n_notes = to;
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
    /* counts */
    uint64_t notes = 0, steals = 0, setups = 0, expressions = 0, unmatched = 0, ends = 0,
             freed = 0;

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
        return mirror(out, n);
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
    int expression(uint32_t id, uint8_t chan, uint8_t key, uint8_t kind, float value, mpe_msg *out)
    {
        /* (by its key only without an id: an ended note's id must not
         * move a newer note of its key) */
        const int v = id ? zm_alloc_voice_of_id(&alloc, id)
                         : zm_alloc_voice_of_key(&alloc, chan & 0x0F, key & 0x7F);
        if (v < 0 || v >= ZM_ALLOC_MAX_VOICES || kind == HostExprNone || kind >= hostExprKinds) {
            unmatched++;
            return 0;
        }
        const int dim = kind - HostExprPitch;
        static const int kinds[3] = { MPE_ENC_PITCH, MPE_ENC_PRESSURE, MPE_ENC_CC };
        int q = 0;
        mpe_msg m;
        m.size = (uint8_t)mpe_encode_expr(kinds[dim], MPE_TIMBRE_CC, value, s.memberCents / 100.0,
                                          mpe_encode_chan(v), m.data, &q);
        if (sent[v][dim] == q) {
            return 0; /* (what the channel has) */
        }
        sent[v][dim] = q;
        expressions++;
        out[0] = m;
        return mirror(out, 1);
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
        return mirror(out, n);
    }

    /* the member channel (0-15) of a voice, the master channel */
    uint8_t channelOf(int voice) const
    {
        const uint8_t c = mpe_encode_chan(voice);
        return s.upper ? (uint8_t)(15 - c) : c;
    }
    uint8_t master(void) const
    {
        return s.upper ? 15 : 0;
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
        enc.served = served;
        mpe_encode_set_bend(&enc, s.sendBend, s.memberCents / 100.0, s.masterCents / 100.0);
        for (auto &v : sent) {
            v[0] = v[1] = v[2] = -1;
        }
        memset(tailEnd, 0, sizeof tailEnd);
    }

    /* the upper zone: the lower zone's channels mirrored (1 <-> 16) */
    int mirror(mpe_msg *out, int n) const
    {
        if (s.upper) {
            for (int i = 0; i < n; i++) {
                if (out[i].size && out[i].data[0] >= 0x80 && out[i].data[0] < 0xF0) {
                    out[i].data[0] = (uint8_t)((out[i].data[0] & 0xF0) | (15 - (out[i].data[0] & 0x0F)));
                }
            }
        }
        return n;
    }

    int toMaster(const uint8_t *data, size_t length, mpe_msg *out) const
    {
        out[0].size = (uint8_t)mpe_pass_master(data, (uint32_t)length, out[0].data);
        out[0].data[0] = (uint8_t)((out[0].data[0] & 0xF0) | master());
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
                    const uint8_t ch = mpe_encode_chan(v);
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
        return mirror(out, n);
    }

public:
    /* a released voice's tail in frames (the caller's rate) */
    uint64_t tailFrames = 24000;
};
