/* ******************************************************************************
 * ZYNTHIAN PROJECT: zynmpe, a shared MPE library: the voice allocators (zynmod's ZM modulators and MPE expander)
 *
 * Notes in, voice events out (zyngine/zynmod_modulators.py MonoAllocator, PolyAllocator): a note
 * on or off gives the voice events the modulators' voices take ("on": a voice takes a note,
 * legato when its gate was open already; "off": a voice's gate closes; "keyup": the key of a
 * voice's note was released while the sustain pedal holds it, the gate stays open). The
 * modulators keep their state per voice (design: zynthian-stuff
 * research/2026-12-19-modulation-chains-and-graph-design.md §4.3); the allocator decides which
 * voice plays which note.
 *
 * - ZM_ALLOC_MONO: one voice, last-note priority, legato (a mono modulation chain).
 * - ZM_ALLOC_POLY: N voices (the MPE expander, design §4.2: one MPE member channel per voice).
 *   A voice released by its note off is "releasing" (ZM_VS_RELEASED: the synth's voice may still
 *   sound) until it ends (zm_alloc_end: the synth's note end, CLAP's NOTE_END, or the expander's
 *   release time; ZM_VS_ENDED). A note takes the oldest free voice (idle or ended; never used counts as
 *   oldest, then released longest ago), else the oldest releasing one (released longest ago; its ON
 *   says "releasing"), else it steals the voice whose note started first (held or sustained alike).
 *   This is the order of synths that allocate "oldest released, then oldest held" (AMYX), so with the
 *   same voice count the expander's voices and the synth's stay together; with the synth's note ends
 *   a voice whose sound goes on isn't taken while another is silent. The sustain pedal keeps released keys'
 *   voices busy (their gates open) until it lifts. Option ZM_ALLOC_LEGATO: a steal is legato (the
 *   modulators don't restart) and a voice whose note is released takes the newest stolen note
 *   still held (legato), as the mono allocator returns to a held note. docs/zynmod.md "MPE
 *   expander".
 *   Notes are keyed by their id (zynthian-stuff research/2026-12-22-note-ids-design.md §4.3): a
 *   note on comes with its id (zynseq's, the router's) or 0, and then gets a stand-in id
 *   (ZM_ID_STANDIN | a counter of the allocator's); its note off releases the voice of its id. A
 *   note off whose id no voice has (0, or an id that never reached the note on: a transposing
 *   chain, a MIDI tool) releases the oldest voice of its key (channel and note), so a note off is
 *   never dropped and no voice sticks. A second note on of a key that sounds: a new voice of its
 *   own, the key's note offs end its notes oldest first (FIFO, the default); with the option
 *   ZM_ALLOC_RETRIGGER the key's voice restarts and takes the new id (one key one note: MIDI 1.0's
 *   reading, a stutter's retrigger), then the key's first note off ends it. The voice events carry
 *   the voice's id.
 * - ZM_ALLOC_MONO keeps its held notes by id the same way (FIFO: a key held twice needs two note
 *   offs; ZM_ALLOC_RETRIGGER: one).
 *
 * Moved from zynmod (zynmod_voices.h until 2026-12-23) into zynmpe (docs/zynmpe.md "mpe_alloc"): its API and
 * behaviour as there; zynmod's parity tests (zyngine/zynmod_modulators.py's allocators) check it. Plain C, no
 * allocation, no locks: a process callback runs it on the MIDI events of a cycle; usable from C++.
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

#ifndef ZYNMPE_ALLOC_H
#define ZYNMPE_ALLOC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Voices of an allocator at most (ZYNMOD_ZM_MAX_VOICES; MPE has 15 member channels) */
#define ZM_ALLOC_MAX_VOICES 16
/* Voice events per allocator call at most (the pedal lifted with the legato return: two per voice) */
#define ZM_ALLOC_MAX_EVENTS (2 * ZM_ALLOC_MAX_VOICES + 2)
/* Stolen notes kept for the legato return (the newest) */
#define ZM_ALLOC_MAX_STOLEN 32

enum { ZM_ALLOC_MONO = 0, ZM_ALLOC_POLY = 1 };
/* Options (ZM_ALLOC_LEGATO: poly only) */
enum { ZM_ALLOC_LEGATO = 1, ZM_ALLOC_RETRIGGER = 2 };
/* Note ids (zynthian-stuff research/2026-12-22-note-ids-design.md §2.3): origin << 28 | counter, bit 31 0
   (a valid CLAP note_id), 0 none. Origins: 1 zynseq, 2 the router, 3 the allocator's stand-ins, 4 Anton */
#define ZM_ID_ORIGIN_SHIFT 28
#define ZM_ID_COUNTER_MASK 0x0FFFFFFFu
#define ZM_ID_ORIGIN(id) (((id) >> ZM_ID_ORIGIN_SHIFT) & 7u)
#define ZM_ID_STANDIN (3u << ZM_ID_ORIGIN_SHIFT)
/* Notes held at most by the mono allocator (a key may be held more than once) */
#define ZM_ALLOC_MAX_HELD 128
/* Voice events; ZM_VEV_PRESSURE (a voice's aftertouch) and ZM_VEV_EXPR (its incoming expression) come
   from the expander, not the allocator */
enum { ZM_VEV_ON = 1, ZM_VEV_OFF = 2, ZM_VEV_KEYUP = 3, ZM_VEV_PRESSURE = 4, ZM_VEV_EXPR = 5 };
/* ZM_VEV_EXPR's dimension: the voice's member (or plain) channel's, or an MPE input's master channel's */
enum { ZM_XD_BEND = 0, ZM_XD_PRESSURE = 1, ZM_XD_TIMBRE = 2, ZM_XD_MASTER = 3 };   /* + ZM_XD_MASTER: master */
/* CC74's resting value (timbre: the centre) */
#define ZM_TIMBRE_REST (64.0 / 127.0)
/* A poly voice's state */
enum { ZM_VS_IDLE = 0, ZM_VS_HELD = 1, ZM_VS_SUSTAINED = 2,
       ZM_VS_RELEASED = 3,              /* releasing: its note off came, its sound may go on (until zm_alloc_end) */
       ZM_VS_ENDED = 4 };               /* released and ended: free */

typedef struct {
    uint8_t kind;                        /* ZM_VEV_* */
    uint8_t voice;
    uint8_t note, velocity;              /* ON; OFF, KEYUP (poly): the note */
    uint8_t legato;                      /* ON: the voice's gate was open (no restart) */
    uint8_t chan;                        /* poly: the note's input channel */
    uint8_t value;                       /* PRESSURE: 0..127 */
    uint8_t steal;                       /* poly ON/OFF: a steal (OFF: the stolen note's) */
    uint8_t rvel;                        /* OFF, KEYUP: the release velocity (the note off's; 64 without one:
                                            a note on with velocity 0, steals, all notes off, a restart) */
    uint8_t dim;                         /* EXPR: ZM_XD_* (+ ZM_XD_MASTER) */
    uint8_t releasing;                   /* poly ON: the voice was releasing (not ended: its sound may go on) */
    uint32_t id;                         /* ON, OFF, KEYUP: the note's id (a stand-in for a note on without one) */
    double x;                            /* EXPR: bend in bend ranges (-1..1: the member channel's range),
                                            pressure 0..1, timbre (CC74) 0..1 */
} zm_voice_event;

#ifdef __cplusplus
static_assert(sizeof(zm_voice_event) == 24, "zm_voice_event layout (zynmod.py VoiceEventC)");
#else
_Static_assert(sizeof(zm_voice_event) == 24, "zm_voice_event layout (zynmod.py VoiceEventC)");
#endif

/* A note off's release velocity without one (MIDI: a note on with velocity 0 means 64) */
#define ZM_RELEASE_VEL 64

typedef struct {
    int kind;                            /* ZM_ALLOC_* */
    int voice_count;
    int options;                         /* ZM_ALLOC_LEGATO, ZM_ALLOC_RETRIGGER */
    uint32_t standin;                    /* the last stand-in id's counter */
    /* mono: the notes held, oldest first */
    int n_held;
    uint8_t held_note[ZM_ALLOC_MAX_HELD], held_vel[ZM_ALLOC_MAX_HELD];
    uint32_t held_id[ZM_ALLOC_MAX_HELD];
    /* poly: per voice its note's id (the key of the allocation), its key (chan << 7 | note: expression
       follows the channel, a note off without its id the key), velocity, state, start and release time */
    uint32_t v_id[ZM_ALLOC_MAX_VOICES];
    uint16_t v_key[ZM_ALLOC_MAX_VOICES];
    uint8_t v_vel[ZM_ALLOC_MAX_VOICES];
    uint8_t v_rvel[ZM_ALLOC_MAX_VOICES];   /* a sustained voice's key's release velocity (for its OFF) */
    uint8_t v_state[ZM_ALLOC_MAX_VOICES];
    uint32_t v_on[ZM_ALLOC_MAX_VOICES], v_off[ZM_ALLOC_MAX_VOICES];
    uint32_t clock;                      /* counts the allocator's events (the times above) */
    int sustain;
    int last_voice;                      /* the voice of the newest "on" (0 before any) */
    /* poly, legato: keys whose voice was stolen while they were held, oldest first */
    int n_stolen;
    uint16_t st_key[ZM_ALLOC_MAX_STOLEN];
    uint32_t st_id[ZM_ALLOC_MAX_STOLEN];
    uint8_t st_vel[ZM_ALLOC_MAX_STOLEN];
} zm_allocator;

/* An allocator with options (ZM_ALLOC_*) */
void zm_alloc_init(zm_allocator* a, int kind, int options);
/* A poly allocator of voices (1..ZM_ALLOC_MAX_VOICES) with options; every voice idle */
void zm_alloc_init_poly(zm_allocator* a, int voices, int options);
int zm_alloc_voice_count(const zm_allocator* a);
/* Each returns the number of events written to out (ZM_ALLOC_MAX_EVENTS at most). chan: the note's input
   channel (mono ignores it); id: the note's (0: a note on gets a stand-in, a note off takes the oldest
   voice of its key); rvel: the note off's release velocity (ZM_RELEASE_VEL for a note on with velocity 0),
   carried by its OFF / KEYUP */
int zm_alloc_note_on_id(zm_allocator* a, uint8_t chan, uint8_t note, uint8_t velocity, uint32_t id,
                        zm_voice_event* out);
int zm_alloc_note_off_id(zm_allocator* a, uint8_t chan, uint8_t note, uint8_t rvel, uint32_t id, zm_voice_event* out);
/* The sustain pedal (poly; mono ignores it) */
int zm_alloc_sustain(zm_allocator* a, int on, zm_voice_event* out);
int zm_alloc_all_off(zm_allocator* a, zm_voice_event* out);
/* The voice playing a key now (held or sustained; the newest note of the key), -1 none */
int zm_alloc_voice_of_key(const zm_allocator* a, uint8_t chan, uint8_t note);
/* The voice playing the note of an id now (held or sustained), -1 none */
int zm_alloc_voice_of_id(const zm_allocator* a, uint32_t id);
/* Poly: a voice's state (ZM_VS_*) */
int zm_alloc_voice_state(const zm_allocator* a, int voice);
/* Poly: a releasing voice ended (the synth's note end, or the release time): free. 1 if it was releasing, else 0 */
int zm_alloc_end(zm_allocator* a, int voice);

#ifdef __cplusplus
}
#endif

#endif
