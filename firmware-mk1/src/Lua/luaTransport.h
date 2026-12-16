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
 * @file luaTransport.h
 *
 * @brief Implements a Lua API for MIDI transport functions
 */

#pragma once

#include "luaIntegrationBase.h"
#include "MidiInterface.h"
#include "MidiMessage.h"

int luaopen_transport(lua_State *L);

int transport_enable(lua_State *L);
int transport_disable(lua_State *L);
int transport_isEnabled(lua_State *L);

/* The mk2's clock master (luaTransport.cpp, "the internal clock"). */
int transport_setTempo(lua_State *L);
int transport_getTempo(lua_State *L);
int transport_getBpm(lua_State *L);
int transport_enableClock(lua_State *L);
int transport_disableClock(lua_State *L);
int transport_isClockEnabled(lua_State *L);
int transport_startClock(lua_State *L);
int transport_stopClock(lua_State *L);
int transport_continueClock(lua_State *L);
int transport_setClockSource(lua_State *L);
int transport_clearClockSource(lua_State *L);
int transport_setClockOutputs(lua_State *L);

static const luaL_Reg transport_functions[] = {
    { "enable", transport_enable },
    { "disable", transport_disable },
    { "isEnabled", transport_isEnabled },
    { "setTempo", transport_setTempo },
    { "getTempo", transport_getTempo },
    { "getBpm", transport_getBpm },
    { "enableClock", transport_enableClock },
    { "disableClock", transport_disableClock },
    { "isClockEnabled", transport_isClockEnabled },
    { "startClock", transport_startClock },
    { "stopClock", transport_stopClock },
    { "continueClock", transport_continueClock },
    { "setClockSource", transport_setClockSource },
    { "clearClockSource", transport_clearClockSource },
    { "setClockOutputs", transport_setClockOutputs },
    { NULL, NULL }
};

/** The callbacks the internal clock owes, every millisecond
 *  (Controller::runScheduled). */
void transport_run(lua_State *L);
/** The internal clock's pulses, from the timer interrupt
 *  (SystemTasks::timerMidiClock). */
void transport_tick(void);
/** Back to no clock, for the next preset. */
struct PresetContext;
void transport_reset(PresetContext &context);
/** Every MIDI clock that arrives, for getBpm() (TaskReadMidi). */
/* a context suspended: a running internal clock stopped (Stop to its
 * outputs, no callback) and taken out of the interrupt's table; resumed:
 * Continue and running again */
void transport_suspend(PresetContext &context);
void transport_resume(PresetContext &context);
void transport_noteClock(PresetContext &context, MidiInput midiInput);
/* The host's transport (ANTON_HOST: JACK transport, the host build's
 * --transport jack): its tempo, and where the clock it feeds arrives
 * (interface, port). getTempo() and the internal clock follow the host's
 * tempo while there is one; getBpm() answers it for a context that follows
 * that input. bpm 0: none (the firmware's own behaviour). Main loop. */
void transport_setHostClock(float bpm, uint8_t interface, uint8_t port);
/* MIDI clock and transport in, for one context */
void transport_onMidi(PresetContext &context, MidiMessage::Type type, MidiInput midiInput, int value);
/* micros() widened to 64 bits (wraps after 71 minutes otherwise); call it
 * at least once every 71 minutes (the modulation engine does, every
 * millisecond). Interrupts masked inside, unless @p inInterrupt (the
 * interrupt itself, which the main loop cannot preempt). */
uint64_t transport_micros64(bool inInterrupt = false);
/* Where the context's transport is at @p us (micros64), in beats (quarter
 * notes): while it rolls, the clocks counted since Start (or the Song
 * Position) plus the time since the last one at the clock's tempo, at most
 * one pulse on (a clock that stops holds it there); while stopped, where it
 * stopped plus the time since at the last tempo. @p rolling and @p bpm
 * (optional) say which and at what tempo. Interrupt-safe (reads what the
 * main loop writes with interrupts masked). */
double transport_beatsAt(const PresetContext &context,
                         uint64_t us,
                         bool *rolling,
                         float *bpm,
                         bool inInterrupt = false);
/* Called by the follower (main loop, interrupts masked) before a Start,
 * Continue, Stop or Song Position changes the context's position, with the
 * message's arrival (micros64): what was due before it under the old
 * position is made first, whether or not the interrupt ran since the last
 * Clock (the modulation engine's patterns: luaPattern.cpp
 * pattern_beforeEpoch). nullptr: none. */
extern void (*transportBeforeEpoch)(PresetContext &context, uint64_t atUs);
/* The host's transport as a position at a time (ANTON_HOST, S2: the JACK
 * transport the library's sources or the standalone's --transport jack
 * follow, an LV2 host's time:Position later; host/bsp/hosttransport.h):
 * where it is at atUs (micros64; a message stamped with that time goes out
 * at that position), in beats (quarter notes from the engine's beat 0: the
 * bar the last Start came at, as the follower's MIDI clock counts), its
 * tempo, whether it rolls; gen changes at every start, stop and
 * relocation, genBeats is where that put it and genUs when. The clock it
 * feeds arrives on interface/port: the contexts following that input
 * follow it. The modulation engine's patterns take their step times from
 * it instead of the clock pulses, ahead of the pulses. */
struct HostTransportAnchor {
    bool rolling = false;
    uint64_t atUs = 0;
    double beats = 0;
    double beatsPerUs = 0;
    uint32_t gen = 0;
    double genBeats = 0;
    uint64_t genUs = 0;
    uint8_t interface = 0;
    uint8_t port = 0;
};
/* the host's (nullptr: none, the unit): false while there is none */
extern bool (*transportHostAnchor)(HostTransportAnchor &out);
/* the anchor, when @p context follows the host's transport (its clock
 * source takes the input the host's clock arrives on); any thread */
bool transport_hostAnchor(const PresetContext &context, HostTransportAnchor &out);
/* A copy of the context's transport position (TransportPosition,
 * luaTransportState.h), taken whole: interrupts masked unless
 * @p inInterrupt. */
struct TransportPosition;
void transport_position(const PresetContext &context,
                        TransportPosition &out,
                        bool inInterrupt = false);
