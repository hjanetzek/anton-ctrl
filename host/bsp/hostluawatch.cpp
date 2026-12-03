/*
 * hostluawatch.cpp - the Lua watchdog (hostapi.h hostSetLuaWatchdog;
 * firmware src/Lua/luaExtensionBase.cpp): a call into a preset's Lua that
 * runs past the limit gets a Lua error, as if the script had raised one,
 * and the firmware goes on.
 *
 * Every call into Lua goes through lua_pcall (the firmware has no
 * unprotected lua_call), and lapi.c tells electraLuaEnter/electraLuaLeave
 * about each one. The limit is a budget per main loop pass: the first call
 * of a pass starts the clock, and every call of the same pass shares it, so
 * a pass spends the limit in Lua at most (plus the time to the next hook).
 * A budget per call was not enough: a callback that runs into it on every
 * message of a pass (a hundred onMessage calls) or every tick of a timer
 * held the pass, and every caller, for minutes (tests/fuzz, sysexapi). A
 * pass is counted by the main loop (host/core/runtime.cpp), not by the
 * calls, as a Lua pcall whose function yields never comes back to its
 * leave.
 *
 * A count hook, set on each state when it is made (while the watchdog is
 * on), looks at the clock every hookInstructions VM instructions. Past the
 * deadline it raises the error, and makes the hook fire at every
 * instruction of that thread and of its state's main thread (whose new
 * coroutines inherit it): a script's own pcall catches the error, but the
 * next instruction after it raises it again, until it reaches the
 * firmware's call. In a later pass the hook goes back to every
 * hookInstructions. Time spent in C (a long string.rep, a pattern) is not
 * cut short, only noticed at the next instruction; debug.sethook can take
 * the hook away.
 *
 * Off by default (0): the fuzz harnesses (tests/fuzz) turn it on, so a
 * script's endless loop is a Lua error and not a hang of the firmware
 * thread. Firmware thread; built with the firmware's flags.
 */
#include "hostapi.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

#include <time.h>

/* host/core/runtime.h (the main loop's passes) */
struct LoopStats {
    uint64_t passes;
    uint32_t longestPassUs;
    uint32_t mainLoopSinceMs;
};
extern LoopStats loopStats;

namespace
{

uint32_t limitMs = 0;
uint64_t pass = 0;
uint64_t deadlineMs = 0;
uint64_t fired = 0;

const int hookInstructions = 1000;

uint64_t nowMs(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

void hook(lua_State *L, lua_Debug *)
{
    if (!deadlineMs || nowMs() <= deadlineMs) {
        /* a later pass: every hookInstructions again */
        if (lua_gethookcount(L) != hookInstructions) {
            lua_sethook(L, hook, LUA_MASKCOUNT, hookInstructions);
        }
        return;
    }
    fired++;
    lua_sethook(L, hook, LUA_MASKCOUNT, 1);
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    lua_State *main = lua_tothread(L, -1);
    lua_pop(L, 1);
    if (main && main != L) {
        lua_sethook(main, hook, LUA_MASKCOUNT, 1);
    }
    luaL_error(L, "the Lua watchdog: a call ran longer than %d ms", (int)limitMs);
}

} // namespace

void hostSetLuaWatchdog(uint32_t ms)
{
    limitMs = ms;
}

uint64_t hostLuaWatchdogFired(void)
{
    return fired;
}

void hostLuaWatchdogState(lua_State *L)
{
    if (limitMs) {
        lua_sethook(L, hook, LUA_MASKCOUNT, hookInstructions);
    }
}

void hostLuaWatchdogEnter(void)
{
    if (limitMs && (deadlineMs == 0 || pass != loopStats.passes)) {
        pass = loopStats.passes;
        deadlineMs = nowMs() + limitMs;
    }
}

void hostLuaWatchdogLeave(void)
{
}
