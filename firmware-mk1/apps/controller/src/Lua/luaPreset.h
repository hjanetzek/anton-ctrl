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
 * @file luaPreset.h
 *
 * @brief Implements a Lua API for managing Preset life-cycle.
 */

#pragma once

#include "luaIntegration.h"

int luaopen_preset(lua_State *L);

void preset_onLoad(PresetContext &context);
void preset_onReady(PresetContext &context);
void preset_onEnter(PresetContext &context);

/** Whether the preset is on the screen, onEnter having been reached. */
bool preset_isEntered(const PresetContext &context);
void preset_onLeave(PresetContext &context);
void preset_onExit(PresetContext &context);

int preset_getControl(lua_State *L);
int preset_getGroup(lua_State *L);
int preset_getPage(lua_State *L);
int preset_getDevice(lua_State *L);
int preset_getOverlay(lua_State *L);

/* The mk2's lookups that answer nil for what the preset does not have
 * (luaMk2.cpp); controls.get() and the rest raise. */
static const luaL_Reg preset_functions[] = { { "getControl", preset_getControl },
                                             { "getGroup", preset_getGroup },
                                             { "getPage", preset_getPage },
                                             { "getDevice", preset_getDevice },
                                             { "getOverlay", preset_getOverlay },
                                             { NULL, NULL } };
