/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*
* This product includes software developed by the
* Electra One Project (http://electra.one/).
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.
*/

/**
 * @file luaPaint.h
 *
 * @brief The paint callback being run, and the paint purity check.
 *
 * A paint callback is meant to draw and nothing else: whatever a control
 * shows should follow from its values and the script's own state. The
 * graphics library already refuses to draw outside a paint; the purity check
 * is the other direction - a binding with a side effect (a value set, MIDI
 * sent, a timer started, data persisted, a page switched, another control
 * repainted, ...) notices that it was called from inside a paint.
 *
 * Every such binding starts with LUA_PAINT_PURITY(L, "api"). Outside a paint
 * that is the one test of a flag. Inside one it hands the call to
 * luaPaintImpureCall(), which reports it (the host: host/bsp/hostpurity.cpp,
 * rate-limited warnings and counts) and says whether the call may go ahead.
 * A refused call returns nothing to the script (nil) without doing anything:
 * raising an error instead would abort the rest of the paint, and a paint
 * cut short draws half a control.
 */

#pragma once

#include <stdint.h>

extern "C" {
#include "lua.h"
}

/**
 * @brief The paint being run: set by a LuaGraphicsScope (luaGraphics.h)
 *        for as long as a control's paint callback runs.
 */
struct LuaPaint {
    bool running = false;
    /* the painting control's context (luaContext.h contextTag: 1-72) */
    int slot = 0;
    uint16_t controlId = 0;
};

extern LuaPaint luaPaint;

/**
 * @brief A call with a side effect made from inside a paint (@p api names
 *        it, "midi.sendNoteOn", "value:setValue"): reported, and true when
 *        it may go ahead.
 */
bool luaPaintImpureCall(lua_State *L, const char *api);

/** @brief The first line of a binding with a side effect. */
#define LUA_PAINT_PURITY(L, api)                                               \
    do {                                                                       \
        if (luaPaint.running && !luaPaintImpureCall((L), (api))) {             \
            return (0);                                                        \
        }                                                                      \
    } while (0)
