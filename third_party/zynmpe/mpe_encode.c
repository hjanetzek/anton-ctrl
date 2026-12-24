/* ******************************************************************************
 * ZYNTHIAN PROJECT: zynmpe, a shared MPE library: encoding voices as MPE member channels (see mpe_encode.h)
 *
 * Copyright (C) 2026 Hannes Janetzek
 *
 * ******************************************************************************
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 3 of
 * the License, or any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * For a full copy of the GNU General Public License see the LICENSE.txt file.
 *
 * ******************************************************************************/

#include "mpe_encode.h"

#include <math.h>
#include <string.h>

static inline int clamp_voices(int voices) {
    return voices < 1 ? 1 : voices > MPE_ENC_MAX_VOICES ? MPE_ENC_MAX_VOICES : voices;
}

void mpe_encode_init(mpe_encoder* e, int voices) {
    memset(e, 0, sizeof *e);
    e->voices = clamp_voices(voices);
    for (int v = 0; v < MPE_ENC_MAX_VOICES; ++v)
        e->note[v] = -1;
}

void mpe_encode_set_voices(mpe_encoder* e, int voices) {
    e->voices = clamp_voices(voices);
}

int mpe_encode_set_zone(mpe_encoder* e, int zone) {
    zone = zone == MPE_ENC_UPPER ? MPE_ENC_UPPER : MPE_ENC_LOWER;
    int changed = zone != e->zone;
    e->zone = zone;
    return changed;
}

int mpe_encode_set_bend(mpe_encoder* e, int send, double member_range, double master_range) {
    double b[3] = {send ? 1.0 : 0.0, member_range, master_range};
    int changed = b[0] != e->bend[0] || (b[0] && (b[1] != e->bend[1] || b[2] != e->bend[2]));
    for (int k = 0; k < 3; ++k)
        e->bend[k] = b[k];
    return changed;
}

static inline int msg3(mpe_msg* out, int n, uint8_t a, uint8_t b, uint8_t c) {
    out[n].data[0] = a;
    out[n].data[1] = b;
    out[n].data[2] = c;
    out[n].size = 3;
    return n + 1;
}

int mpe_encode_setup(mpe_encoder* e, uint32_t req, mpe_msg* out) {
    int n = 0;
    e->served = req;
    /* the MCM: the zone with a member channel per voice (RPN 6 on its master channel: 1 lower, 16 upper), then the
       null RPN */
    uint8_t m = mpe_encode_master(e), ms = (uint8_t)(0xB0 | m);
    n = msg3(out, n, ms, 101, 0);
    n = msg3(out, n, ms, 100, 6);
    n = msg3(out, n, ms, 6, (uint8_t)e->voices);
    n = msg3(out, n, ms, 101, 127);
    n = msg3(out, n, ms, 100, 127);
    if (e->bend[0]) {
        /* the pitch bend sensitivity (RPN 0: semitones, cents) on the master channel and each member channel, after
           the MCM (which resets them to 2 and 48), then the null RPN (a 16th voice's channel is the master's) */
        for (int v = -1; v < e->voices; ++v) {
            uint8_t c = v < 0 ? m : mpe_encode_chan(e, v);
            if (v >= 0 && c == m)
                continue;
            double range = c == m ? e->bend[2] : e->bend[1];
            range = range < 0.0 ? 0.0 : range > 96.0 ? 96.0 : range;
            int semis = (int)floor(range), cents = (int)lrint((range - semis) * 100.0);
            if (cents > 99) {
                ++semis;
                cents = 0;
            }
            uint8_t st = (uint8_t)(0xB0 | c);
            n = msg3(out, n, st, 101, 0);
            n = msg3(out, n, st, 100, 0);
            n = msg3(out, n, st, 6, (uint8_t)(semis > 127 ? 127 : semis));
            n = msg3(out, n, st, 38, (uint8_t)cents);
            n = msg3(out, n, st, 101, 127);
            n = msg3(out, n, st, 100, 127);
        }
    }
    return n;
}

int mpe_encode_voice(mpe_encoder* e, const zm_voice_event* ev, int choke, mpe_msg* out) {
    int v = ev->voice, n = 0;
    if (v < 0 || v >= MPE_ENC_MAX_VOICES)
        return 0;
    uint8_t ch = mpe_encode_chan(e, v);
    if (ev->kind == ZM_VEV_OFF || ev->kind == ZM_VEV_KEYUP) {
        if (e->note[v] >= 0) {
            n = msg3(out, n, (uint8_t)(0x80 | ch), (uint8_t)e->note[v], ev->steal ? ZM_RELEASE_VEL : ev->rvel);
            e->note[v] = -1;
        }
    } else if (ev->kind == ZM_VEV_ON) {
        if (e->note[v] >= 0)
            /* (a legato return: the old note's off first) */
            n = msg3(out, n, (uint8_t)(0x80 | ch), (uint8_t)e->note[v], ZM_RELEASE_VEL);
        if (choke && (ev->steal || ev->releasing) && !ev->legato)
            /* the voice still sounds (a steal) or is releasing: all sound off on its member channel, after its note off */
            n = msg3(out, n, (uint8_t)(0xB0 | ch), 120, 0);
        n = msg3(out, n, (uint8_t)(0x90 | ch), ev->note & 0x7F, ev->velocity ? ev->velocity : 1);
        e->note[v] = ev->note & 0x7F;
    }
    return n;
}

int mpe_encode_end(mpe_encoder* e, mpe_msg* out) {
    int n = 0;
    for (int v = 0; v < e->voices; ++v) {
        uint8_t ch = mpe_encode_chan(e, v);
        if (e->note[v] >= 0)
            n = msg3(out, n, (uint8_t)(0x80 | ch), (uint8_t)(e->note[v] & 0x7F), ZM_RELEASE_VEL);
        n = msg3(out, n, (uint8_t)(0xE0 | ch), 0x00, 0x40);
        e->note[v] = -1;
    }
    return n;
}

int mpe_encode_bend14(double value, double range) {
    long b = range > 0.0 ? lrint(8192.0 + value / range * 8192.0) : 8192;
    return (int)(b < 0 ? 0 : (b > 16383 ? 16383 : b));
}

int mpe_encode_expr(int kind, int cc, double value, double bend_range, uint8_t ch, uint8_t* m, int* q) {
    ch &= 0x0F;
    if (kind == MPE_ENC_PITCH) {
        int b = mpe_encode_bend14(value, bend_range);
        *q = b;
        m[0] = (uint8_t)(0xE0 | ch);
        m[1] = (uint8_t)(b & 0x7F);
        m[2] = (uint8_t)(b >> 7);
        return 3;
    }
    long v = lrint(value * 127.0);
    v = v < 0 ? 0 : (v > 127 ? 127 : v);
    *q = (int)v;
    if (kind == MPE_ENC_PRESSURE) {
        m[0] = (uint8_t)(0xD0 | ch);
        m[1] = (uint8_t)v;
        m[2] = 0;
        return 2;
    }
    m[0] = (uint8_t)(0xB0 | ch);
    m[1] = (uint8_t)(cc & 0x7F);
    m[2] = (uint8_t)v;
    return 3;
}
