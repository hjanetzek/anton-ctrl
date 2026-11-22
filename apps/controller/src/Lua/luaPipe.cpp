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
 * @file luaPipe.cpp
 *
 * @brief Data pipes (the mk2's pipe module). See luaPipe.h.
 *
 * Fixed tables, as everything the timer and the main loop share: 16 pipes
 * and 32 subscriptions for the running preset, 64 samples queued per
 * subscription. A producer that is not the script (the host, from the
 * control port) only queues, with interrupts masked, as the ISR queues do.
 */

#include "luaPipe.h"
#include "System.h"

#include <stdio.h>
#include <string.h>

#ifdef ELECTRA_HOST
/* the host passes a sample on to whoever listens outside (control.cpp) */
void hostPipeOut(uint8_t bank,
                 uint8_t slot,
                 const char *name,
                 float value,
                 uint32_t timeUs);
#endif

namespace
{
    constexpr uint8_t MaxPipes = 16;
    constexpr uint8_t MaxSubscriptions = 32;
    constexpr uint8_t QueueDepth = 64;
    constexpr size_t MaxName = 31;
    constexpr uint8_t Banks = 6;
    constexpr uint8_t SlotsInBank = 12;
    /* subscribed functions run per scheduler pass, at most */
    constexpr uint16_t RunBudget = 256;

    struct Sample {
        float value;
        uint32_t timeUs; /* micros() when it was sent */
    };

    struct Pipe {
        bool used;
        lua_Integer handle;
        char name[MaxName + 1];
        uint32_t sent;
    };

    struct Subscription {
        bool used;
        uint16_t generation;
        uint8_t bank;
        uint8_t slot;
        char name[MaxName + 1];
        int functionRef;
        Sample queue[QueueDepth];
        uint8_t head;
        uint8_t count;
        uint32_t delivered;
        uint32_t dropped;
    };

    Pipe pipes[MaxPipes];
    Subscription subscriptions[MaxSubscriptions];
    uint8_t ownBank = 1;
    uint8_t ownSlot = 1;
    lua_Integer lastHandle = 0;
    uint16_t lastGeneration = 0;
    uint8_t nextFirst = 0;
    bool delivering = false;
    uint32_t receivedFromOutside = 0;
    uint32_t errors = 0;

    const char *checkName(lua_State *L, int index)
    {
        size_t length = 0;
        const char *name = luaL_checklstring(L, index, &length);
        luaL_argcheck(L, length > 0, index, "failed: the pipe name is empty");
        luaL_argcheck(L,
                      length <= MaxName,
                      index,
                      "failed: the pipe name is longer than 31 characters");
        return (name);
    }

    Pipe *findPipe(lua_State *L, int index)
    {
        if (!lua_isinteger(L, index)) {
            return (nullptr);
        }
        const lua_Integer handle = lua_tointeger(L, index);
        for (Pipe &pipe : pipes) {
            if (pipe.used && (pipe.handle == handle)) {
                return (&pipe);
            }
        }
        return (nullptr);
    }

    Subscription *findSubscription(uint8_t bank, uint8_t slot, const char *name)
    {
        for (Subscription &s : subscriptions) {
            if (s.used && (s.bank == bank) && (s.slot == slot)
                && (strcmp(s.name, name) == 0)) {
                return (&s);
            }
        }
        return (nullptr);
    }

    void checkBankSlot(lua_State *L, lua_Integer bank, lua_Integer slot)
    {
        luaL_argcheck(
            L, (bank >= 1) && (bank <= Banks), 1, "failed: bank must be 1-6");
        luaL_argcheck(L,
                      (slot >= 1) && (slot <= SlotsInBank),
                      2,
                      "failed: slot must be 1-12");
    }

    void push(Subscription &s, const Sample &sample)
    {
        __disable_irq();
        if (s.count == QueueDepth) {
            s.head = (uint8_t)((s.head + 1) % QueueDepth);
            s.count--;
            s.dropped++;
        }
        s.queue[(s.head + s.count) % QueueDepth] = sample;
        s.count++;
        __enable_irq();
    }

    bool pop(Subscription &s, Sample &sample)
    {
        bool got = false;
        __disable_irq();
        if (s.count > 0) {
            sample = s.queue[s.head];
            s.head = (uint8_t)((s.head + 1) % QueueDepth);
            s.count--;
            got = true;
        }
        __enable_irq();
        return (got);
    }

    void publish(uint8_t bank,
                 uint8_t slot,
                 const char *name,
                 float value,
                 uint32_t timeUs)
    {
        const Sample sample = { value, timeUs };
        for (Subscription &s : subscriptions) {
            if (s.used && (s.bank == bank) && (s.slot == slot)
                && (strcmp(s.name, name) == 0)) {
                push(s, sample);
            }
        }
    }

    void release(lua_State *L, Subscription &s)
    {
        if (L && (s.functionRef != LUA_NOREF)) {
            luaL_unref(L, LUA_REGISTRYINDEX, s.functionRef);
        }
        __disable_irq();
        s.used = false;
        s.functionRef = LUA_NOREF;
        s.count = 0;
        s.head = 0;
        __enable_irq();
    }

    /* --- the module --- */

    int pipe_acquire(lua_State *L)
    {
        const char *name = checkName(L, 1);

        for (Pipe &pipe : pipes) {
            if (pipe.used && (strcmp(pipe.name, name) == 0)) {
                lua_pushinteger(L, pipe.handle);
                return (1);
            }
        }
        for (Pipe &pipe : pipes) {
            if (!pipe.used) {
                if (++lastHandle <= 0) {
                    lastHandle = 1;
                }
                pipe.used = true;
                pipe.handle = lastHandle;
                strcpy(pipe.name, name);
                pipe.sent = 0;
                lua_pushinteger(L, pipe.handle);
                return (1);
            }
        }
        return (luaL_error(L, "failed: no free data pipe (16 in use)"));
    }

    int pipe_send(lua_State *L)
    {
        Pipe *pipe = findPipe(L, 1);
        const float value = (float)luaL_checknumber(L, 2);

        if (!pipe) {
            lua_pushboolean(L, 0);
            return (1);
        }
        const uint32_t now = micros();
        pipe->sent++;
        publish(ownBank, ownSlot, pipe->name, value, now);
#ifdef ELECTRA_HOST
        hostPipeOut(ownBank, ownSlot, pipe->name, value, now);
#endif
        lua_pushboolean(L, 1);
        return (1);
    }

    int pipe_release(lua_State *L)
    {
        Pipe *pipe = findPipe(L, 1);

        if (pipe) {
            pipe->used = false;
        }
        lua_pushboolean(L, pipe != nullptr);
        return (1);
    }

    int pipe_subscribe(lua_State *L)
    {
        const lua_Integer bank = luaL_checkinteger(L, 1);
        const lua_Integer slot = luaL_checkinteger(L, 2);
        checkBankSlot(L, bank, slot);
        const char *name = checkName(L, 3);
        luaL_checktype(L, 4, LUA_TFUNCTION);

        Subscription *s = findSubscription((uint8_t)bank, (uint8_t)slot, name);

        if (s) {
            /* the same pipe again: the function is replaced, what is
             * queued stays */
            lua_pushvalue(L, 4);
            const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
            luaL_unref(L, LUA_REGISTRYINDEX, s->functionRef);
            s->functionRef = ref;
            s->generation = ++lastGeneration;
            lua_pushboolean(L, 1);
            return (1);
        }
        for (Subscription &free : subscriptions) {
            if (!free.used) {
                lua_pushvalue(L, 4);
                free.functionRef = luaL_ref(L, LUA_REGISTRYINDEX);
                free.bank = (uint8_t)bank;
                free.slot = (uint8_t)slot;
                strcpy(free.name, name);
                free.head = 0;
                free.count = 0;
                free.delivered = 0;
                free.dropped = 0;
                free.generation = ++lastGeneration;
                free.used = true;
                lua_pushboolean(L, 1);
                return (1);
            }
        }
        return (luaL_error(L, "failed: too many pipe subscriptions (32)"));
    }

    int pipe_unsubscribe(lua_State *L)
    {
        const lua_Integer bank = luaL_checkinteger(L, 1);
        const lua_Integer slot = luaL_checkinteger(L, 2);
        const char *name = luaL_checkstring(L, 3);
        Subscription *s = nullptr;

        if ((bank >= 1) && (bank <= Banks) && (slot >= 1)
            && (slot <= SlotsInBank)) {
            s = findSubscription((uint8_t)bank, (uint8_t)slot, name);
        }
        if (s) {
            release(L, *s);
        }
        lua_pushboolean(L, s != nullptr);
        return (1);
    }

    int pipe_isAvailable(lua_State *L)
    {
        lua_pushboolean(L, 1);
        return (1);
    }

    const luaL_Reg pipe_functions[] = { { "acquire", pipe_acquire },
                                        { "send", pipe_send },
                                        { "release", pipe_release },
                                        { "subscribe", pipe_subscribe },
                                        { "unsubscribe", pipe_unsubscribe },
                                        { "isAvailable", pipe_isAvailable },
                                        { nullptr, nullptr } };
} // namespace

int luaopen_pipe(lua_State *L)
{
    luaL_newlib(L, pipe_functions);
    return (1);
}

void pipe_setOwner(uint8_t bank, uint8_t slot)
{
    ownBank = bank;
    ownSlot = slot;
}

void pipe_fromOutside(uint8_t bank,
                      uint8_t slot,
                      const char *name,
                      float value,
                      uint32_t timeUs)
{
    receivedFromOutside++;
    publish(bank, slot, name, value, timeUs);
}

void pipe_run(lua_State *L)
{
    /* not into a state that is already delivering (a subscribed function
     * that waits, and the main loop's tasks run from inside the wait) */
    if (!L || delivering) {
        return;
    }
    delivering = true;

    uint16_t budget = RunBudget;
    const uint8_t first = nextFirst;
    nextFirst = (uint8_t)((nextFirst + 1) % MaxSubscriptions);

    for (uint8_t k = 0; (k < MaxSubscriptions) && (budget > 0); k++) {
        Subscription &s = subscriptions[(first + k) % MaxSubscriptions];

        if (!s.used) {
            continue;
        }
        /* only what was queued when its turn came: a function sending to
         * its own pipe is heard on the next pass, not in a loop */
        uint8_t owed = s.count;
        const uint16_t generation = s.generation;
        Sample sample;

        while ((owed-- > 0) && (budget > 0) && s.used
               && (s.generation == generation) && pop(s, sample)) {
            budget--;
            LuaStackGuard guard(L);

            lua_rawgeti(L, LUA_REGISTRYINDEX, s.functionRef);
            if (!lua_isfunction(L, -1)) {
                break;
            }
            lua_pushnumber(L, sample.value);
            /* when it was sent, on the schedule.now() clock (ms) */
            const uint32_t ageUs = micros() - sample.timeUs;
            lua_pushnumber(L, (lua_Number)millis() - (lua_Number)ageUs / 1000);
            s.delivered++;

            if (lua_pcall(L, 2, 0, 0) != LUA_OK) {
                errors++;
                /* rate limited: a function that raises on every sample
                 * must not flood the log */
                static uint32_t lastReport = 0;
                const uint32_t now = millis();
                if ((lastReport == 0) || ((now - lastReport) >= 2000)) {
                    lastReport = now;
                    System::logger.write(LOG_LUA,
                                         "pipe subscription: error: %s",
                                         lua_tostring(L, -1));
                }
            }
        }
    }
    delivering = false;
}

void pipe_reset(lua_State *L)
{
    for (Subscription &s : subscriptions) {
        if (s.used) {
            release(L, s);
        }
    }
    for (Pipe &pipe : pipes) {
        pipe.used = false;
    }
}

size_t pipe_describe(char *buffer, size_t size)
{
    size_t used = 0;
    auto add = [&](int n) {
        if (n > 0) {
            used += (size_t)n;
            if (used >= size) {
                used = size - 1;
            }
        }
    };

    if (size == 0) {
        return (0);
    }
    buffer[0] = '\0';
    add(snprintf(buffer + used,
                 size - used,
                 "owner %u %u received %lu errors %lu",
                 ownBank,
                 ownSlot,
                 (unsigned long)receivedFromOutside,
                 (unsigned long)errors));
    for (const Pipe &pipe : pipes) {
        if (pipe.used) {
            add(snprintf(buffer + used,
                         size - used,
                         "\npipe %ld %s sent %lu",
                         (long)pipe.handle,
                         pipe.name,
                         (unsigned long)pipe.sent));
        }
    }
    for (const Subscription &s : subscriptions) {
        if (s.used) {
            add(snprintf(buffer + used,
                         size - used,
                         "\nsubscription %u %u %s queued %u delivered %lu "
                         "dropped %lu",
                         s.bank,
                         s.slot,
                         s.name,
                         s.count,
                         (unsigned long)s.delivered,
                         (unsigned long)s.dropped));
        }
    }
    return (used);
}
