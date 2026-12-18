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
#include "luaContext.h"
#include "System.h"

#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include <string>
#include "luaPaint.h"

#ifdef ANTON_HOST
/* the host passes a sample on to whoever listens outside (control.cpp) */
void hostPipeOut(uint8_t bank,
                 uint8_t slot,
                 const char *name,
                 float value,
                 uint32_t timeUs);
/* the timestamped lanes' records (host/core/runtime.h: a sample, or a
 * revision marker of the modulation engine's lookahead) */
void hostPipeRecord(uint8_t bank,
                    uint8_t slot,
                    const char *name,
                    float value,
                    uint32_t timeUs,
                    int kind);
/* whether the slot has a host's own outputs (host/core/runtime.h) */
bool hostSlotHasOutputs(uint8_t bank, uint8_t slot);
#endif

namespace
{
    /* per context (a preset cannot starve another) */
    constexpr uint8_t MaxPipes = 16;
    constexpr uint8_t MaxSubscriptions = 32;
    /* the tables, for every context in memory together */
    constexpr uint8_t MaxContexts = 8;
    constexpr uint16_t PipeSlots = MaxPipes * MaxContexts;
    constexpr uint16_t SubscriptionSlots = MaxSubscriptions * MaxContexts;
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
        /* the context whose script acquired it; its slot is the pipe's */
        PresetContext *owner;
        lua_Integer handle;
        char name[MaxName + 1];
        uint32_t sent;
        /* the range its sender declared (pipe_declareRange): the host's
         * lanes report it from the start */
        PipeRange declared;
        /* a name for people its sender gave it (pipe_declareLabel: an
         * output target's name), "" none */
        char label[MaxName + 1];
    };

    struct Subscription {
        bool used;
        /* the context whose script subscribed: the function is in its state */
        PresetContext *subscriber;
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

    Pipe pipes[PipeSlots];
    Subscription subscriptions[SubscriptionSlots];
    lua_Integer lastHandle = 0;
    uint16_t lastGeneration = 0;
    uint16_t nextFirst = 0;
    /* the contexts whose state is delivering now (a subscribed function that
     * waits, and the main loop's tasks run from inside the wait): not
     * entered again, the others are */
    std::vector<PresetContext *> delivering;

    /* a context's slot as pipes know it (1-based bank and slot) */
    uint8_t bankOf(const PresetContext &context)
    {
        return ((uint8_t)(context.bank + 1));
    }

    uint8_t slotOf(const PresetContext &context)
    {
        return ((uint8_t)(context.slot + 1));
    }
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
        PresetContext *owner = &ctx(L);
        for (Pipe &pipe : pipes) {
            if (pipe.used && (pipe.owner == owner) && (pipe.handle == handle)) {
                return (&pipe);
            }
        }
        return (nullptr);
    }

    Subscription *findSubscription(const PresetContext *subscriber,
                                   uint8_t bank,
                                   uint8_t slot,
                                   const char *name)
    {
        for (Subscription &s : subscriptions) {
            if (s.used && (s.subscriber == subscriber) && (s.bank == bank) && (s.slot == slot)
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

    struct NativeListener {
        uint8_t bank;
        uint8_t slot;
        std::string name;
        const void *owner;
        std::function<void(float)> listener;
    };
    std::vector<NativeListener> nativeListeners;

    void publish(uint8_t bank,
                 uint8_t slot,
                 const char *name,
                 float value,
                 uint32_t timeUs)
    {
        /* a copy: a listener may end listeners (not expected, but safe) */
        if (!nativeListeners.empty()) {
            const std::vector<NativeListener> listeners = nativeListeners;
            for (const NativeListener &l : listeners) {
                if ((l.bank == bank) && (l.slot == slot) && (l.name == name)) {
                    l.listener(value);
                }
            }
        }
        const Sample sample = { value, timeUs };
        for (Subscription &s : subscriptions) {
            /* a suspended subscriber hears nothing (nor later) */
            if (s.used && (s.bank == bank) && (s.slot == slot)
                && (strcmp(s.name, name) == 0)
                && !(s.subscriber && s.subscriber->suspended)) {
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
        LUA_PAINT_PURITY(L, "pipe.acquire");
        const char *name = checkName(L, 1);
        PresetContext *owner = &ctx(L);
        uint8_t own = 0;

        for (Pipe &pipe : pipes) {
            if (pipe.used && (pipe.owner == owner)) {
                own++;
                if (strcmp(pipe.name, name) == 0) {
                    lua_pushinteger(L, pipe.handle);
                    return (1);
                }
            }
        }
        for (Pipe &pipe : pipes) {
            if ((own < MaxPipes) && !pipe.used) {
                pipe.owner = owner;
                if (++lastHandle <= 0) {
                    lastHandle = 1;
                }
                pipe.used = true;
                pipe.handle = lastHandle;
                strcpy(pipe.name, name);
                pipe.sent = 0;
                pipe.declared = PipeRange::none;
                pipe.label[0] = '\0';
                lua_pushinteger(L, pipe.handle);
                return (1);
            }
        }
        return (luaL_error(L, "failed: no free data pipe (16 in use)"));
    }

    int pipe_send(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "pipe.send");
        Pipe *pipe = findPipe(L, 1);
        const float value = (float)luaL_checknumber(L, 2);

        if (!pipe) {
            lua_pushboolean(L, 0);
            return (1);
        }
        const uint32_t now = micros();
        const PresetContext &owner = *pipe->owner;
        pipe->sent++;
        publish(bankOf(owner), slotOf(owner), pipe->name, value, now);
#ifdef ANTON_HOST
        hostPipeOut(bankOf(owner), slotOf(owner), pipe->name, value, now);
        hostPipeRecord(bankOf(owner), slotOf(owner), pipe->name, value, now, 2);
#endif
        lua_pushboolean(L, 1);
        return (1);
    }

    int pipe_release(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "pipe.release");
        Pipe *pipe = findPipe(L, 1);

        if (pipe) {
            pipe->used = false;
        }
        lua_pushboolean(L, pipe != nullptr);
        return (1);
    }

    int pipe_subscribe(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "pipe.subscribe");
        const lua_Integer bank = luaL_checkinteger(L, 1);
        const lua_Integer slot = luaL_checkinteger(L, 2);
        checkBankSlot(L, bank, slot);
        const char *name = checkName(L, 3);
        luaL_checktype(L, 4, LUA_TFUNCTION);

        PresetContext *subscriber = &ctx(L);
        Subscription *s = findSubscription(subscriber, (uint8_t)bank, (uint8_t)slot, name);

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
        uint8_t own = 0;
        for (const Subscription &other : subscriptions) {
            own += (other.used && (other.subscriber == subscriber)) ? 1 : 0;
        }
        for (Subscription &free : subscriptions) {
            if ((own < MaxSubscriptions) && !free.used) {
                free.subscriber = subscriber;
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
        LUA_PAINT_PURITY(L, "pipe.unsubscribe");
        const lua_Integer bank = luaL_checkinteger(L, 1);
        const lua_Integer slot = luaL_checkinteger(L, 2);
        const char *name = luaL_checkstring(L, 3);
        Subscription *s = nullptr;

        if ((bank >= 1) && (bank <= Banks) && (slot >= 1)
            && (slot <= SlotsInBank)) {
            s = findSubscription(&ctx(L), (uint8_t)bank, (uint8_t)slot, name);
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

void pipe_fromOutside(uint8_t bank,
                      uint8_t slot,
                      const char *name,
                      float value,
                      uint32_t timeUs)
{
    receivedFromOutside++;
    publish(bank, slot, name, value, timeUs);
}

int16_t pipe_acquireFor(PresetContext &context, const char *name, lua_Integer *handle)
{
    uint8_t own = 0;
    for (uint16_t i = 0; i < PipeSlots; i++) {
        Pipe &pipe = pipes[i];
        if (pipe.used && (pipe.owner == &context)) {
            own++;
            if (strncmp(pipe.name, name, MaxName) == 0) {
                *handle = pipe.handle;
                return ((int16_t)i);
            }
        }
    }
    for (uint16_t i = 0; (own < MaxPipes) && (i < PipeSlots); i++) {
        Pipe &pipe = pipes[i];
        if (!pipe.used) {
            pipe.owner = &context;
            if (++lastHandle <= 0) {
                lastHandle = 1;
            }
            pipe.handle = lastHandle;
            strncpy(pipe.name, name, MaxName);
            pipe.name[MaxName] = '\0';
            pipe.sent = 0;
            pipe.declared = PipeRange::none;
            pipe.label[0] = '\0';
            pipe.used = true;
            *handle = pipe.handle;
            return ((int16_t)i);
        }
    }
    return (-1);
}

namespace
{
    Pipe *pipeAt(PresetContext &context, int16_t index, lua_Integer handle)
    {
        if ((index < 0) || (index >= (int16_t)PipeSlots)) {
            return (nullptr);
        }
        Pipe &pipe = pipes[index];
        return ((pipe.used && (pipe.owner == &context) && (pipe.handle == handle)) ? &pipe
                                                                                   : nullptr);
    }
} // namespace

bool pipe_sampleLocal(PresetContext &context, int16_t index, lua_Integer handle, float value,
                      uint32_t timeUs)
{
    Pipe *pipe = pipeAt(context, index, handle);
    if (!pipe) {
        return (false);
    }
#ifndef ANTON_HOST
    pipe->sent++;
#endif
    publish(bankOf(context), slotOf(context), pipe->name, value, timeUs);
    return (true);
}

bool pipe_sampleOut(PresetContext &context, int16_t index, lua_Integer handle, float value,
                    uint32_t timeUs)
{
#ifdef ANTON_HOST
    Pipe *pipe = pipeAt(context, index, handle);
    if (!pipe) {
        return (false);
    }
    pipe->sent++;
    hostPipeOut(bankOf(context), slotOf(context), pipe->name, value, timeUs);
    return (true);
#else
    (void)context;
    (void)index;
    (void)handle;
    (void)value;
    (void)timeUs;
    return (false);
#endif
}

bool pipe_recordOut(PresetContext &context, int16_t index, lua_Integer handle, float value,
                    uint32_t timeUs, bool marker)
{
#ifdef ANTON_HOST
    Pipe *pipe = pipeAt(context, index, handle);
    if (!pipe) {
        return (false);
    }
    hostPipeRecord(bankOf(context), slotOf(context), pipe->name, value, timeUs, marker ? 1 : 0);
    return (true);
#else
    (void)context;
    (void)index;
    (void)handle;
    (void)value;
    (void)timeUs;
    (void)marker;
    return (false);
#endif
}

bool pipe_declareRange(PresetContext &context, int16_t index, lua_Integer handle,
                       PipeRange range)
{
    Pipe *pipe = pipeAt(context, index, handle);
    if (!pipe) {
        return (false);
    }
    pipe->declared = range;
    return (true);
}

bool pipe_outputsAvailable(PresetContext &context)
{
#ifdef ANTON_HOST
    return (hostSlotHasOutputs(bankOf(context), slotOf(context)));
#else
    (void)context;
    return (false);
#endif
}

bool pipe_declareLabel(PresetContext &context, int16_t index, lua_Integer handle,
                       const char *label)
{
    Pipe *pipe = pipeAt(context, index, handle);
    if (!pipe) {
        return (false);
    }
    strncpy(pipe->label, label ? label : "", MaxName);
    pipe->label[MaxName] = '\0';
    return (true);
}

void pipe_listen(uint8_t bank,
                 uint8_t slot,
                 const char *name,
                 const void *owner,
                 std::function<void(float)> listener)
{
    nativeListeners.push_back({ bank, slot, name, owner, listener });
}

void pipe_unlisten(const void *owner)
{
    nativeListeners.erase(std::remove_if(nativeListeners.begin(),
                                         nativeListeners.end(),
                                         [owner](const NativeListener &l) {
                                             return (l.owner == owner);
                                         }),
                          nativeListeners.end());
}

void pipe_run(void)
{
    uint16_t budget = RunBudget;
    const uint16_t first = nextFirst;
    nextFirst = (uint16_t)((nextFirst + 1) % SubscriptionSlots);

    for (uint16_t k = 0; (k < SubscriptionSlots) && (budget > 0); k++) {
        Subscription &s = subscriptions[(first + k) % SubscriptionSlots];

        if (!s.used || !s.subscriber || !s.subscriber->L || s.subscriber->suspended) {
            continue;
        }
        PresetContext *subscriber = s.subscriber;
        if (std::find(delivering.begin(), delivering.end(), subscriber)
            != delivering.end()) {
            continue;
        }
        lua_State *L = subscriber->L;
        delivering.push_back(subscriber);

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
        delivering.erase(std::find(delivering.begin(), delivering.end(), subscriber));
    }
}

void pipe_reset(PresetContext &context)
{
    /* the context's own only: its subscriptions (their functions are in
     * its state) and its pipes; others' subscribers simply stop hearing */
    for (Subscription &s : subscriptions) {
        if (s.used && (s.subscriber == &context)) {
            release(context.L, s);
        }
    }
    for (Pipe &pipe : pipes) {
        if (pipe.used && (pipe.owner == &context)) {
            pipe.used = false;
        }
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
    /* the foreground's (the preset on screen) */
    const PresetContext &shown = foregroundContext();
    add(snprintf(buffer + used,
                 size - used,
                 "owner %u %u received %lu errors %lu",
                 bankOf(shown),
                 slotOf(shown),
                 (unsigned long)receivedFromOutside,
                 (unsigned long)errors));
    for (const Pipe &pipe : pipes) {
        if (pipe.used && (pipe.owner == &shown)) {
            add(snprintf(buffer + used,
                         size - used,
                         "\npipe %ld %s sent %lu",
                         (long)pipe.handle,
                         pipe.name,
                         (unsigned long)pipe.sent));
        }
    }
    for (const Subscription &s : subscriptions) {
        if (s.used && (s.subscriber == &shown)) {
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

namespace
{
    /* a name for the lanes list: %XX for a space, a control character, %
     * or a byte above 0x7E */
    void escapeName(const char *name, char *out, size_t size)
    {
        size_t e = 0;
        for (const char *p = name; *p && (e + 4 < size); p++) {
            unsigned char c = (unsigned char)*p;
            if ((c <= ' ') || (c == '%') || (c >= 0x7F)) {
                e += snprintf(out + e, size - e, "%%%02X", c);
            } else {
                out[e++] = (char)c;
            }
        }
        out[e] = '\0';
    }
} // namespace

size_t pipe_describeAll(char *buffer, size_t size)
{
    size_t used = 0;

    if (size == 0) {
        return (0);
    }
    buffer[0] = '\0';
    for (const Pipe &pipe : pipes) {
        if (!pipe.used || !pipe.owner) {
            continue;
        }
        char escaped[3 * MaxName + 1];
        char label[3 * MaxName + 8];
        escapeName(pipe.name, escaped, sizeof(escaped));
        label[0] = '\0';
        if (pipe.label[0]) {
            strcpy(label, " label ");
            escapeName(pipe.label, label + 7, sizeof(label) - 7);
        }
        const char *declared = (pipe.declared == PipeRange::unipolar) ? " declared 0..1"
                               : (pipe.declared == PipeRange::bipolar) ? " declared -1..1"
                                                                       : "";
        int n = snprintf(buffer + used,
                         size - used,
                         "%slane %u %u %s sent %lu%s%s",
                         used ? "\n" : "",
                         bankOf(*pipe.owner),
                         slotOf(*pipe.owner),
                         escaped,
                         (unsigned long)pipe.sent,
                         label,
                         declared);
        if ((n < 0) || ((size_t)n >= size - used)) {
            break;
        }
        used += (size_t)n;
    }
    return (used);
}
