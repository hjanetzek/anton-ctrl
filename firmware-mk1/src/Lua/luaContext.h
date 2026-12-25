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

#include "luaTransportState.h"
#include "MidiOwner.h"

extern "C" {
#include "lua.h"
}

class Preset;
class ParameterMap;
class Task;

/* timer.*: the context's task (made when the script first names it) and
 * when it last ticked (onTick(ticks)) */
struct TimerState {
    Task *task = nullptr;
    uint32_t lastTick = 0;
};
class MainDelegate;
struct ContextState;

/*
 * One preset in memory: its model, its parameter map and its Lua state, with
 * everything the script set up (apps/controller/src/Model/PresetContexts.h
 * makes and ends them). The core's per-preset state is here too; the
 * application's is in ContextState.
 */
struct PresetContext {
    /* the slot it was loaded from (0-based bank and slot) */
    uint8_t bank = 0;
    uint8_t slot = 0;
    /* the Lua state, or nullptr while the preset runs no script */
    lua_State *L = nullptr;
    /* the preset's model and its parameter map, the context's own */
    Preset *preset = nullptr;
    ParameterMap *map = nullptr;
    /* the application's per-preset state (schedule, callbacks, ...) */
    ContextState *state = nullptr;
    /* what the bindings ask of the application */
    MainDelegate *delegate = nullptr;
    /* the script has been told onEnter (and not onLeave or onExit since) */
    bool entered = false;
    /* pinned: kept in memory, running, when another preset is shown */
    bool pinned = false;
    /* suspended: kept in memory but not running (a preset switched away
     * from, not pinned: no MIDI, timer, schedule, pipes or clock until it
     * is shown again; UG p32, LX p6) */
    bool suspended = false;
    uint32_t suspendedAt = 0;
    /* when it was last brought forward (a counter): the least recently
     * shown suspended context is evicted first */
    uint32_t lastShown = 0;
    TimerState timer;
    /* transport.*: its internal clock and what it follows */
    TransportState transport;
    /* midi.at(time): its sends are held until then */
    bool midiHolding = false;
    uint32_t midiHoldUntil = 0;
    /* the same time in us (transport_micros64's clock, the fraction of the
     * ms kept): a timed output places the message at its frame */
    uint64_t midiHoldUntilUs = 0;
    /* midi.parent(id [, {replay = true}]) (the host's, docs/mpe-plan.md
     * A3): the notes it sends after it are made from that note (0: none),
     * with the record's flags (REPLAY: from the parent's start) */
    uint32_t midiParent = 0;
    uint8_t midiParentFlags = 0;
    /* (API 27) midi.parent(id, {follow = ..., amount = a}): the kinds of
     * the parent's expressions the host passes on to those notes live
     * (MidiOwner.h MidiNoteMeta::follow), and the part of them */
    uint8_t midiParentFollow = 0;
    float midiParentAmount = 1.0f;
    /* midi.thru(on) (the host's, LUA-API.md "Anton extensions"): false, the
     * router's thru forwards none of the channel messages meant for this
     * context (the script plays the notes itself); true again when its
     * Lua state closes */
    bool midiThru = true;
};

/** @brief The context of a Lua state (a coroutine shares its main state's). */
#if defined(ANTON_HOST) && defined(ANTON_RT_GUARD)
/* the host's real-time threads (MidiCycle::cycle's) never run Lua
 * (host/bsp/hostapi.h hostRealtimeGuard; docs/native-timing-plan.md T0) */
extern thread_local bool hostRealtimeThread;
[[noreturn]] void hostRealtimeViolation(const char *where);
#define LUA_RT_GUARD(where)                                                                        \
    do {                                                                                           \
        if (hostRealtimeThread) {                                                                  \
            hostRealtimeViolation(where);                                                          \
        }                                                                                          \
    } while (0)
#else
#define LUA_RT_GUARD(where) ((void)0)
#endif

inline PresetContext &ctx(lua_State *L)
{
    LUA_RT_GUARD("Lua (ctx)");
    return (**static_cast<PresetContext **>(lua_getextraspace(L)));
}

/** @brief A context's tag for the MIDI it sends and the MIDI meant for it
 *  (MidiOwner.h): 1 + bank * 12 + slot. */
inline uint8_t contextTag(const PresetContext &context)
{
    return ((uint8_t)(1 + (context.bank * 12) + context.slot));
}

/** @brief Whether the MIDI message being handled now reaches @p context
 *  (the host's tagged input: one context, or every one; the host's shared
 *  transport clock every one not waiting for its join). */
inline bool midiInReaches(const PresetContext &context)
{
    return ((midiInTarget == 0) || (midiInTarget == contextTag(context))
            || ((midiInTarget == midiTagTransport) && !midiInIsWaiting(contextTag(context))));
}

/** @brief The context on screen (one at a time for now); there always is
 *  one, an empty one before the first preset. Made by the application. */
PresetContext &foregroundContext(void);

/** @brief The foreground's Lua state, or nullptr when it runs no script. */
inline lua_State *foregroundLua(void)
{
    return (foregroundContext().L);
}

/** @brief Whether the router's thru forwards the channel messages meant
 *  for the context with @p tag (MidiOwner.h; 0: every one, the foreground's
 *  setting): midi.thru, true but for a running context that turned it off
 *  (made by the application). */
bool midiThruFor(uint8_t tag);

/** @brief Calls @p call for every context in memory (made by the
 *  application); the callback must not end a context. */
void forEachContext(void (*call)(PresetContext &context));

