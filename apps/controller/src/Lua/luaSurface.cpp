/**
 * @file luaSurface.cpp
 *
 * @brief See luaSurface.h.
 */

#include "luaSurface.h"
#include "MainDelegate.h"
#include "SurfaceOrigin.h"
#include "System.h"
#include "luaPaint.h"


static const luaL_Reg surface_functions[] = {
    { "setRow", surface_setRow },
    { "getRow", surface_getRow },
    { "select", surface_select },
    { "getSelected", surface_getSelected },
    { NULL, NULL }
};

int luaopen_surface(lua_State *L)
{
    luaL_newlib(L, surface_functions);
    return 1;
}

int surface_setRow(lua_State *L)
{
    LUA_PAINT_PURITY(L, "surface.setRow");
    lua_settop(L, 1);
    const lua_Integer row = luaL_checkinteger(L, 1);
    SurfaceOrigin::Scope origin(SurfaceOrigin::lua);

    lua_pushboolean(L, (row >= 1) && (row <= 6) && ctx(L).delegate->setRow((uint8_t)row));
    return (1);
}

int surface_getRow(lua_State *L)
{
    lua_settop(L, 0);
    lua_pushinteger(L, ctx(L).delegate->getRow());
    return (1);
}

int surface_select(lua_State *L)
{
    LUA_PAINT_PURITY(L, "surface.select");
    lua_settop(L, 1);
    const lua_Integer controlId = luaL_checkinteger(L, 1);
    SurfaceOrigin::Scope origin(SurfaceOrigin::lua);

    lua_pushboolean(L,
                    (controlId >= 0) && (controlId < 16384)
                        && ctx(L).delegate->selectControl((uint16_t)controlId));
    return (1);
}

int surface_getSelected(lua_State *L)
{
    lua_settop(L, 0);
    lua_pushinteger(L, ctx(L).delegate->getSelectedControl());
    return (1);
}

static void callback(lua_State *L, const char *function, lua_Integer value, uint8_t origin)
{
    LuaStackGuard guard(L);

    luaLE_pushModuleFunction(L, "surface", function);

    if (lua_isfunction(L, -1)) {
        lua_pushinteger(L, value);
        lua_pushinteger(L, origin);
        if (lua_pcall(L, 2, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function '%s': %s",
                                 function,
                                 lua_tostring(L, -1));
        }
    }
    luaLE_postFunctionCleanUp(L);
}

void surface_onRowChange(lua_State *L, uint8_t row, uint8_t origin)
{
    callback(L, "onRowChange", row, origin);
}

void surface_onSelect(lua_State *L, uint16_t controlId, uint8_t origin)
{
    callback(L, "onSelect", controlId, origin);
}
