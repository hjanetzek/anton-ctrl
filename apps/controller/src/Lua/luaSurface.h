/**
 * @file luaSurface.h
 *
 * @brief The surface contract in Lua (docs/surface-link.md 6b): the active
 * row and the selected control, and their callbacks.
 *
 *   surface.setRow(r)        r 1-6; true, or false where refused
 *   surface.getRow()         the active row, 1-6
 *   surface.select(id)       a control of the current page, 0 for none;
 *                            true, or false when it is not one
 *   surface.getSelected()    the selected control's id, 0 for none
 *   surface.onRowChange(r, origin)   defined by a script: called on a change
 *   surface.onSelect(id, origin)     the same for the selection
 *
 * origin: 0 the device, 1 SysEx, 2 Lua.
 */

#pragma once

#include "luaIntegration.h"

int luaopen_surface(lua_State *L);

int surface_setRow(lua_State *L);
int surface_getRow(lua_State *L);
int surface_select(lua_State *L);
int surface_getSelected(lua_State *L);

/* the callbacks, called by the delegate when the events are due */
void surface_onRowChange(lua_State *L, uint8_t row, uint8_t origin);
void surface_onSelect(lua_State *L, uint16_t controlId, uint8_t origin);
