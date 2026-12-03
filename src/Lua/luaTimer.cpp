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

#include "luaTimer.h"
#include "luaExtensionBase.h"
#include "System.h"

#include <algorithm>
#include <vector>
#include "luaPaint.h"

/*
 * timer.*: each preset context has a timer of its own (a task of the
 * scheduler, made the first time its script names the timer), so two
 * presets in memory tick each at its own period
 * (docs/per-preset-contexts.md). The task finds its context in a table:
 * the scheduler's callbacks take no argument.
 */
namespace
{
    std::vector<PresetContext *> timed;
    /* tasks of contexts that ended, disabled, kept in the scheduler's list
     * for the next context: a task deleted while the scheduler runs
     * another (a preset ended from a SysEx task) may be the next it walks
     * to */
    std::vector<Task *> spare;

    void runContextTimer(void)
    {
        Task *task = System::tasks.getCurrentTask();

        for (PresetContext *context : timed) {
            if (context->timer.task == task) {
                /* a suspended preset's timer does not tick its script */
                if (context->L && !context->suspended) {
                    timer_runCallback(context->L);
                }
                return;
            }
        }
    }

    Task &taskOf(lua_State *L)
    {
        PresetContext &context = ctx(L);

        if (!context.timer.task) {
            if (!spare.empty()) {
                context.timer.task = spare.back();
                spare.pop_back();
                context.timer.task->set(500000, TASK_FOREVER, &runContextTimer);
            } else {
                context.timer.task = new Task(500000, TASK_FOREVER, &runContextTimer);
                System::tasks.addTask(*context.timer.task);
            }
            timed.push_back(&context);
        }
        return (*context.timer.task);
    }
} // namespace

void timer_reset(PresetContext &context)
{
    if (context.timer.task) {
        context.timer.task->disable();
        spare.push_back(context.timer.task);
        context.timer.task = nullptr;
        timed.erase(std::remove(timed.begin(), timed.end(), &context), timed.end());
    }
    context.timer.lastTick = 0;
}

int luaopen_timer(lua_State *L)
{
    luaL_newlib(L, timer_functions);
    return 1;
}

int timer_enable(lua_State *L)
{
    LUA_PAINT_PURITY(L, "timer.enable");
    lua_settop(L, 0);
    taskOf(L).enable();

    return (0);
}

int timer_disable(lua_State *L)
{
    LUA_PAINT_PURITY(L, "timer.disable");
    lua_settop(L, 0);
    taskOf(L).disable();

    return (0);
}

int timer_isEnabled(lua_State *L)
{
    lua_pushboolean(L, taskOf(L).isEnabled());
    return (1);
}

int timer_setPeriod(lua_State *L)
{
    LUA_PAINT_PURITY(L, "timer.setPeriod");
    lua_settop(L, 1);

    /* A fraction is rounded to the millisecond, as the mk2 does (its
     * presets compute periods from a tempo); an integer is taken as it is. */
    lua_Number requested = luaL_checknumber(L, 1);
    int period = (int)(requested + ((requested < 0) ? -0.5f : 0.5f));

    if (period < 10) {
        return (luaL_error(L, "Minimum timer period is 10 mSec"));
    }

    /* A minute. The interval is held in microseconds, so anything much longer
     * than this overflows the unsigned long it is kept in. */
    if (period > 60000) {
        return (luaL_error(L, "Maximum timer period is 60000 mSec"));
    }

    taskOf(L).setInterval(period * 1000);

    return (0);
}

int timer_getPeriod(lua_State *L)
{
    unsigned long interval = taskOf(L).getInterval();

    lua_pushinteger(L, interval / 1000);
    return (1);
}

int timer_setBpm(lua_State *L)
{
    LUA_PAINT_PURITY(L, "timer.setBpm");
    lua_settop(L, 1);

    int bpm = luaL_checkinteger(L, 1);

    /* The lower bound is what was missing: zero divided the tick length by it,
     * and a negative one set an interval of some hundreds of seconds. */
    if (bpm < 1) {
        return (luaL_error(L, "Minimum timer BPM is 1"));
    }

    if (bpm > 6000) {
        return (luaL_error(L, "Maximum timer BPM is 6000"));
    }

    taskOf(L).setInterval(60000000 / bpm);

    return (0);
}

int timer_getBpm(lua_State *L)
{
    unsigned long interval = taskOf(L).getInterval();

    lua_pushinteger(L, (interval > 0) ? (60000000 / interval) : 0);
    return (1);
}

void timer_runCallback(lua_State *L)
{
    /* The periods since the last tick, at least one, as the mk2 passes
     * them (onTick(ticks)): a task that ran late says how late. A script
     * that takes no argument is not bothered by it. */
    uint32_t &lastTick = ctx(L).timer.lastTick;
    const uint32_t now = micros();
    const unsigned long interval = taskOf(L).getInterval();
    lua_Integer ticks = 1;

    if ((lastTick != 0) && (interval > 0)) {
        ticks = (lua_Integer)((now - lastTick + interval / 2) / interval);
        if (ticks < 1) {
            ticks = 1;
        }
    }
    lastTick = now;

    luaLE_getModuleFunction(L, "timer", "onTick");

    if (lua_isfunction(L, -1)) {
        lua_pushinteger(L, ticks);
        if (lua_pcall(L, 1, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function 'timer.callback': %s",
                                 lua_tostring(L, -1));
        }
    }
}
