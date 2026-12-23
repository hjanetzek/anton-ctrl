/* ******************************************************************************
 * ZYNTHIAN PROJECT: zynmpe, a shared MPE library: the voice allocators (see mpe_alloc.h)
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

#include "mpe_alloc.h"

#include <string.h>

void zm_alloc_init(zm_allocator* a, int kind, int options) {
    memset(a, 0, sizeof *a);
    a->kind = kind;
    a->voice_count = 1;
    a->options = options;
}

void zm_alloc_init_poly(zm_allocator* a, int voices, int options) {
    memset(a, 0, sizeof *a);
    a->kind = ZM_ALLOC_POLY;
    a->voice_count = voices < 1 ? 1 : (voices > ZM_ALLOC_MAX_VOICES ? ZM_ALLOC_MAX_VOICES : voices);
    a->options = options;
}

int zm_alloc_voice_count(const zm_allocator* a) {
    return a->voice_count;
}

/* A note on's id: its own, else the next stand-in (the counter skips 0 when it wraps) */
static uint32_t note_id(zm_allocator* a, uint32_t id) {
    if (id)
        return id;
    a->standin = (a->standin + 1) & ZM_ID_COUNTER_MASK;
    if (!a->standin)
        a->standin = 1;
    return ZM_ID_STANDIN | a->standin;
}

/* ---------------------------------------------------------------------------------------------
 * Mono: MonoAllocator
 * ------------------------------------------------------------------------------------------- */

static void unhold_at(zm_allocator* a, int i) {
    size_t n = (size_t)(a->n_held - i - 1);
    memmove(&a->held_note[i], &a->held_note[i + 1], n);
    memmove(&a->held_vel[i], &a->held_vel[i + 1], n);
    memmove(&a->held_id[i], &a->held_id[i + 1], n * sizeof a->held_id[0]);
    a->n_held--;
}

/* The held note of an id, else (none has it) the oldest held note of the key; -1 */
static int mono_find(const zm_allocator* a, uint8_t note, uint32_t id) {
    for (int i = 0; id && i < a->n_held; ++i)
        if (a->held_id[i] == id)
            return i;
    for (int i = 0; i < a->n_held; ++i)
        if (a->held_note[i] == note)
            return i;
    return -1;
}

static int ev_on(zm_voice_event* out, uint8_t note, uint8_t velocity, int legato, uint32_t id) {
    memset(out, 0, sizeof *out);
    out->kind = ZM_VEV_ON;
    out->voice = 0;
    out->note = note;
    out->velocity = velocity;
    out->legato = legato ? 1 : 0;
    out->id = id;
    return 1;
}

static int ev_off(zm_voice_event* out, uint8_t rvel, uint32_t id) {
    memset(out, 0, sizeof *out);
    out->kind = ZM_VEV_OFF;
    out->rvel = rvel;
    out->id = id;
    return 1;
}

/* MonoAllocator.note_on: the newest note sounds; legato while another note was held (retrigger: the
   key's earlier note leaves the held list) */
static int mono_note_on(zm_allocator* a, uint8_t note, uint8_t velocity, uint32_t id, zm_voice_event* out) {
    note &= 0x7F;
    id = note_id(a, id);
    int legato = a->n_held > 0;
    if (a->options & ZM_ALLOC_RETRIGGER) {
        for (int i = a->n_held - 1; i >= 0; --i)
            if (a->held_note[i] == note)
                unhold_at(a, i);
    }
    if (a->n_held == ZM_ALLOC_MAX_HELD)
        unhold_at(a, 0);    /* (the oldest goes) */
    a->held_note[a->n_held] = note;
    a->held_vel[a->n_held] = velocity;
    a->held_id[a->n_held] = id;
    a->n_held++;
    return ev_on(out, note, velocity, legato, id);
}

/* MonoAllocator.note_off: releasing the sounding note returns to the newest held one (legato),
   the last release closes the gate; other notes only leave the held list */
static int mono_note_off(zm_allocator* a, uint8_t note, uint8_t rvel, uint32_t id, zm_voice_event* out) {
    note &= 0x7F;
    int i = mono_find(a, note, id);
    if (i < 0)
        return 0;
    int sounding = i == a->n_held - 1;
    uint32_t was = a->held_id[i];
    unhold_at(a, i);
    if (!sounding)
        return 0;
    if (a->n_held)
        return ev_on(out, a->held_note[a->n_held - 1], a->held_vel[a->n_held - 1], 1, a->held_id[a->n_held - 1]);
    return ev_off(out, rvel, was);
}

/* ---------------------------------------------------------------------------------------------
 * Poly: PolyAllocator
 * ------------------------------------------------------------------------------------------- */

static inline uint16_t key_of(uint8_t chan, uint8_t note) {
    return (uint16_t)(((chan & 0x0F) << 7) | (note & 0x7F));
}

static int pev(zm_voice_event* out, int kind, int voice, uint16_t key, uint8_t velocity, int legato, int steal,
               uint32_t id) {
    memset(out, 0, sizeof *out);
    out->rvel = ZM_RELEASE_VEL;
    out->kind = (uint8_t)kind;
    out->voice = (uint8_t)voice;
    out->note = (uint8_t)(key & 0x7F);
    out->chan = (uint8_t)(key >> 7);
    out->velocity = velocity;
    out->legato = legato ? 1 : 0;
    out->steal = steal ? 1 : 0;
    out->id = id;
    return 1;
}

static inline int sounds(const zm_allocator* a, int v) {
    return a->v_state[v] == ZM_VS_HELD || a->v_state[v] == ZM_VS_SUSTAINED;
}

/* The voice of a key's newest note (held or sustained), -1 */
static int poly_voice_of_key(const zm_allocator* a, uint16_t key) {
    int best = -1;
    for (int v = 0; v < a->voice_count; ++v)
        if (sounds(a, v) && a->v_key[v] == key && (best < 0 || a->v_on[v] > a->v_on[best]))
            best = v;
    return best;
}

static void unsteal_at(zm_allocator* a, int i) {
    size_t n = (size_t)(a->n_stolen - i - 1);
    memmove(&a->st_key[i], &a->st_key[i + 1], n * sizeof a->st_key[0]);
    memmove(&a->st_id[i], &a->st_id[i + 1], n * sizeof a->st_id[0]);
    memmove(&a->st_vel[i], &a->st_vel[i + 1], n);
    a->n_stolen--;
}

/* A stolen note's place: the one of the id, -1 */
static int stolen_of_id(const zm_allocator* a, uint32_t id) {
    for (int i = 0; id && i < a->n_stolen; ++i)
        if (a->st_id[i] == id)
            return i;
    return -1;
}

/* The oldest stolen note of the key, -1 */
static int stolen_of_key(const zm_allocator* a, uint16_t key) {
    for (int i = 0; i < a->n_stolen; ++i)
        if (a->st_key[i] == key)
            return i;
    return -1;
}

static void push_stolen(zm_allocator* a, uint16_t key, uint8_t vel, uint32_t id) {
    int i = stolen_of_id(a, id);
    if (i >= 0)
        unsteal_at(a, i);
    if (a->n_stolen == ZM_ALLOC_MAX_STOLEN)
        unsteal_at(a, 0);   /* (the oldest goes) */
    a->st_key[a->n_stolen] = key;
    a->st_id[a->n_stolen] = id;
    a->st_vel[a->n_stolen] = vel;
    a->n_stolen++;
}

static void take(zm_allocator* a, int v, uint16_t key, uint8_t vel, uint32_t id) {
    a->v_key[v] = key;
    a->v_id[v] = id;
    a->v_vel[v] = vel;
    a->v_state[v] = ZM_VS_HELD;
    a->v_on[v] = a->clock;
    a->last_voice = v;
}

/* A voice's gate closes (its key up, no pedal): with the legato option it takes the newest stolen
   note still held (legato) instead */
static int poly_release(zm_allocator* a, int v, zm_voice_event* out) {
    int n = pev(&out[0], ZM_VEV_OFF, v, a->v_key[v], a->v_vel[v], 0, 0, a->v_id[v]);
    out[0].rvel = a->v_rvel[v];
    if ((a->options & ZM_ALLOC_LEGATO) && a->n_stolen) {
        int i = a->n_stolen - 1;
        uint16_t key = a->st_key[i];
        uint32_t id = a->st_id[i];
        uint8_t vel = a->st_vel[i];
        a->n_stolen--;
        take(a, v, key, vel, id);
        return n + pev(&out[n], ZM_VEV_ON, v, key, vel, 1, 0, id);
    }
    a->v_state[v] = ZM_VS_RELEASED;
    a->v_off[v] = a->clock;
    return n;
}

static int poly_note_on(zm_allocator* a, uint8_t chan, uint8_t note, uint8_t velocity, uint32_t id,
                        zm_voice_event* out) {
    uint16_t key = key_of(chan, note);
    id = note_id(a, id);
    a->clock++;
    if (a->options & ZM_ALLOC_RETRIGGER) {
        /* one key one note: its voice restarts with the new note (its id), a stolen one is forgotten */
        int v = poly_voice_of_key(a, key);
        if (v >= 0) {
            int n = pev(&out[0], ZM_VEV_OFF, v, a->v_key[v], a->v_vel[v], 0, 0, a->v_id[v]);
            take(a, v, key, velocity, id);
            return n + pev(&out[n], ZM_VEV_ON, v, key, velocity, 0, 0, id);
        }
        for (int i; (i = stolen_of_key(a, key)) >= 0;)
            unsteal_at(a, i);
    }
    /* the oldest free voice: idle or ended (never used: 0, the lowest index first; then released longest ago), else the
       oldest releasing one (released longest ago) */
    int best = -1, rel = -1;
    for (int i = 0; i < a->voice_count; ++i) {
        int st = a->v_state[i];
        if (st == ZM_VS_RELEASED) {
            if (rel < 0 || a->v_off[i] < a->v_off[rel])
                rel = i;
            continue;
        }
        if (st != ZM_VS_IDLE && st != ZM_VS_ENDED)
            continue;
        uint32_t t = st == ZM_VS_IDLE ? 0 : a->v_off[i];
        if (best < 0 || t < (a->v_state[best] == ZM_VS_IDLE ? 0 : a->v_off[best]))
            best = i;
    }
    if (best >= 0) {
        take(a, best, key, velocity, id);
        return pev(out, ZM_VEV_ON, best, key, velocity, 0, 0, id);
    }
    if (rel >= 0) {
        take(a, rel, key, velocity, id);
        pev(out, ZM_VEV_ON, rel, key, velocity, 0, 0, id);
        out->releasing = 1;
        return 1;
    }
    /* none free: steal the oldest note (held or sustained) */
    best = 0;
    for (int i = 1; i < a->voice_count; ++i)
        if (a->v_on[i] < a->v_on[best])
            best = i;
    int legato = (a->options & ZM_ALLOC_LEGATO) != 0;
    if (legato && a->v_state[best] == ZM_VS_HELD)
        push_stolen(a, a->v_key[best], a->v_vel[best], a->v_id[best]);
    int n = pev(&out[0], ZM_VEV_OFF, best, a->v_key[best], a->v_vel[best], 0, 1, a->v_id[best]);
    take(a, best, key, velocity, id);
    return n + pev(&out[n], ZM_VEV_ON, best, key, velocity, legato, 1, id);
}

static int poly_note_off(zm_allocator* a, uint8_t chan, uint8_t note, uint8_t rvel, uint32_t id,
                         zm_voice_event* out) {
    uint16_t key = key_of(chan, note);
    a->clock++;
    /* the note of the id: a held voice's (the oldest: an id reused after a wrap), a stolen note's (legato) */
    int v = -1, s;
    for (int i = 0; id && i < a->voice_count; ++i)
        if (a->v_state[i] == ZM_VS_HELD && a->v_id[i] == id && (v < 0 || a->v_on[i] < a->v_on[v]))
            v = i;
    if (v < 0 && id) {
        if ((s = stolen_of_id(a, id)) >= 0) {
            unsteal_at(a, s);
            return 0;
        }
        if (zm_alloc_voice_of_id(a, id) >= 0)
            return 0;   /* (sustained: its note off came already) */
    }
    if (v < 0) {
        /* no note has the id (none, or it never reached the note on): the key's oldest note, a stolen one first
           (stolen: older than the voices sounding) */
        if ((s = stolen_of_key(a, key)) >= 0) {
            unsteal_at(a, s);
            return 0;
        }
        for (int i = 0; i < a->voice_count; ++i)
            if (a->v_state[i] == ZM_VS_HELD && a->v_key[i] == key && (v < 0 || a->v_on[i] < a->v_on[v]))
                v = i;
    }
    if (v < 0)
        return 0;
    a->v_rvel[v] = rvel;
    if (a->sustain) {
        a->v_state[v] = ZM_VS_SUSTAINED;
        pev(out, ZM_VEV_KEYUP, v, key, a->v_vel[v], 0, 0, a->v_id[v]);
        out->rvel = rvel;
        return 1;
    }
    return poly_release(a, v, out);
}

int zm_alloc_note_on_id(zm_allocator* a, uint8_t chan, uint8_t note, uint8_t velocity, uint32_t id,
                        zm_voice_event* out) {
    if (a->kind == ZM_ALLOC_POLY)
        return poly_note_on(a, chan, note, velocity, id, out);
    return mono_note_on(a, note, velocity, id, out);
}

int zm_alloc_note_off_id(zm_allocator* a, uint8_t chan, uint8_t note, uint8_t rvel, uint32_t id, zm_voice_event* out) {
    if (a->kind == ZM_ALLOC_POLY)
        return poly_note_off(a, chan, note, rvel, id, out);
    return mono_note_off(a, note, rvel, id, out);
}

int zm_alloc_sustain(zm_allocator* a, int on, zm_voice_event* out) {
    if (a->kind != ZM_ALLOC_POLY)
        return 0;
    on = on ? 1 : 0;
    if (on == a->sustain)
        return 0;
    a->sustain = on;
    if (on)
        return 0;
    /* lifted: the sustained voices' gates close (in voice order) */
    int n = 0;
    for (int v = 0; v < a->voice_count; ++v) {
        if (a->v_state[v] != ZM_VS_SUSTAINED)
            continue;
        a->clock++;
        n += poly_release(a, v, &out[n]);
    }
    return n;
}

int zm_alloc_all_off(zm_allocator* a, zm_voice_event* out) {
    if (a->kind != ZM_ALLOC_POLY) {
        int was = a->n_held > 0;
        uint32_t id = was ? a->held_id[a->n_held - 1] : 0;
        a->n_held = 0;
        return was ? ev_off(out, ZM_RELEASE_VEL, id) : 0;
    }
    int n = 0;
    a->n_stolen = 0;
    for (int v = 0; v < a->voice_count; ++v) {
        if (!sounds(a, v))
            continue;
        a->clock++;
        n += pev(&out[n], ZM_VEV_OFF, v, a->v_key[v], a->v_vel[v], 0, 0, a->v_id[v]);
        a->v_state[v] = ZM_VS_RELEASED;
        a->v_off[v] = a->clock;
    }
    return n;
}

int zm_alloc_voice_of_key(const zm_allocator* a, uint8_t chan, uint8_t note) {
    if (a->kind == ZM_ALLOC_POLY)
        return poly_voice_of_key(a, key_of(chan, note));
    return a->n_held && a->held_note[a->n_held - 1] == (note & 0x7F) ? 0 : -1;
}

int zm_alloc_voice_of_id(const zm_allocator* a, uint32_t id) {
    if (!id)
        return -1;
    if (a->kind != ZM_ALLOC_POLY)
        return a->n_held && a->held_id[a->n_held - 1] == id ? 0 : -1;
    for (int v = 0; v < a->voice_count; ++v)
        if (sounds(a, v) && a->v_id[v] == id)
            return v;
    return -1;
}

int zm_alloc_end(zm_allocator* a, int voice) {
    if (a->kind != ZM_ALLOC_POLY || voice < 0 || voice >= a->voice_count || a->v_state[voice] != ZM_VS_RELEASED)
        return 0;
    a->v_state[voice] = ZM_VS_ENDED;
    return 1;
}

int zm_alloc_voice_state(const zm_allocator* a, int voice) {
    if (a->kind != ZM_ALLOC_POLY)
        return a->n_held ? ZM_VS_HELD : ZM_VS_IDLE;
    if (voice < 0 || voice >= a->voice_count)
        return ZM_VS_IDLE;
    return a->v_state[voice];
}
