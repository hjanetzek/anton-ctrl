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

#include <string.h>
#include <vector>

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
    struct ClockOutput {
        uint8_t interface;
        uint8_t port;
    };

    /* What the interrupt reads (armed, running, bpm, nextPulse, fraction,
     * outputs) is changed on the main loop with interrupts masked. */
    constexpr uint8_t maxOutputs = 8;

    struct InternalClock {
        volatile bool armed = false;
        volatile bool running = false;
        float bpm = 120.0f;
        uint32_t nextPulse = 0; /* micros() */
        double fraction = 0;    /* of a microsecond, carried */
        ClockOutput outputs[maxOutputs];
        uint8_t outputCount = 0;
        /* onClock() callbacks the interrupt owes, since the last hand-over */
        volatile uint32_t pulsesOwed = 0;
        /* main loop: callbacks in order: 0 clock, 1 start, 2 stop, 3 continue */
        std::vector<uint8_t> owed;
    };
    InternalClock internalClock;

    struct ClockSource {
        bool set = false;
        uint8_t interface = 3;
        uint8_t port = 0;
    };
    ClockSource source;

    /* the last 25 incoming pulses, for getBpm() */
    constexpr uint8_t measured = 25;
    uint32_t pulseTimes[measured];
    uint8_t pulseCount = 0;
    uint8_t pulseNext = 0;

    bool fromSource(const MidiInput &midiInput)
    {
        if (!source.set) {
            return (true);
        }
        bool interfaceMatches =
            (source.interface == (uint8_t)MidiInterface::Type::MidiAll)
            || (source.interface == (uint8_t)midiInput.getInterfaceType());
        return (interfaceMatches && (source.port == midiInput.getPort()));
    }

    double pulseLength(void)
    {
        return (60000000.0 / (24.0 * internalClock.bpm));
    }

    void sendToOutputs(MidiMessage::Type type)
    {
        for (uint8_t i = 0; i < internalClock.outputCount; i++) {
            const ClockOutput &output = internalClock.outputs[i];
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
    void takeOwedPulses(void)
    {
        uint32_t pulses = internalClock.pulsesOwed;
        internalClock.pulsesOwed = 0;
        /* a callback a pulse, but not without end if the scheduler is
         * held up for long: a quarter note's worth */
        if (pulses > 24) {
            pulses = 24;
        }
        internalClock.owed.insert(internalClock.owed.end(), pulses, 0);
    }

    /* start, stop, continue: the message now, the callback from the task */
    void changeClock(MidiMessage::Type type, uint8_t callback, bool running)
    {
        __disable_irq();
        takeOwedPulses();
        sendToOutputs(type);
        internalClock.owed.push_back(callback);
        if (running) {
            internalClock.nextPulse = micros();
            internalClock.fraction = 0;
        }
        internalClock.running = running;
        __enable_irq();
    }

    void runInternalCallback(lua_State *L, const char *function)
    {
        if (!L || (MidiInputCallback::onMidiClockCallback == nullptr)) {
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
    lua_settop(L, 0);

    System::logger.write(LOG_INFO, "lua: transport enabled");

    MidiInputCallback::onMidiClockCallback = &transport_onMidiClock;
    MidiInputCallback::onMidiStartCallback = &transport_onMidiStart;
    MidiInputCallback::onMidiStopCallback = &transport_onMidiStop;
    MidiInputCallback::onMidiContinueCallback = &transport_onMidiContinue;
    MidiInputCallback::onMidiSongSelectCallback = &transport_onMidiSongSelect;
    MidiInputCallback::onMidiSongPositionCallback =
        &transport_onMidiSongPosition;

    return (0);
}

int transport_disable(lua_State *L)
{
    lua_settop(L, 0);

    System::logger.write(LOG_INFO, "lua: transport disabled");

    MidiInputCallback::onMidiClockCallback = nullptr;
    MidiInputCallback::onMidiStartCallback = nullptr;
    MidiInputCallback::onMidiStopCallback = nullptr;
    MidiInputCallback::onMidiContinueCallback = nullptr;
    MidiInputCallback::onMidiSongSelectCallback = nullptr;
    MidiInputCallback::onMidiSongPositionCallback = nullptr;

    return (0);
}

int transport_isEnabled(lua_State *L)
{
    lua_pushboolean(
        L, (MidiInputCallback::onMidiClockCallback == nullptr) ? false : true);
    return (1);
}

void transport_onMidiClock(MidiInput midiInput)
{
    /* the foreground's (one context for now) */
    lua_State *L = foregroundLua();

    if (L && fromSource(midiInput)) {
        midi_onSingleByte(L, "transport", "onClock", midiInput);
    }
}

void transport_onMidiStart(MidiInput midiInput)
{
    /* the foreground's (one context for now) */
    lua_State *L = foregroundLua();

    if (L && fromSource(midiInput)) {
        midi_onSingleByte(L, "transport", "onStart", midiInput);
    }
}

void transport_onMidiStop(MidiInput midiInput)
{
    /* the foreground's (one context for now) */
    lua_State *L = foregroundLua();

    if (L && fromSource(midiInput)) {
        midi_onSingleByte(L, "transport", "onStop", midiInput);
    }
}

void transport_onMidiContinue(MidiInput midiInput)
{
    /* the foreground's (one context for now) */
    lua_State *L = foregroundLua();

    if (L && fromSource(midiInput)) {
        midi_onSingleByte(L, "transport", "onContinue", midiInput);
    }
}

void transport_onMidiSongSelect(MidiInput midiInput, uint8_t songNumber)
{
    lua_State *L = foregroundLua();

    if (!L) {
        return;
    }
    midi_onTwoBytes(L, "transport", "onSongSelect", midiInput, songNumber);
}

void transport_onMidiSongPosition(MidiInput midiInput, int position)
{
    lua_State *L = foregroundLua();

    if (!L) {
        return;
    }
    midi_onTwoBytes(L, "transport", "onSongPosition", midiInput, position);
}

/* --- the internal clock (see the top of the file) --- */

int transport_setTempo(lua_State *L)
{
    lua_settop(L, 1);
    lua_Number bpm = luaL_checknumber(L, 1);

    if ((bpm < 1) || (bpm > 1000)) {
        return (luaL_error(L, "tempo %f is out of range (1-1000)", (double)bpm));
    }
    __disable_irq();
    internalClock.bpm = (float)bpm;
    __enable_irq();
    return (0);
}

int transport_getTempo(lua_State *L)
{
    lua_pushnumber(L, internalClock.bpm);
    return (1);
}

int transport_getBpm(lua_State *L)
{
    const uint32_t now = micros();
    uint8_t newest = (pulseNext + measured - 1) % measured;

    if ((pulseCount >= measured) && ((now - pulseTimes[newest]) < 500000)) {
        uint32_t span = pulseTimes[newest] - pulseTimes[pulseNext];
        if (span > 0) {
            lua_pushnumber(L, 60000000.0 / (double)span);
            return (1);
        }
    }
    if (internalClock.armed) {
        lua_pushnumber(L, internalClock.bpm);
        return (1);
    }
    lua_pushnil(L);
    return (1);
}

int transport_enableClock(lua_State *L)
{
    lua_settop(L, 0);
    internalClock.armed = true;
    return (0);
}

int transport_disableClock(lua_State *L)
{
    lua_settop(L, 0);
    __disable_irq();
    internalClock.armed = false;
    internalClock.running = false;
    __enable_irq();
    return (0);
}

int transport_isClockEnabled(lua_State *L)
{
    lua_pushboolean(L, internalClock.armed);
    return (1);
}

int transport_startClock(lua_State *L)
{
    lua_settop(L, 0);
    if (internalClock.armed) {
        changeClock(MidiMessage::Type::Start, 1, true);
    }
    return (0);
}

int transport_stopClock(lua_State *L)
{
    lua_settop(L, 0);
    if (internalClock.armed) {
        changeClock(MidiMessage::Type::Stop, 2, false);
    }
    return (0);
}

int transport_continueClock(lua_State *L)
{
    lua_settop(L, 0);
    if (internalClock.armed) {
        changeClock(MidiMessage::Type::Continue, 3, true);
    }
    return (0);
}

int transport_setClockSource(lua_State *L)
{
    lua_settop(L, 2);
    int interface = luaL_checkinteger(L, 1);
    int port = luaL_optinteger(L, 2, 0);

    if ((interface < 0) || (interface > (int)MidiInterface::Type::MidiAll)) {
        return (luaL_error(L, "interface %d is out of range", interface));
    }
    source.set = true;
    source.interface = (uint8_t)interface;
    source.port = (uint8_t)port;
    pulseCount = 0;
    return (0);
}

int transport_clearClockSource(lua_State *L)
{
    lua_settop(L, 0);
    source.set = false;
    pulseCount = 0;
    return (0);
}

int transport_setClockOutputs(lua_State *L)
{
    lua_settop(L, 1);
    luaL_checktype(L, 1, LUA_TTABLE);

    ClockOutput outputs[maxOutputs];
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
                && (port >= 0) && (port <= 2) && (outputCount < maxOutputs)) {
                outputs[outputCount++] = { (uint8_t)interface, (uint8_t)port };
            }
        }
        lua_pop(L, 1);
    }
    __disable_irq();
    memcpy(internalClock.outputs, outputs, sizeof(outputs));
    internalClock.outputCount = outputCount;
    __enable_irq();
    return (0);
}

void transport_run(lua_State *L)
{
    /* the callbacks owed by start/stop/continue and the pulses, in order */
    __disable_irq();
    takeOwedPulses();
    __enable_irq();

    if (!internalClock.owed.empty()) {
        std::vector<uint8_t> owed;
        owed.swap(internalClock.owed);
        for (uint8_t what : owed) {
            runInternalCallback(L,
                                (what == 0)   ? "onClock"
                                : (what == 1) ? "onStart"
                                : (what == 2) ? "onStop"
                                              : "onContinue");
        }
    }
}

void transport_tick(void)
{
    /* the interrupt */
    if (!internalClock.armed || !internalClock.running) {
        return;
    }

    const uint32_t now = micros();
    uint8_t pulses = 0;

    while ((int32_t)(now - internalClock.nextPulse) >= 0) {
        sendToOutputs(MidiMessage::Type::Clock);
        internalClock.pulsesOwed = internalClock.pulsesOwed + 1;

        internalClock.fraction += pulseLength();
        uint32_t whole = (uint32_t)internalClock.fraction;
        internalClock.fraction -= whole;
        internalClock.nextPulse += whole;

        /* A late tick catches up, as a follower counts pulses, not time;
         * a stall longer than a quarter note starts again from now. */
        if (++pulses >= 24) {
            internalClock.nextPulse = now + (uint32_t)pulseLength();
            internalClock.fraction = 0;
            break;
        }
    }
}

void transport_reset(void)
{
    __disable_irq();
    /* a running internal clock is stopped as stopClock() stops it (its
     * followers would run on, or hang waiting for the next pulse); only
     * the callback is not run, the preset is going */
    if (internalClock.armed && internalClock.running) {
        sendToOutputs(MidiMessage::Type::Stop);
    }
    internalClock.armed = false;
    internalClock.running = false;
    internalClock.bpm = 120.0f;
    internalClock.outputCount = 0;
    internalClock.pulsesOwed = 0;
    __enable_irq();
    internalClock.owed.clear();
    source.set = false;
    pulseCount = 0;
}

void transport_noteClock(MidiInput midiInput)
{
    if (!fromSource(midiInput)) {
        return;
    }
    pulseTimes[pulseNext] = micros();
    pulseNext = (pulseNext + 1) % measured;
    if (pulseCount < measured) {
        pulseCount++;
    }
}
