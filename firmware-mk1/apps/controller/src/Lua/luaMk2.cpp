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
#include "luaControl.h"
#include "MainDelegate.h"
#include "ParameterMap.h"
#include "Colours.h"
#include "Hardware.h"
#include "System.h"
#include "ArduinoJson.h"

#include <string.h>
#include "luaPaint.h"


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
        lua_pushstring(L, item.isLabelEmpty() ? "" : item.getStoredLabel());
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
 * ctx(L).map->updateValue() for the value's own message.
 */
int value_updateValue(lua_State *L)
{
    LUA_PAINT_PURITY(L, "value:updateValue");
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

    ctx(L).map->setValueSimple(message.getDeviceId(),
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
    LUA_PAINT_PURITY(L, "control:setOverride");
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

    const ControlValue *value = control->findValueByValueId(valueId);
    if (value) {
        ctx(L).delegate->setControlValueLabel(
            control->getId(), value->getHandle(), shown);
    }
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

    const ControlValue *value = control->findValueByValueId(valueId);
    lua_pushstring(L, (value && value->isLabelSet()) ? value->getLabel() : "");
    return (1);
}

/** cancelOverride([valueId]) */
int control_cancelOverride(lua_State *L)
{
    LUA_PAINT_PURITY(L, "control:cancelOverride");
    const int arguments = lua_gettop(L);
    lua_settop(L, 2);

    Control *control = checkControl(L, 1);
    const char *valueId = (arguments >= 2 && !lua_isnil(L, 2))
                              ? luaL_checkstring(L, 2)
                              : "value";

    if (control == nullptr) {
        return (luaL_error(L, "failed: not a valid control"));
    }

    const ControlValue *value = control->findValueByValueId(valueId);
    if (value) {
        ctx(L).delegate->setControlValueLabel(control->getId(), value->getHandle(), "");
    }
    return (0);
}

/** getType(): the control's type as the preset names it ("fader", "list",
 *  "pad", "adsr", ..., "custom"). */
int control_getType(lua_State *L)
{
    lua_settop(L, 1);
    Control *control = checkControl(L, 1);

    if (control == nullptr) {
        return (luaL_error(L, "failed: not a valid control"));
    }

    const char *name = "none";
    switch (control->getType()) {
        case Control::Type::Fader: name = "fader"; break;
        case Control::Type::Vfader: name = "vfader"; break;
        case Control::Type::List: name = "list"; break;
        case Control::Type::Pad: name = "pad"; break;
        case Control::Type::Adsr: name = "adsr"; break;
        case Control::Type::Adr: name = "adr"; break;
        case Control::Type::Dx7envelope: name = "dx7envelope"; break;
        case Control::Type::Knob: name = "knob"; break;
        case Control::Type::Relative: name = "relative"; break;
        case Control::Type::Custom: name = "custom"; break;
        case Control::Type::Ar: name = "ar"; break;
        case Control::Type::Adssr: name = "adssr"; break;
        case Control::Type::Ahdsr: name = "ahdsr"; break;
        case Control::Type::XyPad: name = "xypad"; break;
        case Control::Type::TextBox: name = "textBox"; break;
        default: break;
    }
    lua_pushstring(L, name);
    return (1);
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
        lua_pushstring(L, item.isLabelEmpty() ? "" : item.getStoredLabel());
    }
    return (1);
}

/** addItem({ value, label, color, bitmap }): the new item's index. */
int overlay_addItem(lua_State *L)
{
    LUA_PAINT_PURITY(L, "overlay:addItem");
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
        const char *projectId = ctx(L).delegate->getCurrentProjectId();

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
        LUA_PAINT_PURITY(L, "snapshots.save");
        uint8_t bank, slot;
        checkBankSlot(L, 1, bank, slot);
        const char *name = luaL_optstring(L, 3, "");
        uint32_t colour = (uint32_t)luaL_optinteger(L, 4, 0xFFFFFF);
        const char *projectId = checkProject(L);

        ctx(L).delegate->saveSnapshot(projectId, bank, slot, name, colour);
        return (0);
    }

    int snapshots_load(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "snapshots.load");
        uint8_t bank, slot;
        checkBankSlot(L, 1, bank, slot);
        const char *projectId = checkProject(L);

        if (!snapshotExists(projectId, bank, slot)) {
            lua_pushboolean(L, 0);
            return (1);
        }
        ctx(L).delegate->loadSnapshot(projectId, bank, slot);
        lua_pushboolean(L, 1);
        return (1);
    }

    int snapshots_remove(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "snapshots.remove");
        uint8_t bank, slot;
        checkBankSlot(L, 1, bank, slot);
        const char *projectId = checkProject(L);

        if (snapshotExists(projectId, bank, slot)) {
            ctx(L).delegate->removeSnapshot(projectId, bank, slot);
        }
        return (0);
    }

    int snapshots_move(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "snapshots.move");
        uint8_t fromBank, fromSlot, toBank, toSlot;
        checkBankSlot(L, 1, fromBank, fromSlot);
        checkBankSlot(L, 3, toBank, toSlot);
        const char *projectId = checkProject(L);

        if (((fromBank == toBank) && (fromSlot == toSlot))
            || !snapshotExists(projectId, fromBank, fromSlot)) {
            return (0);
        }
        if (snapshotExists(projectId, toBank, toSlot)) {
            ctx(L).delegate->removeSnapshot(projectId, toBank, toSlot);
        }
        ctx(L).delegate->swapSnapshots(projectId, fromBank, fromSlot, toBank, toSlot);
        return (0);
    }

    int snapshots_isUsed(lua_State *L)
    {
        uint8_t bank, slot;
        checkBankSlot(L, 1, bank, slot);
        const char *projectId = ctx(L).delegate->getCurrentProjectId();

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

void snapshots_onLoad(lua_State *L, uint8_t bankNumber, uint8_t slot)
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

/* --- JSON: Lua values to and from ArduinoJson ---
 *
 * A table whose keys are exactly 1..n is an array; any other is an object,
 * and an object keeps only its string keys (others are skipped and
 * logged, as the mk2's writer does: "Key is not a string"). Numbers stay
 * integers where they are; functions and userdata are left out. Nested at
 * most 16 deep.
 */
namespace
{
    constexpr int maxJsonDepth = 16;

    bool isArray(lua_State *L, int index, size_t &length)
    {
        length = lua_rawlen(L, index);
        size_t keys = 0;

        lua_pushnil(L);
        while (lua_next(L, index) != 0) {
            lua_pop(L, 1);
            keys++;
            if (!lua_isinteger(L, -1)) {
                lua_pop(L, 1);
                return (false);
            }
        }
        return ((keys == length) && (length > 0));
    }

    /* the slots a value needs in a JsonDocument */
    size_t jsonSize(lua_State *L, int index, int depth)
    {
        index = lua_absindex(L, index);
        if (!lua_istable(L, index) || (depth > maxJsonDepth)) {
            return (0);
        }
        size_t count = 0, nested = 0;
        lua_pushnil(L);
        while (lua_next(L, index) != 0) {
            count++;
            nested += jsonSize(L, -1, depth + 1);
            lua_pop(L, 1);
        }
        return (JSON_OBJECT_SIZE(count) + nested);
    }

    void toJson(lua_State *L, int index, JsonVariant out, int depth);

    void tableToJson(lua_State *L, int index, JsonVariant out, int depth)
    {
        size_t length;

        if (isArray(L, index, length)) {
            JsonArray array = out.to<JsonArray>();
            for (size_t i = 1; i <= length; i++) {
                lua_rawgeti(L, index, i);
                toJson(L, -1, array.addElement(), depth + 1);
                lua_pop(L, 1);
            }
            return;
        }

        JsonObject object = out.to<JsonObject>();
        lua_pushnil(L);
        while (lua_next(L, index) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING) {
                toJson(L, -1, object.getOrAddMember(lua_tostring(L, -2)), depth + 1);
            } else {
                System::logger.write(
                    LOG_LUA, "json: a key is not a string, skipping entry");
            }
            lua_pop(L, 1);
        }
    }

    void toJson(lua_State *L, int index, JsonVariant out, int depth)
    {
        index = lua_absindex(L, index);

        switch (lua_type(L, index)) {
            case LUA_TBOOLEAN:
                out.set((bool)lua_toboolean(L, index));
                break;
            case LUA_TNUMBER:
                if (lua_isinteger(L, index)) {
                    out.set((long)lua_tointeger(L, index));
                } else {
                    out.set((double)lua_tonumber(L, index));
                }
                break;
            case LUA_TSTRING:
                /* not copied: the string lives in the table as long as the
                 * document is in use */
                out.set(lua_tostring(L, index));
                break;
            case LUA_TTABLE:
                if (depth <= maxJsonDepth) {
                    tableToJson(L, index, out, depth);
                }
                break;
            default:
                break;
        }
    }

    void pushJson(lua_State *L, JsonVariantConst value)
    {
        if (value.is<JsonObject>()) {
            JsonObjectConst object = value.as<JsonObjectConst>();
            lua_createtable(L, 0, object.size());
            for (JsonPairConst pair : object) {
                pushJson(L, pair.value());
                lua_setfield(L, -2, pair.key().c_str());
            }
        } else if (value.is<JsonArray>()) {
            JsonArrayConst array = value.as<JsonArrayConst>();
            lua_createtable(L, array.size(), 0);
            int i = 1;
            for (JsonVariantConst element : array) {
                pushJson(L, element);
                lua_rawseti(L, -2, i++);
            }
        } else if (value.is<bool>()) {
            lua_pushboolean(L, value.as<bool>());
        } else if (value.is<long>()) {
            lua_pushinteger(L, (lua_Integer)value.as<long>());
        } else if (value.is<double>()) {
            lua_pushnumber(L, (lua_Number)value.as<double>());
        } else if (value.is<const char *>()) {
            lua_pushstring(L, value.as<const char *>());
        } else {
            lua_pushnil(L);
        }
    }

    /* The value at index as JSON text, on the Lua stack; false when it
     * does not fit in memory. */
    bool encode(lua_State *L, int index)
    {
        index = lua_absindex(L, index);
        DynamicJsonDocument document(jsonSize(L, index, 0) + JSON_OBJECT_SIZE(1));

        if (document.capacity() == 0) {
            return (false);
        }
        toJson(L, index, document.to<JsonVariant>(), 0);
        if (document.overflowed()) {
            return (false);
        }
        size_t length = measureJson(document);
        luaL_Buffer buffer;
        char *text = luaL_buffinitsize(L, &buffer, length + 1);
        serializeJson(document, text, length + 1);
        luaL_pushresultsize(&buffer, length);
        return (true);
    }

    /* JSON text decoded onto the Lua stack; false (and nothing pushed) when
     * it is not JSON or does not fit. */
    bool decode(lua_State *L, const char *text, size_t length)
    {
        DynamicJsonDocument document(JSON_ARRAY_SIZE(length / 2 + 16));

        if ((document.capacity() == 0)
            || deserializeJson(document, text, length)) {
            return (false);
        }
        pushJson(L, document.as<JsonVariantConst>());
        return (true);
    }

    /* the slot's data file, bound to the state when it was made */
    bool dataFilename(lua_State *L, char *filename, size_t size)
    {
        if (!L) {
            return (false);
        }
        lua_getfield(L, LUA_REGISTRYINDEX, "electra.dataFile");
        const char *bound = lua_tostring(L, -1);
        bool found = bound && bound[0];
        if (found) {
            copyString(filename, bound, size - 1);
        }
        lua_pop(L, 1);
        return (found);
    }

    bool writeData(lua_State *L, const char *text, size_t length)
    {
        char filename[MAX_FILENAME_LENGTH + 1];

        if (!dataFilename(L, filename, sizeof(filename))) {
            return (false);
        }
        File file = Hardware::sdcard.createOutputStream(
            filename, FILE_WRITE | O_CREAT | O_TRUNC);
        if (!file) {
            System::logger.write(LOG_LUA, "persist: cannot write %s", filename);
            return (false);
        }
        bool written = (file.write(text, length) == length);
        file.close();
        return (written);
    }

    /* the slot's data file's text on the Lua stack, or false */
    bool readData(lua_State *L)
    {
        char filename[MAX_FILENAME_LENGTH + 1];

        if (!dataFilename(L, filename, sizeof(filename))
            || !Hardware::sdcard.exists(filename)) {
            return (false);
        }
        File file = Hardware::sdcard.createInputStream(filename);
        if (!file) {
            return (false);
        }
        size_t length = file.size();
        luaL_Buffer buffer;
        char *text = luaL_buffinitsize(L, &buffer, length + 1);
        size_t got = file.read(text, length);
        file.close();
        luaL_pushresultsize(&buffer, got);
        return (got == length);
    }

    int persistTable(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "persist");
        lua_settop(L, 1);
        luaL_checktype(L, 1, LUA_TTABLE);

        if (!encode(L, 1)) {
            System::logger.write(LOG_LUA, "persist: the table does not fit in memory");
            lua_pushboolean(L, 0);
            return (1);
        }
        size_t length;
        const char *text = lua_tolstring(L, -1, &length);
        lua_pushboolean(L, writeData(L, text, length));
        return (1);
    }

    /** recall(table): the table emptied and filled from the slot's file;
     *  true when there was one. */
    int recallTable(lua_State *L)
    {
        lua_settop(L, 1);
        luaL_checktype(L, 1, LUA_TTABLE);

        lua_pushnil(L);
        while (lua_next(L, 1) != 0) {
            lua_pop(L, 1);
            lua_pushvalue(L, -1);
            lua_pushnil(L);
            lua_rawset(L, 1);
        }

        if (!readData(L)) {
            lua_settop(L, 1);
            lua_pushboolean(L, 0);
            return (1);
        }
        size_t length;
        const char *text = lua_tolstring(L, 2, &length);
        if (!decode(L, text, length) || !lua_istable(L, -1)) {
            lua_settop(L, 1);
            lua_pushboolean(L, 0);
            return (1);
        }
        lua_pushnil(L);
        while (lua_next(L, 3) != 0) {
            lua_pushvalue(L, -2);
            lua_insert(L, -2);
            lua_rawset(L, 1);
        }
        lua_settop(L, 1);
        lua_pushboolean(L, 1);
        return (1);
    }

    int persistText(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "persistJson");
        size_t length;
        const char *text = luaL_checklstring(L, 1, &length);
        lua_pushboolean(L, writeData(L, text, length));
        return (1);
    }

    int recallText(lua_State *L)
    {
        lua_settop(L, 0);
        if (!readData(L)) {
            lua_pushnil(L);
        }
        return (1);
    }

    int json_encode(lua_State *L)
    {
        lua_settop(L, 1);
        if (!lua_istable(L, 1)) {
            /* a single value is JSON too */
            lua_newtable(L);
            lua_pushvalue(L, 1);
            lua_rawseti(L, -2, 1);
            if (!encode(L, 2)) {
                return (luaL_error(L, "json.encode: out of memory"));
            }
            size_t length;
            const char *text = lua_tolstring(L, -1, &length);
            lua_pushlstring(L, text + 1, (length >= 2) ? length - 2 : 0);
            return (1);
        }
        if (!encode(L, 1)) {
            return (luaL_error(L, "json.encode: out of memory"));
        }
        return (1);
    }

    int json_decode(lua_State *L)
    {
        size_t length;
        const char *text = luaL_checklstring(L, 1, &length);

        if (!decode(L, text, length)) {
            return (luaL_error(L, "json.decode: not valid JSON"));
        }
        return (1);
    }

    const luaL_Reg json_functions[] = { { "encode", json_encode },
                                        { "decode", json_decode },
                                        { NULL, NULL } };

    /* --- stubs --- */

    int unavailable(lua_State *L)
    {
        return (luaL_error(L, "%s is not available on this controller",
                           lua_tostring(L, lua_upvalueindex(1))));
    }

    int answerNo(lua_State *L)
    {
        lua_pushboolean(L, 0);
        return (1);
    }

    int answerZero(lua_State *L)
    {
        lua_pushinteger(L, 0);
        return (1);
    }

    int doNothing(lua_State *L)
    {
        lua_pushnil(L);
        return (1);
    }

    /* A module where the calls that would start something raise an error
     * (scripts pcall them and take their fallback), the questions answer
     * no, and anything else does nothing. */
    void stubModule(lua_State *L,
                    const char *module,
                    const char *const *raising,
                    const char *const *asking)
    {
        lua_newtable(L);
        for (; raising && *raising; raising++) {
            lua_pushfstring(L, "%s.%s", module, *raising);
            lua_pushcclosure(L, unavailable, 1);
            lua_setfield(L, -2, *raising);
        }
        for (; asking && *asking; asking++) {
            lua_pushcfunction(L, answerNo);
            lua_setfield(L, -2, *asking);
        }
        lua_pushcfunction(L, answerZero);
        lua_setfield(L, -2, "getDeviceCount");

        /* everything else: a function that does nothing */
        lua_newtable(L);
        lua_pushcfunction(L, doNothing);
        lua_pushcclosure(
            L,
            [](lua_State *L) -> int {
                lua_pushvalue(L, lua_upvalueindex(1));
                return (1);
            },
            1);
        lua_setfield(L, -2, "__index");
        lua_setmetatable(L, -2);
    }
} // namespace

int luaopen_persist(lua_State *L)
{
    lua_pushcfunction(L, persistTable);
    return (1);
}

int luaopen_recall(lua_State *L)
{
    lua_pushcfunction(L, recallTable);
    return (1);
}

int luaopen_persistJson(lua_State *L)
{
    lua_pushcfunction(L, persistText);
    return (1);
}

int luaopen_recallJson(lua_State *L)
{
    lua_pushcfunction(L, recallText);
    return (1);
}

int luaopen_json(lua_State *L)
{
    luaL_newlib(L, json_functions);
    return (1);
}

int luaopen_dmx(lua_State *L)
{
    static const char *const raising[] = { "send", "sendFrame", nullptr };
    static const char *const asking[] = { "isAvailable", "isConnected", nullptr };
    stubModule(L, "dmx", raising, asking);
    return (1);
}

int luaopen_osc(lua_State *L)
{
    static const char *const raising[] = { "send", "sendMessage", nullptr };
    static const char *const asking[] = { "isAvailable", "isConnected", nullptr };
    stubModule(L, "osc", raising, asking);
    return (1);
}

int luaopen_midici(lua_State *L)
{
    static const char *const raising[] = { "discover", "send", nullptr };
    static const char *const asking[] = { "isAvailable", "isConnected", nullptr };
    stubModule(L, "midici", raising, asking);
    return (1);
}

/* --- preset.get*(): nil for what the preset does not have (mk2) --- */

int preset_getControl(lua_State *L)
{
    lua_Integer id = luaL_checkinteger(L, 1);
    if ((id >= 1) && (id <= 0xFFFF)) {
        const Control &control = ctx(L).preset->getControl((uint16_t)id);
        if (control.isValid()) {
            luaLE_pushControlInstance(L, control);
            return (1);
        }
    }
    lua_pushnil(L);
    return (1);
}

int preset_getGroup(lua_State *L)
{
    lua_Integer id = luaL_checkinteger(L, 1);
    if ((id >= 1) && (id <= 0xFFFF)) {
        const Group &group = ctx(L).preset->getGroup((uint16_t)id);
        if (group.isValid()) {
            luaLE_pushObject(L, "Group", &group);
            return (1);
        }
    }
    lua_pushnil(L);
    return (1);
}

int preset_getPage(lua_State *L)
{
    lua_Integer id = luaL_checkinteger(L, 1);
    if ((id >= 1) && (id <= 12)) {
        const Page &page = ctx(L).preset->getPage((uint8_t)id);
        if (page.isValid()) {
            luaLE_pushObject(L, "Page", &page);
            return (1);
        }
    }
    lua_pushnil(L);
    return (1);
}

int preset_getDevice(lua_State *L)
{
    lua_Integer id = luaL_checkinteger(L, 1);
    if ((id >= 1) && (id <= 32)) {
        const Device &device = ctx(L).preset->getDevice((uint8_t)id);
        if (device.isValid()) {
            luaLE_pushObject(L, "Device", &device);
            return (1);
        }
    }
    lua_pushnil(L);
    return (1);
}

int preset_getOverlay(lua_State *L)
{
    lua_Integer id = luaL_checkinteger(L, 1);
    if ((id >= 1) && (id <= 255)) {
        if (Overlay *overlay = ctx(L).preset->getOverlay((uint8_t)id)) {
            luaLE_pushObject(L, "Overlay", overlay);
            return (1);
        }
    }
    lua_pushnil(L);
    return (1);
}

void mk2_bindDataFile(lua_State *L, const char *luaFile)
{
    if (!L || !luaFile || !luaFile[0]) {
        return;
    }
    char filename[MAX_FILENAME_LENGTH + 1];
    copyString(filename, luaFile, sizeof(filename) - 6);
    char *dot = strrchr(filename, '.');
    if (dot) {
        *dot = '\0';
    }
    strcat(filename, ".json");
    lua_pushstring(L, filename);
    lua_setfield(L, LUA_REGISTRYINDEX, "electra.dataFile");
}
