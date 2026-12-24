/* ******************************************************************************
 * ZYNTHIAN PROJECT: zynmpe, a shared MPE library: decoding MPE (or plain MIDI) input (see mpe_decode.h)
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

#include "mpe_decode.h"

#include <string.h>

void mpe_decode_reset(mpe_decoder* d) {
    memset(d->ch_val, 0, sizeof d->ch_val);
    memset(d->master_val, 0, sizeof d->master_val);
    for (int c = 0; c < 16; ++c)
        d->ch_val[c][MPE_DIM_TIMBRE] = MPE_TIMBRE_REST;
    d->master_val[0][MPE_DIM_TIMBRE] = d->master_val[1][MPE_DIM_TIMBRE] = MPE_TIMBRE_REST;
    d->sustain = 0;
    d->n_notes = 0;
}

void mpe_decode_init(mpe_decoder* d, int options, uint32_t* counter, uint32_t origin, double plain_range,
                     double member_range) {
    memset(d, 0, sizeof *d);
    mpe_zones_init(&d->zones, plain_range, member_range);
    d->options = options;
    d->counter = counter;
    d->origin = origin & 7u;
    mpe_decode_reset(d);
}

int mpe_decode_note_start(const mpe_decoder* d, uint8_t chan, double* ch, double* master) {
    int c = chan & 0x0F;
    for (int k = 0; k < MPE_DIMS; ++k)
        ch[k] = d->ch_val[c][k];
    if (!mpe_zones_in_zone(&d->zones, (uint8_t)c))
        return 0;
    int z = mpe_zones_zone_of(&d->zones, (uint8_t)c);
    for (int k = 0; k < MPE_DIMS; ++k)
        master[k] = d->master_val[z][k];
    return 1;
}

int mpe_pass_master(const uint8_t* msg, uint32_t size, uint8_t master, uint8_t* out) {
    uint8_t type = msg[0] & 0xF0;
    out[0] = (uint8_t)(type | (master & 0x0F));
    out[1] = size > 1 ? msg[1] & 0x7F : 0;
    out[2] = size > 2 ? msg[2] & 0x7F : 0;
    if (type == 0xD0) {
        out[2] = 0;
        return 2;
    }
    if (type == 0xE0 || type == 0xB0)
        return 3;
    return (int)(size > 3 ? 3 : size);
}

/* ---- The notes (MPE_DEC_NOTES) ---- */

static void note_remove(mpe_decoder* d, int i) {
    int n = d->n_notes - i - 1;
    memmove(&d->n_id[i], &d->n_id[i + 1], (size_t)n * sizeof d->n_id[0]);
    memmove(&d->n_chan[i], &d->n_chan[i + 1], (size_t)n);
    memmove(&d->n_key[i], &d->n_key[i + 1], (size_t)n);
    memmove(&d->n_released[i], &d->n_released[i + 1], (size_t)n);
    d->n_notes--;
}

static void note_push(mpe_decoder* d, uint8_t chan, uint8_t key, uint32_t id) {
    if (d->n_notes == MPE_DEC_MAX_NOTES)
        note_remove(d, 0);  /* (the oldest goes) */
    int i = d->n_notes++;
    d->n_id[i] = id;
    d->n_chan[i] = chan;
    d->n_key[i] = key;
    d->n_released[i] = 0;
}

/* A note off's note: the one of its id, else its key's oldest; not released; -1 */
static int note_of_off(const mpe_decoder* d, uint8_t chan, uint8_t key, uint32_t id) {
    for (int i = 0; id && i < d->n_notes; ++i)
        if (d->n_id[i] == id && !d->n_released[i])
            return i;
    for (int i = 0; i < d->n_notes; ++i)
        if (d->n_chan[i] == chan && d->n_key[i] == key && !d->n_released[i])
            return i;
    return -1;
}

/* A poly pressure's note: the one of its id, else its key's newest; -1 */
static int note_of_key(const mpe_decoder* d, uint8_t chan, uint8_t key, uint32_t id) {
    for (int i = 0; id && i < d->n_notes; ++i)
        if (d->n_id[i] == id)
            return i;
    for (int i = d->n_notes - 1; i >= 0; --i)
        if (d->n_chan[i] == chan && d->n_key[i] == key)
            return i;
    return -1;
}

/* All notes / sound off on channel c: its notes (MIDI 1.0: a channel mode message is its channel's; MPE 1.0 Table 1:
   a receiver "cannot be expected to respond" on a member channel, so it may: ending the channel's notes keeps none
   hanging, and a member channel's CC 120 is an encoder's choke, mpe_encode), a zone master's the zone's (MPE 1.0
   §1.3: the master channel "conveys messages that apply to the entire Zone"; Table 1: CC 120 at the zone level) */
static void notes_off(mpe_decoder* d, uint8_t c, int master) {
    int zone = master ? mpe_zones_zone_of(&d->zones, c) : 0;
    for (int i = d->n_notes - 1; i >= 0; --i) {
        uint8_t nc = d->n_chan[i];
        if (master ? mpe_zones_in_zone(&d->zones, nc) && mpe_zones_zone_of(&d->zones, nc) == zone : nc == c)
            note_remove(d, i);
    }
}

/* ---- Events ---- */

static inline mpe_event* ev(mpe_event* out, int* n, int kind, uint8_t chan) {
    mpe_event* e = &out[(*n)++];
    memset(e, 0, sizeof *e);
    e->kind = (uint8_t)kind;
    e->chan = chan;
    return e;
}

static void note_expr(mpe_decoder* d, int i, int dim, double value, int master, int start, mpe_event* out, int* n) {
    mpe_event* e = ev(out, n, MPE_EV_NOTE_EXPR, d->n_chan[i]);
    e->note = d->n_key[i];
    e->id = d->n_id[i];
    e->dim = (uint8_t)dim;
    e->value = value;
    e->master = (uint8_t)(master ? 1 : 0);
    e->zone = (uint8_t)(master ? mpe_zones_zone_of(&d->zones, d->n_chan[i]) : 0);
    e->on = (uint8_t)(start ? 1 : 0);
}

/* A channel's expression: kept, an event, and (MPE_DEC_NOTES) its notes' */
static void chan_expr(mpe_decoder* d, uint8_t c, int dim, double value, mpe_event* out, int* n) {
    d->ch_val[c][dim] = value;
    mpe_event* e = ev(out, n, MPE_EV_EXPR, c);
    e->dim = (uint8_t)dim;
    e->value = value;
    if (d->options & MPE_DEC_NOTES)
        for (int i = 0; i < d->n_notes; ++i)
            if (d->n_chan[i] == c)
                note_expr(d, i, dim, value, 0, 0, out, n);
}

/* A zone master's expression: kept (replayed onto the zone's new notes), an event, and (MPE_DEC_NOTES) the zone's
   notes' master part */
static void master_expr(mpe_decoder* d, uint8_t c, int zone, int dim, double value, mpe_event* out, int* n) {
    d->master_val[zone][dim] = value;
    mpe_event* e = ev(out, n, MPE_EV_MASTER, c);
    e->zone = (uint8_t)zone;
    e->dim = (uint8_t)dim;
    e->value = value;
    if (d->options & MPE_DEC_NOTES)
        for (int i = 0; i < d->n_notes; ++i)
            if (mpe_zones_in_zone(&d->zones, d->n_chan[i]) && mpe_zones_zone_of(&d->zones, d->n_chan[i]) == zone)
                note_expr(d, i, dim, value, 1, 0, out, n);
}

static void expr(mpe_decoder* d, uint8_t c, int master, int dim, double value, mpe_event* out, int* n) {
    if (master)
        master_expr(d, c, c == 15 ? 1 : 0, dim, value, out, n);
    else
        chan_expr(d, c, dim, value, out, n);
}

/* Reset all controllers: a channel's (a master's: its zone's) expression back to rest, its events marked */
static void reset_expr(mpe_decoder* d, uint8_t c, int master, mpe_event* out, int* n) {
    int i = *n;
    expr(d, c, master, MPE_DIM_PITCH, 0.0, out, n);
    expr(d, c, master, MPE_DIM_PRESSURE, 0.0, out, n);
    expr(d, c, master, MPE_DIM_TIMBRE, MPE_TIMBRE_REST, out, n);
    for (; i < *n; ++i)
        out[i].reset = 1;
}

int mpe_decode(mpe_decoder* d, const uint8_t* msg, uint32_t size, uint32_t id, mpe_event* out, int* pass) {
    int n = 0, p = MPE_PASS_NONE;
    if (!size) {
        if (pass)
            *pass = MPE_PASS_NONE;
        return 0;
    }
    uint8_t st = msg[0];
    if (st < 0x80 || st >= 0xF0 || size < 2) {
        if (pass)
            *pass = MPE_PASS_RAW;
        return 0;
    }
    uint8_t type = st & 0xF0, c = st & 0x0F;
    uint8_t d1 = msg[1] & 0x7F, d2 = size > 2 ? msg[2] & 0x7F : 0;
    int master = mpe_zones_role(&d->zones, c) == MPE_ROLE_MASTER;
    int notes = (d->options & MPE_DEC_NOTES) != 0;
    mpe_event* e;
    switch (type) {
    case 0x90:
        if (d2 > 0) {
            if (!id && (d->options & MPE_DEC_STANDINS) && d->counter)
                id = mpe_standin_id(d->counter, d->origin);
            e = ev(out, &n, MPE_EV_NOTE_ON, c);
            e->note = d1;
            e->velocity = d2;
            e->id = id;
            if (notes) {
                note_push(d, c, d1, id);
                int i = d->n_notes - 1;
                double cv[MPE_DIMS], mv[MPE_DIMS];
                int zoned = mpe_decode_note_start(d, c, cv, mv);
                for (int k = 0; k < MPE_DIMS; ++k)
                    note_expr(d, i, k, cv[k], 0, 1, out, &n);
                for (int k = 0; zoned && k < MPE_DIMS; ++k)
                    note_expr(d, i, k, mv[k], 1, 1, out, &n);
            }
            break;
        }
        /* (velocity 0: a note off) */
        /* fall through */
    case 0x80:
        e = ev(out, &n, MPE_EV_NOTE_OFF, c);
        e->note = d1;
        e->velocity = type == 0x80 ? d2 : MPE_RELEASE_VEL;
        e->id = id;
        if (notes) {
            int i = note_of_off(d, c, d1, id);
            if (i >= 0) {
                e->id = d->n_id[i];
                if (d->sustain)
                    d->n_released[i] = 1;
                else
                    note_remove(d, i);
            }
        }
        break;
    case 0xA0:
        e = ev(out, &n, MPE_EV_POLY_PRESSURE, c);
        e->note = d1;
        e->id = id;
        e->value = d2 / 127.0;
        if (notes) {
            int i = note_of_key(d, c, d1, id);
            if (i >= 0) {
                e->id = d->n_id[i];
                note_expr(d, i, MPE_DIM_PRESSURE, d2 / 127.0, 0, 0, out, &n);
            }
        }
        break;
    case 0xD0:
        expr(d, c, master, MPE_DIM_PRESSURE, d1 / 127.0, out, &n);
        p = master ? MPE_PASS_MASTER : MPE_PASS_NONE;
        break;
    case 0xE0:
        expr(d, c, master, MPE_DIM_PITCH, ((double)(d1 | (d2 << 7)) - 8192.0) / 8192.0 * d->zones.bend_range[c], out,
             &n);
        p = master ? MPE_PASS_MASTER : MPE_PASS_NONE;
        break;
    case 0xB0:
        switch (d1) {
        case MPE_TIMBRE_CC:
            expr(d, c, master, MPE_DIM_TIMBRE, d2 / 127.0, out, &n);
            p = master ? MPE_PASS_MASTER : MPE_PASS_NONE;
            break;
        case 64:
            e = ev(out, &n, MPE_EV_SUSTAIN, c);
            e->on = d2 >= 64;
            d->sustain = e->on;
            if (notes && !d->sustain)
                for (int i = d->n_notes - 1; i >= 0; --i)
                    if (d->n_released[i])
                        note_remove(d, i);
            p = MPE_PASS_MASTER;
            break;
        case 120:
        case 123:
            e = ev(out, &n, MPE_EV_ALL_OFF, c);
            e->master = (uint8_t)master;
            e->zone = (uint8_t)(master ? mpe_zones_zone_of(&d->zones, c) : 0);
            if (notes)
                notes_off(d, c, master);
            p = MPE_PASS_MASTER;
            break;
        case 121:
            reset_expr(d, c, master, out, &n);
            p = MPE_PASS_MASTER;
            break;
        default: {
            int r = mpe_zones_cc(&d->zones, c, d1, d2);
            if (MPE_CC_CHANGES(r)) {
                e = ev(out, &n, MPE_EV_ZONES, c);
                e->changed = (uint8_t)MPE_CC_CHANGES(r);
            }
            switch (MPE_CC_KIND(r)) {
            case MPE_CC_MCM:
                /* (never passed: the decoder's, not the synth's) */
                break;
            case MPE_CC_RPN:
                /* RPN / NRPN traffic: passed from a master only */
                p = master ? MPE_PASS_MASTER : MPE_PASS_NONE;
                break;
            default:
                p = MPE_PASS_MASTER;
                break;
            }
            break;
        }
        }
        break;
    default:
        /* program change and the rest: the master channel */
        p = MPE_PASS_MASTER;
        break;
    }
    if (pass)
        *pass = p;
    return n;
}
