/* ******************************************************************************
 * ZYNTHIAN PROJECT: zynmpe, a shared MPE library: a note's expression as a note ring's UMP record and back
 *
 * The decoder's per-note expression (MPE_EV_NOTE_EXPR, mpe_decode with MPE_DEC_NOTES) is what the note rings carry
 * as N3's expression records (zynring.h "Per-note expression": flag ZYNRING_MIDI_UMP, one MIDI 2.0 UMP message
 * addressed by the record's note id): pitch as per-note pitch bend over +-ZYNRING_UMP_BEND_SEMITONES (the offset
 * from the note's key: the member channel's bend in semitones, clamped), pressure as poly pressure, timbre as
 * registered per-note controller 74 (0..1). A zone master's part (the event's master flag) isn't a note's own: it
 * stays a channel message (MIDI 1.0 bytes, ZYNRING_MIDI_MASTER) and isn't converted.
 *
 * Needs zynring.h on the include path (zynthian-ui's zynlibs/, zyncoder's master copy; vendor both).
 *
 * Plain C, no state, no allocation; usable from C++.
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

#ifndef ZYNMPE_UMP_H
#define ZYNMPE_UMP_H

#include <stdint.h>

#include "mpe_decode.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A note's expression (MPE_EV_NOTE_EXPR of a member or plain channel: master 0) as an expression record's data (8
   bytes; the UMP's note: the event's, the sounding key): 1 written (*clamped, may be NULL: 1 if the value was out of
   range), 0 not one (another event, a zone master's part) */
int mpe_note_expr_to_ump(const mpe_event* e, uint8_t* data, int* clamped);
/* An expression record's data (8 bytes) with its note id as MPE_EV_NOTE_EXPR (chan: the caller's, e.g. the record's
   src_chan; note: the UMP's; master 0, on 0): 1, or 0 if it isn't one of the three (a reserved controller, another
   message: e untouched) */
int mpe_ump_to_note_expr(const uint8_t* data, uint32_t id, uint8_t chan, mpe_event* e);

#ifdef __cplusplus
}
#endif

#endif
