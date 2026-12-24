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
 * @file luaModulation.h
 *
 * @brief The modulation engine (an extension of this firmware: the units'
 *        firmware has no such module; docs/modulation.md in the host
 *        build).
 *
 * LFOs, envelopes and step sequences computed natively at a fixed rate,
 * 1 kHz, from the MIDI clock's timer interrupt: Lua sets them up and
 * changes their parameters, the engine computes every sample - from the
 * time, never by adding up per tick - and drives their targets: a data
 * pipe (the host's lanes), a preset parameter (its MIDI out, rate-limited
 * and sent only on change) or, at a low rate, a Lua function.
 *
 *   local lfo = modulation.lfo{ shape = "sine", rate = 2, depth = 0.5,
 *                               target = { pipe = "cutoff" } }
 *   lfo:set{ rate = 4 }
 *   lfo:stop()
 *   modulation.envelope{ attack = 0.01, decay = 0.3, target = { control = 3 } }:trigger()
 *   modulation.steps{ values = { 0, 0.5, 1, 0.25 }, sync = "1/16", target = { pipe = "seq" } }
 *
 * Every modulation belongs to the preset context that made it and ends
 * with it (a reload, a switch, an unload, a state restore). Not part of
 * the state: a preset's script makes its modulations again at its load.
 */

#pragma once

#include "luaIntegration.h"
#include "MidiMessage.h"

#include <stddef.h>
#include <stdint.h>

int luaopen_modulation(lua_State *L);

struct PresetContext;

/** The samples: from the timer interrupt (runMidiClockHook, every 250 us;
 *  a sample on each millisecond of the grid). No Lua, no display, no
 *  allocation. */
void modulation_tick(void);
/** The main loop's part (Controller::runScheduled, every millisecond):
 *  the parameters' stored values refreshed, the pipes' samples to the
 *  firmware's own subscribers, the Lua functions called. */
void modulation_run(void);
/** A context's modulations end (its state is about to close). */
void modulation_reset(PresetContext &context);
/** A MIDI message that reached @p context: the note-triggered envelopes. */
void modulation_onMidi(PresetContext &context,
                       uint8_t channel,
                       MidiMessage::Type type,
                       uint8_t data1,
                       uint8_t data2);
/** The host's (API 26): a note on (velocity 1-127) or off (0) with its
 *  id reaching the output, sent by the context with @p tag (0: the
 *  firmware's own, the router's thru), channel 0-15, own: an id Anton gave
 *  at the send (not an input's the thru kept), at @p micros64
 *  (transport_micros64's clock; 0: now): the per-note modulations' voices
 *  and the expression targets' notes. */
void modulation_noteOut(uint8_t tag, uint32_t id, uint8_t channel, uint8_t key, uint8_t velocity,
                        bool own, uint64_t micros64);
/** The host's: All Notes Off or All Sound Off out on channel 0-15. */
void modulation_channelOut(uint8_t tag, uint8_t channel, uint64_t micros64);
/** The engine's figures as a JSON object (anton_stats "modulation"). */
size_t modulation_describe(char *buffer, size_t size);
