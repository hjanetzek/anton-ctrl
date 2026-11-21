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
#include "Colours.h"
#include "Hardware.h"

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

    Overlay *checkOverlay(lua_State *L, int index)
    {
        Overlay *overlay = *reinterpret_cast<Overlay **>(
            luaL_checkudata(L, index, "Overlay"));
        if (overlay == nullptr) {
            luaL_error(L, "failed: not a valid overlay");
        }
        return (overlay);
    }

    /* An item as the mk2 hands it out: { index (zero based), value, label,
     * color (only if it has one), hasBitmap (only if it has one) }. */
    void pushItem(lua_State *L, const ListDataItem &item, int index)
    {
        lua_newtable(L);
        lua_pushinteger(L, index);
        lua_setfield(L, -2, "index");
        lua_pushinteger(L, item.getValue());
        lua_setfield(L, -2, "value");
        lua_pushstring(L, item.isLabelEmpty() ? "" : item.getLabel());
        lua_setfield(L, -2, "label");
        if (item.hasColour()) {
            lua_pushinteger(L, Colours565::toRGB888(item.getColour565()));
            lua_setfield(L, -2, "color");
        }
        if (!item.isBitmapEmpty()) {
            lua_pushboolean(L, 1);
            lua_setfield(L, -2, "hasBitmap");
        }
    }

    /* A zero-based index argument, or -1 outside the overlay. */
    int checkIndex(lua_State *L, int argument, const Overlay &overlay)
    {
        lua_Integer index = luaL_checkinteger(L, argument);
        return ((index >= 0) && (index < overlay.getNumItems())) ? (int)index : -1;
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

/* --- Overlay: the mk2's object methods (indexes are zero based) --- */

int overlay_getId(lua_State *L)
{
    lua_settop(L, 1);
    lua_pushinteger(L, checkOverlay(L, 1)->getId());
    return (1);
}

int overlay_getNumItems(lua_State *L)
{
    lua_settop(L, 1);
    lua_pushinteger(L, checkOverlay(L, 1)->getNumItems());
    return (1);
}

int overlay_isEmpty(lua_State *L)
{
    lua_settop(L, 1);
    lua_pushboolean(L, checkOverlay(L, 1)->isEmpty());
    return (1);
}

/** Every item, in index order, as a Lua array (1-based; each item's own
 *  index is zero based). */
int overlay_getItems(lua_State *L)
{
    lua_settop(L, 1);
    Overlay *overlay = checkOverlay(L, 1);

    lua_newtable(L);
    for (uint16_t i = 0; i < overlay->getNumItems(); i++) {
        pushItem(L, overlay->getByIndex(i), i);
        lua_rawseti(L, -2, i + 1);
    }
    return (1);
}

int overlay_getItem(lua_State *L)
{
    lua_settop(L, 2);
    Overlay *overlay = checkOverlay(L, 1);
    int index = checkIndex(L, 2, *overlay);

    if (index < 0) {
        lua_pushnil(L);
    } else {
        pushItem(L, overlay->getByIndex(index), index);
    }
    return (1);
}

int overlay_getItemByValue(lua_State *L)
{
    lua_settop(L, 2);
    Overlay *overlay = checkOverlay(L, 1);
    int index = overlay->getIndexByValue((int16_t)luaL_checkinteger(L, 2));

    if (index < 0) {
        lua_pushnil(L);
    } else {
        pushItem(L, overlay->getByIndex(index), index);
    }
    return (1);
}

int overlay_getIndexByValue(lua_State *L)
{
    lua_settop(L, 2);
    Overlay *overlay = checkOverlay(L, 1);
    int index = overlay->getIndexByValue((int16_t)luaL_checkinteger(L, 2));

    if (index < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, index);
    }
    return (1);
}

int overlay_getValueByIndex(lua_State *L)
{
    lua_settop(L, 2);
    Overlay *overlay = checkOverlay(L, 1);
    int index = checkIndex(L, 2, *overlay);

    if (index < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, overlay->getValueByIndex(index));
    }
    return (1);
}

int overlay_getLabel(lua_State *L)
{
    lua_settop(L, 2);
    Overlay *overlay = checkOverlay(L, 1);
    int index = checkIndex(L, 2, *overlay);

    if (index < 0) {
        lua_pushnil(L);
    } else {
        ListDataItem item = overlay->getByIndex(index);
        lua_pushstring(L, item.isLabelEmpty() ? "" : item.getLabel());
    }
    return (1);
}

/** addItem({ value, label, color, bitmap }): the new item's index. */
int overlay_addItem(lua_State *L)
{
    lua_settop(L, 2);
    Overlay *overlay = checkOverlay(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);

    lua_getfield(L, 2, "value");
    int value = lua_isnil(L, -1) ? 0 : (int)luaL_checkinteger(L, -1);
    lua_getfield(L, 2, "label");
    const char *label = lua_isnil(L, -1) ? "" : luaL_checkstring(L, -1);
    lua_getfield(L, 2, "bitmap");
    const char *bitmap = lua_isnil(L, -1) ? nullptr : luaL_checkstring(L, -1);
    lua_getfield(L, 2, "color");
    bool colourIsSet = !lua_isnil(L, -1);
    uint16_t colour =
        colourIsSet ? Colours888::toRGB565((uint32_t)luaL_checkinteger(L, -1)) : 0;

    overlay->addItem((int16_t)value, label, bitmap, colour, colourIsSet);
    lua_settop(L, 0);
    lua_pushinteger(L, overlay->getNumItems() - 1);
    return (1);
}

/** toTable(): { id, items = { ... } }, a colour as an "RRGGBB" string. */
int overlay_toTable(lua_State *L)
{
    lua_settop(L, 1);
    Overlay *overlay = checkOverlay(L, 1);

    lua_newtable(L);
    lua_pushinteger(L, overlay->getId());
    lua_setfield(L, -2, "id");
    lua_newtable(L);
    for (uint16_t i = 0; i < overlay->getNumItems(); i++) {
        ListDataItem item = overlay->getByIndex(i);
        pushItem(L, item, i);
        if (item.hasColour()) {
            char text[8];
            snprintf(text, sizeof(text), "%06lX",
                     (unsigned long)Colours565::toRGB888(item.getColour565()));
            lua_pushstring(L, text);
            lua_setfield(L, -2, "color");
        }
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "items");
    return (1);
}

/* --- snapshots: the mk2's module, over the snapshots the window keeps ---
 *
 * Undocumented; the signatures are the published presets': banks and slots
 * count from 1 (Euclidean: "snapshots.save/load are 1-based and raise
 * outside their range"); 12 banks of 36 slots, as the mk1's window has
 * them. save(bank, slot [, name [, colour]]), load(bank, slot),
 * remove(bank, slot), move(fromBank, fromSlot, toBank, toSlot) (what was at
 * the destination is replaced), isUsed(bank, slot), getBankCount(),
 * getSlotCount(). They act on the current preset's project, at once (on
 * the mk2 a save is queued: scripts already allow for both).
 */
namespace
{
    constexpr int snapshotBanks = 12;
    constexpr int snapshotSlots = 36;

    void checkBankSlot(lua_State *L, int index, uint8_t &bank, uint8_t &slot)
    {
        lua_Integer b = luaL_checkinteger(L, index);
        lua_Integer s = luaL_checkinteger(L, index + 1);

        if ((b < 1) || (b > snapshotBanks)) {
            luaL_error(L, "snapshot bank %d is out of range (1-%d)", (int)b, snapshotBanks);
        }
        if ((s < 1) || (s > snapshotSlots)) {
            luaL_error(L, "snapshot slot %d is out of range (1-%d)", (int)s, snapshotSlots);
        }
        bank = (uint8_t)(b - 1);
        slot = (uint8_t)(s - 1);
    }

    const char *checkProject(lua_State *L)
    {
        const char *projectId = luaDelegate->getCurrentProjectId();

        if (!projectId || (projectId[0] == '\0')) {
            luaL_error(L, "snapshots: the preset has no project id");
        }
        return (projectId);
    }

    bool snapshotExists(const char *projectId, uint8_t bank, uint8_t slot)
    {
        char filename[MAX_FILENAME_LENGTH + 1];
        snprintf(filename,
                 sizeof(filename),
                 "ctrlv2/snaps/%s/s%02d%02d.snp",
                 projectId,
                 bank,
                 slot);
        return (Hardware::sdcard.exists(filename));
    }

    int snapshots_save(lua_State *L)
    {
        uint8_t bank, slot;
        checkBankSlot(L, 1, bank, slot);
        const char *name = luaL_optstring(L, 3, "");
        uint32_t colour = (uint32_t)luaL_optinteger(L, 4, 0xFFFFFF);
        const char *projectId = checkProject(L);

        luaDelegate->saveSnapshot(projectId, bank, slot, name, colour);
        return (0);
    }

    int snapshots_load(lua_State *L)
    {
        uint8_t bank, slot;
        checkBankSlot(L, 1, bank, slot);
        const char *projectId = checkProject(L);

        if (!snapshotExists(projectId, bank, slot)) {
            lua_pushboolean(L, 0);
            return (1);
        }
        luaDelegate->loadSnapshot(projectId, bank, slot);
        lua_pushboolean(L, 1);
        return (1);
    }

    int snapshots_remove(lua_State *L)
    {
        uint8_t bank, slot;
        checkBankSlot(L, 1, bank, slot);
        const char *projectId = checkProject(L);

        if (snapshotExists(projectId, bank, slot)) {
            luaDelegate->removeSnapshot(projectId, bank, slot);
        }
        return (0);
    }

    int snapshots_move(lua_State *L)
    {
        uint8_t fromBank, fromSlot, toBank, toSlot;
        checkBankSlot(L, 1, fromBank, fromSlot);
        checkBankSlot(L, 3, toBank, toSlot);
        const char *projectId = checkProject(L);

        if (((fromBank == toBank) && (fromSlot == toSlot))
            || !snapshotExists(projectId, fromBank, fromSlot)) {
            return (0);
        }
        if (snapshotExists(projectId, toBank, toSlot)) {
            luaDelegate->removeSnapshot(projectId, toBank, toSlot);
        }
        luaDelegate->swapSnapshots(projectId, fromBank, fromSlot, toBank, toSlot);
        return (0);
    }

    int snapshots_isUsed(lua_State *L)
    {
        uint8_t bank, slot;
        checkBankSlot(L, 1, bank, slot);
        const char *projectId = luaDelegate->getCurrentProjectId();

        lua_pushboolean(L,
                        projectId && projectId[0]
                            && snapshotExists(projectId, bank, slot));
        return (1);
    }

    int snapshots_getBankCount(lua_State *L)
    {
        lua_pushinteger(L, snapshotBanks);
        return (1);
    }

    int snapshots_getSlotCount(lua_State *L)
    {
        lua_pushinteger(L, snapshotSlots);
        return (1);
    }

    const luaL_Reg snapshots_functions[] = {
        { "save", snapshots_save },
        { "load", snapshots_load },
        { "remove", snapshots_remove },
        { "move", snapshots_move },
        { "isUsed", snapshots_isUsed },
        { "getBankCount", snapshots_getBankCount },
        { "getSlotCount", snapshots_getSlotCount },
        { NULL, NULL }
    };
} // namespace

int luaopen_snapshots(lua_State *L)
{
    luaL_newlib(L, snapshots_functions);
    return (1);
}

void snapshots_onLoad(uint8_t bankNumber, uint8_t slot)
{
    if (!L) {
        return;
    }
    LuaStackGuard guard(L);

    /* only if the script has the module: looking it up would create it */
    lua_getglobal(L, "package");
    if (!lua_istable(L, -1)) {
        return;
    }
    lua_getfield(L, -1, "loaded");
    if (!lua_istable(L, -1)) {
        return;
    }
    lua_getfield(L, -1, "snapshots");
    if (!lua_istable(L, -1)) {
        return;
    }
    lua_getfield(L, -1, "onLoad");
    if (!lua_isfunction(L, -1)) {
        return;
    }
    lua_pushinteger(L, bankNumber + 1);
    lua_pushinteger(L, slot + 1);
    if (lua_pcall(L, 2, 0, 0) != 0) {
        System::logger.write(LOG_LUA,
                             "error running function 'snapshots.onLoad': %s",
                             lua_tostring(L, -1));
    }
}
