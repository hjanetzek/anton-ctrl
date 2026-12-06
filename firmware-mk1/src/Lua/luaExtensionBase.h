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
 * @file luaExtension.h
 *
 * @brief A collection of E1 specific Lua functions.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

#ifdef __cplusplus
}
#endif

#include "luaIntegrationBase.h"
#include "luaSysexBlock.h"
#include "luaMidi.h"
#include "luaWindow.h"
#include "luaController.h"
#include "luaTimer.h"
#include "luaLogger.h"
#include "luaBytes.h"
#include "luaTransport.h"

#include "luaContext.h"

void loadLuaModule(lua_State *L, const char *filename);
void runLuaFunction(lua_State *L, const char *functionName);
void runLuaString(lua_State *L, const char *commandText);

/* a new state for the context: its extra space points to it; the context's
 * L is set too */
lua_State *initLua(PresetContext &context);
/* the context's state closed (L nullptr after) */
void closeLua(PresetContext &context);
void executeElectraLua(lua_State *L, const char *filename);
bool isLuaValid(const char *filename);

