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
 * @file luaMk2.h
 *
 * @brief The mk2 firmware's Lua names the mk1 did not have.
 *
 * Presets written for the mk2 (and the Mini) call these. Each is built on
 * what the mk1 already does; the semantics follow the mk2 reference
 * (docs.electra.one/developers/luaext.html, firmware 5.0) where it says
 * anything, and how the published presets use them where it does not -
 * docs/mk2-lua-gaps.md in the host build lists which is which. They only
 * add names: a script that ran before runs the same.
 */

#pragma once

#include "luaIntegration.h"

/* ControlValue */
int value_updateValue(lua_State *L);
int value_getOverlay(lua_State *L);
int value_getOverride(lua_State *L);

/* Control */
int control_setOverride(lua_State *L);
int control_getOverride(lua_State *L);
int control_cancelOverride(lua_State *L);
int control_getType(lua_State *L);

/* Overlay */
int overlay_getId(lua_State *L);
int overlay_getNumItems(lua_State *L);
int overlay_isEmpty(lua_State *L);
int overlay_getItems(lua_State *L);
int overlay_getItem(lua_State *L);
int overlay_getItemByValue(lua_State *L);
int overlay_getIndexByValue(lua_State *L);
int overlay_getValueByIndex(lua_State *L);
int overlay_getLabel(lua_State *L);
int overlay_addItem(lua_State *L);
int overlay_toTable(lua_State *L);

/* snapshots: the module (1-based banks and slots) */
int luaopen_snapshots(lua_State *L);
/** After any snapshot was loaded (the window, the SysEx API, Lua):
 *  snapshots.onLoad(bank, slot), 1-based, if the script defines it. */
void snapshots_onLoad(uint8_t bankNumber, uint8_t slot);

/* persist(table), recall(table), persistJson(text), recallJson(): one file
 * per preset slot; json.encode/decode; the pipe, dmx, osc and midici
 * modules as stubs that say no. Each open function gives the global. */
int luaopen_persist(lua_State *L);
int luaopen_recall(lua_State *L);
int luaopen_persistJson(lua_State *L);
int luaopen_recallJson(lua_State *L);
int luaopen_json(lua_State *L);
int luaopen_pipe(lua_State *L);
int luaopen_dmx(lua_State *L);
int luaopen_osc(lua_State *L);
int luaopen_midici(lua_State *L);

/** The slot file persist() and recall() use for this state: the Lua
 *  file's name with .json, kept in the state's registry. */
void mk2_bindDataFile(lua_State *L, const char *luaFile);
