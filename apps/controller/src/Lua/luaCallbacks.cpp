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

#include "luaCallbacks.h"
#include "Control.h"
#include "Preset.h"
#include "ContextState.h"
#include "luaContext.h"
#include <algorithm>
#include <deque>
#include <vector>

namespace
{
    /* The registry of the control's preset's context (each preset context
     * has one: its functions live in its own Lua state), or nullptr for a
     * control that belongs to no context. */
    ControlCallbackRegistry *registryOf(const Control &control)
    {
        const Preset *preset = control.getPreset();
        return ((preset && preset->context && preset->context->state)
                    ? &preset->context->state->callbacks
                    : nullptr);
    }

    ControlCallbackRegistry &registryOf(lua_State *L)
    {
        return (ctx(L).state->callbacks);
    }

    std::deque<ControlCallbacks>::iterator lowerBound(ControlCallbackRegistry &r,
                                                      uint16_t controlId)
    {
        return (std::lower_bound(r.callbacks.begin(),
                                 r.callbacks.end(),
                                 controlId,
                                 [](const ControlCallbacks &entry, uint16_t id) {
                                     return (entry.controlId < id);
                                 }));
    }

    void pushFunctions(lua_State *L)
    {
        ControlCallbackRegistry &r = registryOf(L);

        if (r.functionsRef == LUA_NOREF) {
            lua_newtable(L);
            lua_pushvalue(L, -1);
            r.functionsRef = luaL_ref(L, LUA_REGISTRYINDEX);
        } else {
            lua_rawgeti(L, LUA_REGISTRYINDEX, r.functionsRef);
        }
    }
} // namespace

ControlCallbacks *findControlCallbacks(const Control &control)
{
    ControlCallbackRegistry *r = registryOf(control);

    if (!r) {
        return (nullptr);
    }

    const uint16_t controlId = control.getId();
    auto entry = lowerBound(*r, controlId);

    return (((entry == r->callbacks.end()) || (entry->controlId != controlId))
                ? nullptr
                : &*entry);
}

ControlCallbacks &controlCallbacks(lua_State *L, const Control &control)
{
    ControlCallbackRegistry &r = registryOf(L);
    const uint16_t controlId = control.getId();
    auto entry = lowerBound(r, controlId);

    if ((entry == r.callbacks.end()) || (entry->controlId != controlId)) {
        entry = r.callbacks.insert(entry, ControlCallbacks{ controlId });
    }

    return (*entry);
}

namespace
{
    bool has(const Control &control, uint16_t ControlCallbacks::*which)
    {
        const ControlCallbacks *entry = findControlCallbacks(control);

        return (entry && (entry->*which != ControlCallbacks::none));
    }
} // namespace

bool hasPaintCallback(const Control &control)
{
    return (has(control, &ControlCallbacks::paint));
}

bool hasTouchCallback(const Control &control)
{
    return (has(control, &ControlCallbacks::touch));
}

bool hasPotCallback(const Control &control)
{
    return (has(control, &ControlCallbacks::pot));
}

bool hasPotTouchCallback(const Control &control)
{
    return (has(control, &ControlCallbacks::potTouch));
}

bool hasSwitchCallback(const Control &control)
{
    return (has(control, &ControlCallbacks::switchPress));
}

uint16_t retainCallbackFunction(lua_State *L)
{
    std::vector<uint16_t> &uses = registryOf(L).uses;

    pushFunctions(L);
    lua_pushvalue(L, -2);

    if (lua_rawget(L, -2) == LUA_TNUMBER) {
        const uint16_t slot = (uint16_t)lua_tointeger(L, -1);

        lua_pop(L, 3);
        uses[slot]++;
        return (slot);
    }

    lua_pop(L, 1);

    if (uses.empty()) {
        uses.push_back(0);
    }

    /* The first slot a released function left, or a new one. */
    uint16_t slot = 1;

    while ((slot < uses.size()) && (uses[slot] != 0)) {
        slot++;
    }

    if (slot == uses.size()) {
        if (slot == UINT16_MAX) {
            lua_pop(L, 2);
            luaL_error(L, "too many callback functions");
            return (ControlCallbacks::none);
        }
        uses.push_back(0);
    }

    lua_pushvalue(L, -2);
    lua_rawseti(L, -2, slot);
    lua_pushvalue(L, -2);
    lua_pushinteger(L, slot);
    lua_rawset(L, -3);
    lua_pop(L, 2);

    uses[slot] = 1;
    return (slot);
}

void releaseCallbackFunction(lua_State *L, uint16_t slot)
{
    std::vector<uint16_t> &uses = registryOf(L).uses;

    if ((slot == ControlCallbacks::none) || (slot >= uses.size())
        || (uses[slot] == 0)) {
        return;
    }

    if (--uses[slot] > 0) {
        return;
    }

    pushFunctions(L);
    lua_rawgeti(L, -1, slot);
    lua_pushnil(L);
    lua_rawset(L, -3);
    lua_pushnil(L);
    lua_rawseti(L, -2, slot);
    lua_pop(L, 1);
}

bool pushCallbackFunction(lua_State *L, uint16_t slot)
{
    const int functionsRef = registryOf(L).functionsRef;

    if ((slot == ControlCallbacks::none) || (functionsRef == LUA_NOREF)) {
        return (false);
    }

    lua_rawgeti(L, LUA_REGISTRYINDEX, functionsRef);
    lua_rawgeti(L, -1, slot);
    lua_remove(L, -2);

    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        return (false);
    }

    return (true);
}

void clearControlCallbacks(PresetContext &context)
{
    ControlCallbackRegistry &r = context.state->callbacks;
    lua_State *L = context.L;

    if (L) {
        for (const auto &entry : r.callbacks) {
            if (entry.userdata != ControlCallbacks::none) {
                luaL_unref(L, LUA_REGISTRYINDEX, entry.userdata);
            }
        }

        if (r.functionsRef != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, r.functionsRef);
        }
    }

    /* Given back, not only emptied: the next preset may have no script. */
    r.callbacks.clear();
    r.callbacks.shrink_to_fit();
    r.uses.clear();
    r.uses.shrink_to_fit();
    r.functionsRef = LUA_NOREF;
}
