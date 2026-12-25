/* ******************************************************************************
 * ZYNTHIAN PROJECT: zynmpe, a shared MPE library: a note's expression as a note ring's UMP record and back
 * (mpe_ump.h)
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

#include "mpe_ump.h"

#include <string.h>

#include "zynring.h"

_Static_assert((int)MPE_DIM_PITCH == (int)ZYNRING_EXPR_PITCH && (int)MPE_DIM_PRESSURE == (int)ZYNRING_EXPR_PRESSURE &&
                   (int)MPE_DIM_TIMBRE == (int)ZYNRING_EXPR_TIMBRE,
               "zynmpe's dimensions are zynring's expression kinds");

int mpe_note_expr_to_ump(const mpe_event* e, uint8_t* data, int* clamped) {
    if (e->kind != MPE_EV_NOTE_EXPR || e->master || e->dim >= MPE_DIMS)
        return 0;
    int c = zynring_ump_expr_encode(e->dim, e->note, e->value, data);
    if (c < 0)
        return 0;
    if (clamped)
        *clamped = c;
    return 1;
}

int mpe_ump_to_note_expr(const uint8_t* data, uint32_t id, uint8_t chan, mpe_event* e) {
    uint8_t note;
    double value;
    int kind = zynring_ump_expr_decode(data, &note, &value);
    if (kind == ZYNRING_EXPR_NONE)
        return 0;
    memset(e, 0, sizeof *e);
    e->kind = MPE_EV_NOTE_EXPR;
    e->chan = chan;
    e->note = note;
    e->id = id;
    e->dim = (uint8_t)kind;
    e->value = value;
    return 1;
}
