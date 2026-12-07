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
 * The same hook is a preempt point for the timer interrupts
 * (hostPreemptPointLua, host/bsp/hostcore.cpp): on the unit the MIDI
 * interrupt, the MIDI clock and the modulation engine's samples preempt a
 * long script; here they run between two of its instructions (at most every
 * hookInstructions, checked every 250 us). So the hook is set on every state,
 * the watchdog on or off. What those timer runs take is not charged to the
 * script: the watchdog's clock leaves it out (hostPreemptedUs).
 *
 * Off by default (0) in the standalone; the library turns it on
 * (anton_options.lua_watchdog_ms, 250 ms by default, API 7) and so do the fuzz
 * harnesses (tests/fuzz), so a script's endless loop is a Lua error and not
 * a hang of the firmware thread (in zynthian: of every source).
 *
 * Each cut is logged once as a warning (the source's slot, the function
 * and the Lua line it was cut at) and counted per slot (hostLuaWatchdogJson,
 * anton_stats "luaWatchdog"); the re-raises that follow until the firmware's
 * call is reached are not counted again. Firmware thread; built with the
 * firmware's flags.
 */
#include "hostapi.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

#include <map>
#include <string.h>
#include <string>
#include <time.h>

/* src/Midi/MidiOwner.h: the context the running call is for (1-72) */
extern uint8_t midiOwnerTag;
/* host/bsp/hosttasks.cpp */
void host_log(uint8_t level, const char *message);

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
uint64_t cutPass = 0;

struct Cut {
    uint64_t count = 0;
    std::string where;
};
/* per slot (0-71) */
std::map<int, Cut> cuts;

std::string escaped(const std::string &text)
{
    std::string out;
    for (char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if ((unsigned char)c < 0x20) {
            out += ' ';
        } else {
            out += c;
        }
    }
    return out;
}

/* the function cut short and where: the innermost Lua frame's line, the
 * outermost named function (the callback the firmware called) */
std::string whereCut(lua_State *L)
{
    lua_Debug frame;
    std::string line, name;
    int outermost = -1;
    for (int level = 0; level < 32 && lua_getstack(L, level, &frame); level++) {
        if (!lua_getinfo(L, "Sln", &frame)) {
            continue;
        }
        if (line.empty() && frame.currentline > 0) {
            line = std::string(frame.short_src) + ":" + std::to_string(frame.currentline);
        }
        if (frame.name) {
            name = frame.name;
        }
        if (frame.what && strcmp(frame.what, "Lua") == 0) {
            outermost = level;
        }
    }
    if (name.empty() && outermost >= 0 && lua_getstack(L, outermost, &frame)) {
        /* called from C (a value function, a callback): no call-site name;
         * the global the function is stored in */
        lua_getinfo(L, "f", &frame);
        lua_pushglobaltable(L);
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_rawequal(L, -1, -4)) {
                name = lua_tostring(L, -2);
                lua_pop(L, 2);
                break;
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 2);
    }
    if (name.empty()) {
        return line;
    }
    return name + (line.empty() ? "" : " at " + line);
}

const int hookInstructions = 1000;

/* the watchdog's clock: the time without what the timer interrupts took at
 * preempt points (a script is not charged for them) */
uint64_t nowMs(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t us = (uint64_t)now.tv_sec * 1000000 + (uint64_t)now.tv_nsec / 1000;
    return (us - hostPreemptedUs()) / 1000;
}

void hook(lua_State *L, lua_Debug *)
{
    /* the timer interrupts (the MIDI clock and the modulation engine's
     * samples, MIDI in) between two Lua instructions, as on the unit,
     * where they preempt a long script too: a preset's main chunk or a slow
     * callback no longer holds them up */
    hostPreemptPointLua();
    if (!deadlineMs || nowMs() <= deadlineMs) {
        /* a later pass: every hookInstructions again */
        if (lua_gethookcount(L) != hookInstructions) {
            lua_sethook(L, hook, LUA_MASKCOUNT, hookInstructions);
        }
        return;
    }
    fired++;
    if (cutPass != pass) {
        /* the first raise of this pass's cut: reported and counted */
        cutPass = pass;
        HostHeapUncounted host;
        const int slot = (int)midiOwnerTag - 1;
        Cut &cut = cuts[slot];
        cut.count++;
        cut.where = whereCut(L);
        char text[512];
        snprintf(text, sizeof text,
                 "lua watchdog: slot %d: %s ran longer than %d ms in one pass; cut short "
                 "(a Lua error)",
                 slot, cut.where.empty() ? "a call" : cut.where.c_str(), (int)limitMs);
        host_log(1, text);
    }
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

std::string hostLuaWatchdogJson(void)
{
    HostHeapUncounted host;
    uint64_t total = 0;
    std::string slots;
    for (const auto &entry : cuts) {
        total += entry.second.count;
        slots += std::string(slots.empty() ? "" : ",") + "{\"slot\":" + std::to_string(entry.first)
                 + ",\"count\":" + std::to_string(entry.second.count) + ",\"where\":\""
                 + escaped(entry.second.where) + "\"}";
    }
    return "{\"limitMs\":" + std::to_string(limitMs) + ",\"cuts\":" + std::to_string(total)
           + ",\"bySlot\":[" + slots + "]}";
}

void hostLuaWatchdogState(lua_State *L)
{
    /* always: the hook is also the timers' preempt point (above) */
    lua_sethook(L, hook, LUA_MASKCOUNT, hookInstructions);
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
