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
 * @file luaMk2.cpp
 *
 * @brief The mk2 firmware's Lua names the mk1 did not have. See luaMk2.h.
 */

#include "luaMk2.h"
#include "Preset.h"
#include "MainDelegate.h"
#include "ParameterMap.h"

extern Preset *luaPreset;
extern MainDelegate *luaDelegate;

namespace
{
    ControlValue *checkValue(lua_State *L, int index)
    {
        return (*reinterpret_cast<ControlValue **>(
            luaL_checkudata(L, index, "ControlValue")));
    }

    Control *checkControl(lua_State *L, int index)
    {
        return (*reinterpret_cast<Control **>(
            luaL_checkudata(L, index, "Control")));
    }

    /* The longest override text the mk2 shows. */
    constexpr size_t maxOverrideLength = 20;
} // namespace

/* --- ControlValue --- */

/**
 * The value, set and repainted, with nothing sent: no MIDI, no remote map,
 * no `function`. Clamped as setValue() clamps. The mk1's
 * parameterMap.updateValue() for the value's own message.
 */
int value_updateValue(lua_State *L)
{
    lua_settop(L, 2);

    ControlValue *value = checkValue(L, 1);
    const lua_Integer displayValue = luaL_checkinteger(L, 2);

    if (value == nullptr) {
        return (luaL_error(L, "failed: not a valid value"));
    }

    const lua_Integer held = (displayValue < value->getMin())   ? value->getMin()
                             : (displayValue > value->getMax()) ? value->getMax()
                                                                : displayValue;
    const Message &message = value->message;

    parameterMap.setValueSimple(message.getDeviceId(),
                                message.getType(),
                                message.getParameterNumber(),
                                value->translateValue((int16_t)held));
    return (0);
}

/** The Overlay the value shows, or nil. */
int value_getOverlay(lua_State *L)
{
    lua_settop(L, 1);

    ControlValue *value = checkValue(L, 1);

    if (value == nullptr) {
        return (luaL_error(L, "failed: not a valid value"));
    }

    Overlay *overlay = value->getOverlay();

    if (overlay == nullptr) {
        lua_pushnil(L);
        return (1);
    }
    luaLE_pushObject(L, "Overlay", overlay);
    return (1);
}

/** The override text, or "". */
int value_getOverride(lua_State *L)
{
    lua_settop(L, 1);

    ControlValue *value = checkValue(L, 1);

    if (value == nullptr) {
        return (luaL_error(L, "failed: not a valid value"));
    }
    lua_pushstring(L, value->isLabelSet() ? value->getLabel() : "");
    return (1);
}

/* --- Control --- */

/**
 * setOverride(text [, valueId]): the text shown in place of the value, at
 * most 20 characters; an empty text cancels it. The value's own
 * overrideValue() and cancelOverride().
 */
int control_setOverride(lua_State *L)
{
    const int arguments = lua_gettop(L);
    lua_settop(L, 3);

    Control *control = checkControl(L, 1);
    const char *text = luaL_checkstring(L, 2);
    const char *valueId = (arguments >= 3 && !lua_isnil(L, 3))
                              ? luaL_checkstring(L, 3)
                              : "value";

    if (control == nullptr) {
        return (luaL_error(L, "failed: not a valid control"));
    }

    char shown[maxOverrideLength + 1];
    copyString(shown, text, maxOverrideLength);

    const ControlValue &value = control->getValueByValueId(valueId);
    luaDelegate->setControlValueLabel(
        control->getId(), value.getHandle(), shown);
    return (0);
}

/** getOverride([valueId]): the override text, or "". */
int control_getOverride(lua_State *L)
{
    const int arguments = lua_gettop(L);
    lua_settop(L, 2);

    Control *control = checkControl(L, 1);
    const char *valueId = (arguments >= 2 && !lua_isnil(L, 2))
                              ? luaL_checkstring(L, 2)
                              : "value";

    if (control == nullptr) {
        return (luaL_error(L, "failed: not a valid control"));
    }

    const ControlValue &value = control->getValueByValueId(valueId);
    lua_pushstring(L, value.isLabelSet() ? value.getLabel() : "");
    return (1);
}

/** cancelOverride([valueId]) */
int control_cancelOverride(lua_State *L)
{
    const int arguments = lua_gettop(L);
    lua_settop(L, 2);

    Control *control = checkControl(L, 1);
    const char *valueId = (arguments >= 2 && !lua_isnil(L, 2))
                              ? luaL_checkstring(L, 2)
                              : "value";

    if (control == nullptr) {
        return (luaL_error(L, "failed: not a valid control"));
    }

    const ControlValue &value = control->getValueByValueId(valueId);
    luaDelegate->setControlValueLabel(control->getId(), value.getHandle(), "");
    return (0);
}
