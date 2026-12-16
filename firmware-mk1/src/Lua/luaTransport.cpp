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

#include "luaTransport.h"
#include "luaContext.h"
#include "luaExtensionBase.h"
#include "MidiInputCallback.h"
#include "MidiOutput.h"
#include "MidiOwner.h"

#include <math.h>
#include <string.h>
#include <vector>
#include "luaPaint.h"

/*
 * The internal clock: the mk2's transport is a clock master as well as a
 * follower. None of it is documented (the transport page of the mk2
 * reference does not load); what it does here is inferred from the
 * published presets, and docs/mk2-lua-gaps.md in the host build lists
 * each assumption:
 *
 * - enableClock() arms the generator, disableClock() disarms it (and
 *   stops it). startClock(), stopClock() and continueClock() do nothing
 *   while it is disarmed.
 * - startClock() sends Start to the outputs and runs transport.onStart(),
 *   then the clock runs: 24 pulses a quarter note at setTempo()'s tempo,
 *   a Clock to every output and transport.onClock() for each.
 *   stopClock() sends Stop, runs onStop() and the pulses stop;
 *   continueClock() sends Continue, runs onContinue() and they go on.
 * - The callbacks get { internal = true } where an incoming message gives
 *   { interface, port }, and run from the scheduler task, not inside the
 *   call that caused them. Like the incoming ones they run only while
 *   transport.enable() is in force.
 * - The pulses are sent from a timer interrupt (transport_tick(),
 *   SystemTasks::timerMidiClock, every 250 us), so a repaint, a slow Lua
 *   callback or a busy main loop does not move them; only their onClock()
 *   callbacks wait for the scheduler task. The interrupt runs no Lua and
 *   does not touch the display: it counts the callbacks it owes.
 * - setClockOutputs({ { interface = , port = }, ... }) is where it is
 *   sent (none by default); interface 3 is all of them.
 * - setClockSource(interface, port) follows only the clock arriving there
 *   (interface 3: any interface); clearClockSource() follows any.
 * - getBpm() is the tempo of the clock arriving (from the last 24 pulses),
 *   nil until a quarter note's worth has come or when none came for half
 *   a second; while the internal clock is armed and none arrives, its own
 *   tempo.
 */
namespace
{
    /* the contexts whose internal clock is armed, for the interrupt: a
     * fixed table, changed with interrupts masked */
    constexpr uint8_t maxClocks = 16;

    /* the host's transport (transport_setHostClock): its tempo, 0 for
     * none, and the input its clock arrives on */
    volatile float hostBpm = 0;
    uint8_t hostInterface = 0;
    uint8_t hostPort = 0;
    PresetContext *clocks[maxClocks];
    uint8_t clockCount = 0;

    void addClock(PresetContext *context)
    {
        __disable_irq();
        bool found = false;
        for (uint8_t i = 0; i < clockCount; i++) {
            found = found || (clocks[i] == context);
        }
        if (!found && (clockCount < maxClocks)) {
            clocks[clockCount++] = context;
        }
        __enable_irq();
    }

    void removeClock(PresetContext *context)
    {
        __disable_irq();
        for (uint8_t i = 0; i < clockCount; i++) {
            if (clocks[i] == context) {
                clocks[i] = clocks[--clockCount];
                break;
            }
        }
        __enable_irq();
    }

    bool fromSource(const TransportState &t, const MidiInput &midiInput)
    {
        if (!t.source.set) {
            return (true);
        }
        bool interfaceMatches =
            (t.source.interface == (uint8_t)MidiInterface::Type::MidiAll)
            || (t.source.interface == (uint8_t)midiInput.getInterfaceType());
        return (interfaceMatches && (t.source.port == midiInput.getPort()));
    }

    /* the internal clock's tempo: the host transport's while it has one */
    float clockBpm(const TransportState &t)
    {
        float bpm = hostBpm;
        return ((bpm > 0) ? bpm : t.clock.bpm);
    }

    double pulseLength(const TransportState &t)
    {
        return (60000000.0 / (24.0 * clockBpm(t)));
    }

    void sendToOutputs(TransportState &t, MidiMessage::Type type)
    {
        for (uint8_t i = 0; i < t.clock.outputCount; i++) {
            const ClockOutput &output = t.clock.outputs[i];
            MidiOutput::sendNow(static_cast<MidiInterface::Type>(output.interface),
                                output.port,
                                type,
                                0,
                                0,
                                0);
        }
    }

    /* main loop, interrupts masked: the pulses the interrupt sent so far
     * owe their callbacks before whatever comes next */
    void takeOwedPulses(TransportState &t)
    {
        uint32_t pulses = t.clock.pulsesOwed;
        t.clock.pulsesOwed = 0;
        /* a callback a pulse, but not without end if the scheduler is
         * held up for long: a quarter note's worth */
        if (pulses > 24) {
            pulses = 24;
        }
        t.clock.owed.insert(t.clock.owed.end(), pulses, 0);
    }

    /* start, stop, continue: the message now, the callback from the task */
    void changeClock(TransportState &t, MidiMessage::Type type, uint8_t callback, bool running)
    {
        __disable_irq();
        takeOwedPulses(t);
        sendToOutputs(t, type);
        t.clock.owed.push_back(callback);
        if (running) {
            t.clock.nextPulse = micros();
            t.clock.fraction = 0;
        }
        t.clock.running = running;
        __enable_irq();
    }

    void runInternalCallback(lua_State *L, const char *function)
    {
        if (!L) {
            return;
        }
        LuaStackGuard guard(L);

        luaLE_getModuleFunction(L, "transport", function);

        if (lua_isfunction(L, -1)) {
            lua_newtable(L);
            lua_pushboolean(L, 1);
            lua_setfield(L, -2, "internal");

            if (lua_pcall(L, 1, 0, 0) != 0) {
                System::logger.write(LOG_LUA,
                                     "error running function '%s': %s",
                                     function,
                                     lua_tostring(L, -1));
            }
        }
    }
} // namespace

int luaopen_transport(lua_State *L)
{
    luaL_newlib(L, transport_functions);
    return 1;
}

int transport_enable(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.enable");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 0);

    System::logger.write(LOG_INFO, "lua: transport enabled");
    t.enabled = true;
    return (0);
}

int transport_disable(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.disable");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 0);

    System::logger.write(LOG_INFO, "lua: transport disabled");
    t.enabled = false;
    return (0);
}

int transport_isEnabled(lua_State *L)
{
    TransportState &t = ctx(L).transport;
    lua_pushboolean(L, t.enabled);
    return (1);
}

uint64_t transport_micros64(bool inInterrupt)
{
    static uint32_t high = 0;
    static uint32_t last = 0;
    if (!inInterrupt) {
        __disable_irq();
    }
    const uint32_t now = micros();
    if (now < last) {
        high++;
    }
    last = now;
    const uint64_t wide = ((uint64_t)high << 32) | now;
    if (!inInterrupt) {
        __enable_irq();
    }
    return (wide);
}

void (*transportBeforeEpoch)(PresetContext &context, uint64_t atUs) = nullptr;
bool (*transportHostAnchor)(HostTransportAnchor &out) = nullptr;

bool transport_hostAnchor(const PresetContext &context, HostTransportAnchor &out)
{
    if (!transportHostAnchor || !transportHostAnchor(out) || (out.beatsPerUs <= 0)) {
        return (false);
    }
    return (fromSource(context.transport,
                       MidiInput(static_cast<MidiInterface::Type>(out.interface), out.port)));
}

namespace
{
    /* when the message being handled arrived (micros64): the MIDI
     * interrupt's reading, or the host's JACK frame for it, not when the
     * main loop got to it; at most a second back (a stale stamp is
     * ignored) */
    uint64_t arrivalMicros64(void)
    {
        uint64_t now = transport_micros64();
        if (midiInArrivalKnown) {
            const uint32_t late = (uint32_t)now - midiInArrivalMicros;
            if (late < 1000000) {
                now -= late;
            }
        }
        return (now);
    }

    /* the tempo of the clock the context follows, 0 for none known */
    float followedBpm(const PresetContext &context)
    {
        const TransportState &t = context.transport;
        if ((hostBpm > 0)
            && fromSource(t,
                          MidiInput(static_cast<MidiInterface::Type>(hostInterface),
                                    hostPort))) {
            return (hostBpm);
        }
        if (t.pulseCount >= 2) {
            const uint8_t count = t.pulseCount;
            const uint8_t newest = (t.pulseNext + measuredPulses - 1) % measuredPulses;
            const uint8_t oldest = (t.pulseNext + measuredPulses - count) % measuredPulses;
            const uint32_t span = t.pulseTimes[newest] - t.pulseTimes[oldest];
            if (span > 0) {
                return ((float)(60000000.0 * (count - 1) / (24.0 * span)));
            }
        }
        return (0);
    }

    double beatsWhileRolling(const TransportPosition &p, uint64_t us)
    {
        double fraction = 0;
        if (!p.awaitingClock && (us > p.pulseUs) && (p.pulseLengthUs > 0)) {
            fraction = (double)(us - p.pulseUs) / p.pulseLengthUs;
            if (fraction > 1) {
                fraction = 1;
            }
        }
        return (((double)p.pulses + fraction) / 24.0);
    }

    /* the follower's position: the transport messages from the context's
     * source (main loop) */
    void followPosition(PresetContext &context,
                        MidiMessage::Type type,
                        MidiInput midiInput,
                        int value)
    {
        TransportState &t = context.transport;
        TransportPosition &p = t.position;
        const bool clockMessage = (type == MidiMessage::Type::Clock)
                                  || (type == MidiMessage::Type::Start)
                                  || (type == MidiMessage::Type::Stop)
                                  || (type == MidiMessage::Type::Continue);
        if ((clockMessage && !fromSource(t, midiInput))
            || (!clockMessage && (type != MidiMessage::Type::SongPosition))) {
            return;
        }
        /* the pulse's time: when it arrived (the MIDI interrupt read it, or
         * the host's JACK frame for it), not when the main loop got to it,
         * which a long paint or a preset's load can hold back by
         * milliseconds; at most a second back (a stale stamp is ignored) */
        const uint64_t now = arrivalMicros64();
        const float bpm = followedBpm(context);
        __disable_irq();
        if (type != MidiMessage::Type::Clock) {
            /* a Clock before it in the same pass (a stall: both handled
             * together, no interrupt between) is not lost: what it made due
             * is made before the position moves */
            if (transportBeforeEpoch) {
                transportBeforeEpoch(context, now);
            }
            p.epochUs = now;
            p.epochPulseUs = p.pulseUs;
            p.epochLockedUs = ((p.locked >= 2) && !p.awaitingClock) ? p.lockedUs : p.pulseUs;
        }
        if (bpm > 0) {
            p.pulseLengthUs = 60000000.0f / (24.0f * bpm);
        }
        switch (type) {
            case MidiMessage::Type::Clock:
                if (p.rolling) {
                    /* the first Clock after Start (Continue) is the
                     * downbeat (the Song Position): it counts from there */
                    if (p.awaitingClock) {
                        p.awaitingClock = false;
                        p.locked = 0;
                    } else {
                        p.pulses++;
                    }
                    /* the lock: the pulse a pulse's length after the last
                     * one, moved a quarter of the way to where it came (a
                     * jump of more than half a pulse starts it again) */
                    const double expected = (double)p.lockedUs + p.pulseLengthUs;
                    const double error = (double)now - expected;
                    if ((p.locked == 0) || (fabs(error) > 0.5 * p.pulseLengthUs)) {
                        p.lockedUs = now;
                        p.locked = 1;
                    } else {
                        p.lockedUs = (uint64_t)llround(expected + 0.25 * error);
                        p.locked++;
                    }
                    p.pulseUs = now;
                }
                break;
            case MidiMessage::Type::Start:
                p.rolling = true;
                p.pulses = 0;
                p.pulseUs = now;
                p.awaitingClock = true;
                p.locked = 0;
                p.epoch++;
                p.epochBeats = 0;
                break;
            case MidiMessage::Type::Continue:
                p.rolling = true;
                p.pulseUs = now;
                p.awaitingClock = true;
                p.locked = 0;
                p.epoch++;
                p.epochBeats = (double)p.pulses / 24.0;
                break;
            case MidiMessage::Type::Stop:
                if (p.rolling) {
                    p.stoppedBeats = beatsWhileRolling(p, now);
                    p.stoppedUs = now;
                }
                p.rolling = false;
                p.awaitingClock = false;
                p.epoch++;
                p.epochBeats = p.stoppedBeats;
                break;
            case MidiMessage::Type::SongPosition:
                p.pulses = (int64_t)value * 6;
                p.pulseUs = now;
                p.locked = 0;
                if (!p.rolling) {
                    p.stoppedBeats = (double)p.pulses / 24.0;
                    p.stoppedUs = now;
                }
                p.epoch++;
                p.epochBeats = (double)p.pulses / 24.0;
                break;
            default:
                break;
        }
        __enable_irq();
    }
} // namespace

double transport_beatsAt(const PresetContext &context,
                         uint64_t us,
                         bool *rolling,
                         float *bpm,
                         bool inInterrupt)
{
    const TransportPosition &p = context.transport.position;
    if (!inInterrupt) {
        __disable_irq();
    }
    const bool isRolling = p.rolling;
    const float pulseLength = p.pulseLengthUs;
    double beats;
    if (isRolling) {
        beats = beatsWhileRolling(p, us);
    } else {
        const double since = (us > p.stoppedUs) ? (double)(us - p.stoppedUs) : 0.0;
        beats = p.stoppedBeats + since / (24.0 * pulseLength);
    }
    if (!inInterrupt) {
        __enable_irq();
    }
    if (rolling) {
        *rolling = isRolling;
    }
    if (bpm) {
        *bpm = (pulseLength > 0) ? 60000000.0f / (24.0f * pulseLength) : 0;
    }
    return (beats);
}

void transport_position(const PresetContext &context, TransportPosition &out, bool inInterrupt)
{
    if (!inInterrupt) {
        __disable_irq();
    }
    out = context.transport.position;
    if (!inInterrupt) {
        __enable_irq();
    }
}

/*
 * MIDI clock and transport in, for one context (the dispatcher,
 * MidiCallbacks.cpp, walks them): the pulses measured for getBpm(), and
 * transport.onX called when the script defines it - the mk2 runs them
 * without transport.enable(), which only reads back as isEnabled(). The four
 * clock messages only from the source it follows (setClockSource).
 */
void transport_onMidi(PresetContext &context,
                      MidiMessage::Type type,
                      MidiInput midiInput,
                      int value)
{
    TransportState &t = context.transport;
    lua_State *L = context.L;

    if (type == MidiMessage::Type::Clock) {
        transport_noteClock(context, midiInput);
    }
    followPosition(context, type, midiInput, value);
    if (!L) {
        return;
    }
    switch (type) {
        case MidiMessage::Type::Clock:
            if (fromSource(t, midiInput)) {
                midi_onSingleByte(L, "transport", "onClock", midiInput);
            }
            break;
        case MidiMessage::Type::Start:
            if (fromSource(t, midiInput)) {
                midi_onSingleByte(L, "transport", "onStart", midiInput);
            }
            break;
        case MidiMessage::Type::Stop:
            if (fromSource(t, midiInput)) {
                midi_onSingleByte(L, "transport", "onStop", midiInput);
            }
            break;
        case MidiMessage::Type::Continue:
            if (fromSource(t, midiInput)) {
                midi_onSingleByte(L, "transport", "onContinue", midiInput);
            }
            break;
        case MidiMessage::Type::SongSelect:
            midi_onTwoBytes(L, "transport", "onSongSelect", midiInput, value);
            break;
        case MidiMessage::Type::SongPosition:
            midi_onTwoBytes(L, "transport", "onSongPosition", midiInput, value);
            break;
        default:
            break;
    }
}

/* --- the internal clock (see the top of the file) --- */

int transport_setTempo(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.setTempo");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 1);
    lua_Number bpm = luaL_checknumber(L, 1);

    if ((bpm < 1) || (bpm > 1000)) {
        return (luaL_error(L, "tempo %f is out of range (1-1000)", (double)bpm));
    }
    __disable_irq();
    t.clock.bpm = (float)bpm;
    __enable_irq();
    return (0);
}

int transport_getTempo(lua_State *L)
{
    TransportState &t = ctx(L).transport;
    lua_pushnumber(L, clockBpm(t));
    return (1);
}

void transport_setHostClock(float bpm, uint8_t interface, uint8_t port)
{
    __disable_irq();
    hostBpm = ((bpm >= 1) && (bpm <= 1000)) ? bpm : 0;
    hostInterface = interface;
    hostPort = port;
    __enable_irq();
}

int transport_getBpm(lua_State *L)
{
    TransportState &t = ctx(L).transport;
    const uint32_t now = micros();
    uint8_t newest = (t.pulseNext + measuredPulses - 1) % measuredPulses;

    /* the host's transport, for a context that follows its input: its
     * tempo, exact, also while it is stopped */
    if ((hostBpm > 0)
        && fromSource(t,
                      MidiInput(static_cast<MidiInterface::Type>(hostInterface),
                                hostPort))) {
        lua_pushnumber(L, hostBpm);
        return (1);
    }
    if ((t.pulseCount >= measuredPulses) && ((now - t.pulseTimes[newest]) < 500000)) {
        uint32_t span = t.pulseTimes[newest] - t.pulseTimes[t.pulseNext];
        if (span > 0) {
            lua_pushnumber(L, 60000000.0 / (double)span);
            return (1);
        }
    }
    if (t.clock.armed) {
        lua_pushnumber(L, clockBpm(t));
        return (1);
    }
    lua_pushnil(L);
    return (1);
}

int transport_enableClock(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.enableClock");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 0);
    t.clock.armed = true;
    addClock(&ctx(L));
    return (0);
}

int transport_disableClock(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.disableClock");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 0);
    __disable_irq();
    t.clock.armed = false;
    t.clock.running = false;
    __enable_irq();
    return (0);
}

int transport_isClockEnabled(lua_State *L)
{
    TransportState &t = ctx(L).transport;
    lua_pushboolean(L, t.clock.armed);
    return (1);
}

int transport_startClock(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.startClock");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 0);
    if (t.clock.armed) {
        changeClock(t, MidiMessage::Type::Start, 1, true);
    }
    return (0);
}

int transport_stopClock(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.stopClock");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 0);
    if (t.clock.armed) {
        changeClock(t, MidiMessage::Type::Stop, 2, false);
    }
    return (0);
}

int transport_continueClock(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.continueClock");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 0);
    if (t.clock.armed) {
        changeClock(t, MidiMessage::Type::Continue, 3, true);
    }
    return (0);
}

int transport_setClockSource(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.setClockSource");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 2);
    int interface = luaL_checkinteger(L, 1);
    int port = luaL_optinteger(L, 2, 0);

    if ((interface < 0) || (interface > (int)MidiInterface::Type::MidiAll)) {
        return (luaL_error(L, "interface %d is out of range", interface));
    }
    t.source.set = true;
    t.source.interface = (uint8_t)interface;
    t.source.port = (uint8_t)port;
    t.pulseCount = 0;
    return (0);
}

int transport_clearClockSource(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.clearClockSource");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 0);
    t.source.set = false;
    t.pulseCount = 0;
    return (0);
}

int transport_setClockOutputs(lua_State *L)
{
    LUA_PAINT_PURITY(L, "transport.setClockOutputs");
    TransportState &t = ctx(L).transport;
    lua_settop(L, 1);
    luaL_checktype(L, 1, LUA_TTABLE);

    ClockOutput outputs[maxClockOutputs];
    uint8_t outputCount = 0;
    int count = luaL_len(L, 1);

    for (int i = 1; i <= count; i++) {
        lua_rawgeti(L, 1, i);
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "interface");
            int interface = luaL_optinteger(L, -1, (int)MidiInterface::Type::MidiUsbDev);
            lua_getfield(L, -2, "port");
            int port = luaL_optinteger(L, -1, 0);
            lua_pop(L, 2);
            if ((interface >= 0) && (interface <= (int)MidiInterface::Type::MidiAll)
                && (port >= 0) && (port <= 2) && (outputCount < maxClockOutputs)) {
                outputs[outputCount++] = { (uint8_t)interface, (uint8_t)port };
            }
        }
        lua_pop(L, 1);
    }
    __disable_irq();
    memcpy(t.clock.outputs, outputs, sizeof(outputs));
    t.clock.outputCount = outputCount;
    __enable_irq();
    return (0);
}

void transport_run(lua_State *L)
{
    if (!L) {
        return;
    }
    TransportState &t = ctx(L).transport;

    /* the callbacks owed by start/stop/continue and the pulses, in order */
    __disable_irq();
    takeOwedPulses(t);
    __enable_irq();

    if (!t.clock.owed.empty()) {
        std::vector<uint8_t> owed;
        owed.swap(t.clock.owed);
        for (uint8_t what : owed) {
            runInternalCallback(L,
                                (what == 0)   ? "onClock"
                                : (what == 1) ? "onStart"
                                : (what == 2) ? "onStop"
                                              : "onContinue");
        }
    }
}

static void tickClock(TransportState &t)
{
    if (!t.clock.armed || !t.clock.running) {
        return;
    }

    const uint32_t now = micros();
    uint8_t pulses = 0;

    while ((int32_t)(now - t.clock.nextPulse) >= 0) {
        sendToOutputs(t, MidiMessage::Type::Clock);
        t.clock.pulsesOwed = t.clock.pulsesOwed + 1;

        t.clock.fraction += pulseLength(t);
        uint32_t whole = (uint32_t)t.clock.fraction;
        t.clock.fraction -= whole;
        t.clock.nextPulse += whole;

        /* A late tick catches up, as a follower counts pulses, not time;
         * a stall longer than a quarter note starts again from now. */
        if (++pulses >= 24) {
            t.clock.nextPulse = now + (uint32_t)pulseLength(t);
            t.clock.fraction = 0;
            break;
        }
    }
}

void transport_tick(void)
{
    /* the interrupt: every context whose clock is armed */
    for (uint8_t i = 0; i < clockCount; i++) {
        /* its pulses are its context's (MidiOwner.h) */
        MidiOwnerScope owner(contextTag(*clocks[i]));
        tickClock(clocks[i]->transport);
    }
}

void transport_reset(PresetContext &context)
{
    MidiOwnerScope owner(contextTag(context));
    TransportState &t = context.transport;

    removeClock(&context);
    __disable_irq();
    /* a running internal clock is stopped as stopClock() stops it (its
     * followers would run on, or hang waiting for the next pulse); only
     * the callback is not run, the preset is going */
    if (t.clock.armed && t.clock.running) {
        sendToOutputs(t, MidiMessage::Type::Stop);
    }
    t.clock.armed = false;
    t.clock.running = false;
    t.clock.paused = false;
    t.clock.bpm = 120.0f;
    t.clock.outputCount = 0;
    t.clock.pulsesOwed = 0;
    __enable_irq();
    t.clock.owed.clear();
    t.source.set = false;
    t.pulseCount = 0;
    const uint64_t now = transport_micros64();
    __disable_irq();
    t.position = TransportPosition();
    t.position.stoppedUs = now;
    __enable_irq();
}

void transport_suspend(PresetContext &context)
{
    MidiOwnerScope owner(contextTag(context));
    TransportState &t = context.transport;

    removeClock(&context);
    __disable_irq();
    /* its followers are stopped (they would hang waiting for the next
     * pulse); no callback runs - the script is not running */
    t.clock.paused = t.clock.armed && t.clock.running;
    if (t.clock.paused) {
        sendToOutputs(t, MidiMessage::Type::Stop);
    }
    t.clock.running = false;
    t.clock.pulsesOwed = 0;
    __enable_irq();
    t.clock.owed.clear();
    t.pulseCount = 0;
}

void transport_resume(PresetContext &context)
{
    MidiOwnerScope owner(contextTag(context));
    TransportState &t = context.transport;

    if (!t.clock.armed) {
        return;
    }
    __disable_irq();
    if (t.clock.paused) {
        sendToOutputs(t, MidiMessage::Type::Continue);
        t.clock.running = true;
        t.clock.nextPulse = micros();
        t.clock.fraction = 0;
        t.clock.paused = false;
    }
    __enable_irq();
    addClock(&context);
}

void transport_noteClock(PresetContext &context, MidiInput midiInput)
{
    TransportState &t = context.transport;

    if (!fromSource(t, midiInput)) {
        return;
    }
    /* when it arrived: the tempo from the clock's own spacing */
    t.pulseTimes[t.pulseNext] = (uint32_t)arrivalMicros64();
    t.pulseNext = (t.pulseNext + 1) % measuredPulses;
    if (t.pulseCount < measuredPulses) {
        t.pulseCount++;
    }
}
