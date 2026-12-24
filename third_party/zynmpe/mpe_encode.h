/* ******************************************************************************
 * ZYNTHIAN PROJECT: zynmpe, a shared MPE library: encoding voices as MPE member channels
 *
 * Voices (mpe_alloc's voice events) and per-voice expression in, an MPE synth's MIDI out (docs/zynmpe.md
 * "mpe_encode"): the lower zone (the default), voice v on member channel v + 2 (0-based: v + 1), the master channel 1;
 * or the upper zone (mpe_encode_set_zone), voice v on member channel 15 - v (0-based: 14 - v), the master 16.
 *
 * - The setup: the MPE configuration message (RPN 6 on the zone's master channel: a member channel per voice, the null
 *   RPN) and, if asked, the pitch bend sensitivity (RPN 0, semitones and cents) of the master channel and each
 *   member channel after it (an MCM resets them to 2 and 48). Requests: a caller's counter (any thread may bump it);
 *   a setup is due while the counter differs from the one served last (mpe_encode_due), a changed bend setup asks
 *   for one (mpe_encode_set_bend).
 * - Notes: a voice's note on / off on its member channel (a note on velocity 0 as 1; a steal's note off with
 *   MPE_RELEASE_VEL, else the release velocity); a legato return ends the old note first; with the choke option a
 *   voice taken while it still sounds (a steal) or is releasing (mpe_alloc's voice states: its synth voice may still
 *   sound) gets all sound off (CC 120) on its member channel before its new note (clapjack: a NOTE_CHOKE).
 * - Expression: a voice's pitch in semitones over the member channels' bend range (14 bits, centred), pressure (0..1:
 *   channel pressure), a CC (0..1, e.g. CC74 timbre), quantised (the value to compare with the last one sent).
 * - The end: every sounding note off and the bends centred (an expander going away).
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

#ifndef ZYNMPE_ENCODE_H
#define ZYNMPE_ENCODE_H

#include <stdint.h>

#include "mpe_alloc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Voices at most (a member channel each: v + 1, 0-based, upper 14 - v; 15 the MPE maximum, a 16th wraps onto the
   master) */
#define MPE_ENC_MAX_VOICES ZM_ALLOC_MAX_VOICES
/* Messages of one voice event at most, of the setup at most (the MCM, RPN 0 on 16 channels) */
#define MPE_ENC_MAX_VOICE_MSGS 3
#define MPE_ENC_MAX_SETUP_MSGS (5 + 16 * 6)
/* Expression kinds (mpe_encode_expr) */
enum { MPE_ENC_PITCH = 0, MPE_ENC_PRESSURE = 1, MPE_ENC_CC = 2 };
/* The output's zone (mpe_encode_set_zone) */
enum { MPE_ENC_LOWER = 0, MPE_ENC_UPPER = 1 };

/* A MIDI message (channel messages: 3 bytes at most) */
typedef struct {
    uint8_t data[3];
    uint8_t size;
} mpe_msg;

typedef struct {
    int voices;                         /* the member channels (1..MPE_ENC_MAX_VOICES) */
    int zone;                           /* MPE_ENC_LOWER (master 1, members 2 up), _UPPER (master 16, 15 down) */
    int note[MPE_ENC_MAX_VOICES];       /* the note sounding on each voice's member channel (its note off not sent
                                           yet), -1 */
    uint32_t served;                    /* the setup request served last */
    double bend[3];                     /* the bend setup last set: send (0/1), the member and master ranges */
} mpe_encoder;

/* An encoder of voices (1..MPE_ENC_MAX_VOICES): the lower zone, no note sounding, the bend setup off, request 0
   served */
void mpe_encode_init(mpe_encoder* e, int voices);
/* Another voice count (the notes as they are: end them first) */
void mpe_encode_set_voices(mpe_encoder* e, int voices);
/* The output's zone, MPE_ENC_LOWER or _UPPER (the notes as they are: end them first, mpe_encode_end). Returns 1 if
   it changed: ask for a setup (its MCM on the new zone's master) */
int mpe_encode_set_zone(mpe_encoder* e, int zone);
/* The bend setup: send (RPN 0 after the MCM), the member channels' and the master channel's range (semitones,
   0..96). Returns 1 if it changed (send turned on or off, or a range changed while sent): ask for a setup */
int mpe_encode_set_bend(mpe_encoder* e, int send, double member_range, double master_range);
/* Whether a setup is due for the request counter's value req */
static inline int mpe_encode_due(const mpe_encoder* e, uint32_t req) {
    return req != e->served;
}
/* The setup (the MCM, then RPN 0 if sent) into out (MPE_ENC_MAX_SETUP_MSGS at most), req served; their number */
int mpe_encode_setup(mpe_encoder* e, uint32_t req, mpe_msg* out);
/* A voice event's messages (ON, OFF, KEYUP; others none) into out (MPE_ENC_MAX_VOICE_MSGS at most); choke: the choke
   option; their number */
int mpe_encode_voice(mpe_encoder* e, const zm_voice_event* ev, int choke, mpe_msg* out);
/* The end: each sounding note's off and each voice's bend centred, into out (2 per voice at most); their number */
int mpe_encode_end(mpe_encoder* e, mpe_msg* out);
/* A voice's member channel (0-based): lower v + 1, upper 14 - v (a 16th voice: the master's) */
static inline uint8_t mpe_encode_chan(const mpe_encoder* e, int voice) {
    return (uint8_t)((e->zone == MPE_ENC_UPPER ? 14 - voice : voice + 1) & 0x0F);
}
/* The zone's master channel (0-based): lower 0, upper 15 (mpe_pass_master's) */
static inline uint8_t mpe_encode_master(const mpe_encoder* e) {
    return e->zone == MPE_ENC_UPPER ? 15 : 0;
}
/* A member channel's voice (0-based channel), -1 (not one of the encoder's member channels) */
static inline int mpe_encode_voice_of(const mpe_encoder* e, uint8_t chan) {
    int v = e->zone == MPE_ENC_UPPER ? 14 - (int)(chan & 0x0F) : (int)(chan & 0x0F) - 1;
    return v >= 0 && v < e->voices ? v : -1;
}
/* A bend of value semitones over range as the 14-bit value (8192 the centre; range <= 0: the centre) */
int mpe_encode_bend14(double value, double range);
/* A voice's expression as its message on channel ch: kind MPE_ENC_*, cc (MPE_ENC_CC), value (pitch: semitones over
   bend_range; pressure, CC: 0..1). m: 3 bytes; *q the quantised value (to compare with the last sent); the size */
int mpe_encode_expr(int kind, int cc, double value, double bend_range, uint8_t ch, uint8_t* m, int* q);

#ifdef __cplusplus
}
#endif

#endif
