/* ******************************************************************************
 * ZYNTHIAN PROJECT: zynmpe, a shared MPE library: decoding MPE (or plain MIDI) input
 *
 * MIDI in, notes and expression out (docs/zynmpe.md "mpe_decode"): a channel message of an input becomes decoder
 * events, with the input's zones (mpe_zones: learned from its MCM, RPN 0 its bend ranges).
 *
 * - Notes: MPE_EV_NOTE_ON / _NOTE_OFF with the note's id: the caller's (a ring record's), else (option
 *   MPE_DEC_STANDINS) a stand-in from a counter the caller gives (origin << 28 | counter: note ids, zynthian-stuff
 *   research/2026-12-22-note-ids-design.md §2.3); a note off without an id takes the id of its key's oldest note
 *   (MPE_DEC_NOTES), else it goes on with 0 (an allocator ends the key's oldest note: mpe_alloc).
 * - Expression: a channel's pitch bend (semitones: its bend range), channel pressure and CC74 (timbre; 0..1) are kept
 *   per channel (a new note on it starts with them: mpe_decode_note_start) and give MPE_EV_EXPR; a zone master's give
 *   MPE_EV_MASTER (kept per zone: replayed onto the zone's new notes). Poly pressure gives MPE_EV_POLY_PRESSURE.
 *   CC 121 (reset all controllers) puts a channel's (a master's: its zone's) expression back to rest (the events'
 *   reset set).
 * - MPE_DEC_NOTES: the decoder keeps the input's sounding notes (MPE_DEC_MAX_NOTES; the sustain pedal keeps released
 *   ones sounding), and every channel or master expression also becomes MPE_EV_NOTE_EXPR per note it applies to (the
 *   channel's notes; a master's: its zone's), with the note's id; a note on is followed by its starting expression
 *   (the channel's, a member's zone master's: replayed). Poly pressure: the note of its id, else the key's newest.
 * - The rest: the sustain pedal (MPE_EV_SUSTAIN), all notes / sound off (MPE_EV_ALL_OFF: a channel's notes, a zone
 *   master's the zone's), the zones or bend ranges changed (MPE_EV_ZONES: an MCM, RPN 0); what a caller should pass
 *   on (mpe_decode's pass: the output's master channel, or unchanged), RPN / NRPN traffic only from a master, an MCM
 *   never (it configures the decoder, not the synth).
 *
 * Plain C, fixed-size state, no allocation, no locks; usable from C++.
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

#ifndef ZYNMPE_DECODE_H
#define ZYNMPE_DECODE_H

#include <stdint.h>

#include "mpe_zones.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Note ids (as zynring.h's): origin << 28 | counter, bit 31 0, counter != 0; 0 none */
#define MPE_ID_ORIGIN_SHIFT 28
#define MPE_ID_COUNTER_MASK 0x0FFFFFFFu
#define MPE_ID_ORIGIN(id) (((id) >> MPE_ID_ORIGIN_SHIFT) & 7u)

/* Expression dimensions (the order of mpe_alloc.h's ZM_XD_*) */
enum { MPE_DIM_PITCH = 0, MPE_DIM_PRESSURE = 1, MPE_DIM_TIMBRE = 2, MPE_DIMS = 3 };
/* CC74's resting value (timbre: the centre) */
#define MPE_TIMBRE_REST (64.0 / 127.0)
#define MPE_TIMBRE_CC 74
/* A note off's release velocity without one (a note on with velocity 0) */
#define MPE_RELEASE_VEL 64

/* Options */
enum {
    MPE_DEC_NOTES = 1,      /* keep the sounding notes: per-note expression (MPE_EV_NOTE_EXPR), note offs' ids */
    MPE_DEC_STANDINS = 2    /* a note on without an id gets a stand-in (mpe_decode_init's counter and origin) */
};
/* Decoder events */
enum {
    MPE_EV_NOTE_ON = 1,     /* chan, note, velocity, id */
    MPE_EV_NOTE_OFF = 2,    /* chan, note, velocity (the release velocity), id (0: the key's oldest note's) */
    MPE_EV_POLY_PRESSURE = 3,   /* chan, note, value 0..1, id (the caller's, MPE_DEC_NOTES: the note's) */
    MPE_EV_EXPR = 4,        /* a channel's expression (plain or member): chan, dim, value */
    MPE_EV_MASTER = 5,      /* a zone master's expression: chan (the master), zone, dim, value */
    MPE_EV_NOTE_EXPR = 6,   /* MPE_DEC_NOTES: a note's expression: chan, note, id, dim, value, master (its zone
                               master's part), start (a note on's starting value) */
    MPE_EV_SUSTAIN = 7,     /* the sustain pedal: chan, on */
    MPE_EV_ALL_OFF = 8,     /* all notes off / all sound off (CC 123, 120): chan; master 1 (a zone master's): its whole
                               zone, zone; else that channel's notes only */
    MPE_EV_ZONES = 9        /* the input's zones or bend ranges changed (an MCM, RPN 0's data entry): chan, changed
                               (MPE_CC_ZONES, MPE_CC_RANGE bits); the zones now in mpe_decoder.zones */
};
/* What to pass on of the message (mpe_decode's pass) */
enum {
    MPE_PASS_NONE = 0,      /* nothing (notes, expression of a member or plain channel, an MCM) */
    MPE_PASS_MASTER = 1,    /* the message on the output's master channel (mpe_pass_master) */
    MPE_PASS_RAW = 2        /* the message unchanged (system messages, running status, short ones) */
};

/* Notes kept at most (MPE_DEC_NOTES) and events of one message at most */
#define MPE_DEC_MAX_NOTES 32
#define MPE_DEC_MAX_EVENTS (MPE_DIMS * (MPE_DEC_MAX_NOTES + 1) + 1)

/* Values: bend in semitones (the channel's bend range), pressure and timbre 0..1 */
typedef struct {
    uint8_t kind;           /* MPE_EV_* */
    uint8_t chan;           /* the input channel */
    uint8_t note;           /* NOTE_ON, NOTE_OFF, POLY_PRESSURE, NOTE_EXPR */
    uint8_t velocity;       /* NOTE_ON; NOTE_OFF: the release velocity */
    uint8_t dim;            /* EXPR, MASTER, NOTE_EXPR: MPE_DIM_* */
    uint8_t zone;           /* MASTER, NOTE_EXPR (master), ALL_OFF (master): 0 lower, 1 upper */
    uint8_t master;         /* NOTE_EXPR: the zone master's part; ALL_OFF: the whole zone (a master's) */
    uint8_t on;             /* SUSTAIN: down; NOTE_EXPR: a note on's starting value */
    uint8_t reset;          /* EXPR, MASTER, NOTE_EXPR: back to rest by reset all controllers (CC 121) */
    uint8_t changed;        /* ZONES: MPE_CC_ZONES (the zones), MPE_CC_RANGE (a bend range) bits */
    uint32_t id;
    double value;
} mpe_event;

typedef struct {
    mpe_zones zones;
    int options;            /* MPE_DEC_* */
    uint32_t* counter;      /* MPE_DEC_STANDINS: the caller's counter (the last stand-in's) */
    uint32_t origin;        /* ... and the stand-ins' origin (1..7) */
    double ch_val[16][MPE_DIMS];        /* each channel's expression now */
    double master_val[2][MPE_DIMS];     /* each zone master's (lower, upper) */
    int sustain;            /* the pedal (MPE_DEC_NOTES: released notes keep sounding) */
    /* MPE_DEC_NOTES: the sounding notes, oldest first */
    int n_notes;
    uint32_t n_id[MPE_DEC_MAX_NOTES];
    uint8_t n_chan[MPE_DEC_MAX_NOTES], n_key[MPE_DEC_MAX_NOTES];
    uint8_t n_released[MPE_DEC_MAX_NOTES];      /* its note off came, the pedal holds it */
} mpe_decoder;

/* A decoder (no zones, plain; zones.learn 0), options MPE_DEC_*; counter and origin: MPE_DEC_STANDINS' stand-ins
   (counter NULL: none); bend ranges plain and member (semitones) */
void mpe_decode_init(mpe_decoder* d, int options, uint32_t* counter, uint32_t origin, double plain_range,
                     double member_range);
/* Forget the notes and the expression (the zones stay) */
void mpe_decode_reset(mpe_decoder* d);
/* One MIDI message (size bytes) with its note id (0: none): its events into out (MPE_DEC_MAX_EVENTS at most), their
   number returned; *pass (may be NULL): MPE_PASS_* */
int mpe_decode(mpe_decoder* d, const uint8_t* msg, uint32_t size, uint32_t id, mpe_event* out, int* pass);
/* A new note's starting expression on a channel: its channel's values into ch (MPE_DIMS), its zone master's into
   master (a zone's channel: returns 1; a plain channel 0, master untouched) */
int mpe_decode_note_start(const mpe_decoder* d, uint8_t chan, double* ch, double* master);
/* The message to pass on the output's master channel master (0..15: 0 a lower zone's, 15 an upper's;
   mpe_encode_master): out (3 bytes), its size returned (channel pressure 2, pitch bend and control changes 3, the
   rest as it came, at most 3) */
int mpe_pass_master(const uint8_t* msg, uint32_t size, uint8_t master, uint8_t* out);
/* The next stand-in id of a counter (skipping 0 when it wraps) */
static inline uint32_t mpe_standin_id(uint32_t* counter, uint32_t origin) {
    *counter = (*counter + 1) & MPE_ID_COUNTER_MASK;
    if (!*counter)
        *counter = 1;
    return ((origin & 7u) << MPE_ID_ORIGIN_SHIFT) | *counter;
}

#ifdef __cplusplus
}
#endif

#endif
