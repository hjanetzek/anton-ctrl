/**
 * @file luaContext.h
 *
 * @brief The preset context a Lua state belongs to (docs/per-preset-contexts.md).
 *
 * Every Lua state carries a pointer to its context in its extra space
 * (lua_getextraspace), written once when the state is made: a binding finds
 * the preset, the delegate and the state it acts on through ctx(L), never
 * through a global. C code that calls into Lua names the context it means;
 * code acting for the screen names the foreground's.
 */
#pragma once

#include <stdint.h>

extern "C" {
#include "lua.h"
}

class Preset;
class MainDelegate;

struct PresetContext {
    /* the Lua state, or nullptr while the preset runs no script */
    lua_State *L = nullptr;
    /* the preset's model */
    Preset *preset = nullptr;
    /* what the bindings ask of the application */
    MainDelegate *delegate = nullptr;
    /* the script has been told onEnter (and not onLeave or onExit since) */
    bool entered = false;
};

/** @brief The context of a Lua state (a coroutine shares its main state's). */
inline PresetContext &ctx(lua_State *L)
{
    return (**static_cast<PresetContext **>(lua_getextraspace(L)));
}

/** @brief The context on screen (one context for now: the only one). */
PresetContext &foregroundContext(void);

/** @brief The foreground's Lua state, or nullptr when it runs no script. */
inline lua_State *foregroundLua(void)
{
    return (foregroundContext().L);
}
