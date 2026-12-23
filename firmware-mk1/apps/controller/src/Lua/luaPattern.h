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
 * @file luaPattern.h
 *
 * @brief Note patterns played by the modulation engine (an extension of
 *        this firmware; docs/patterns.md in the host build).
 *
 * modulation.pattern{...}: up to 64 steps of notes (note, velocity, gate,
 * probability, ratchet, micro timing, tie) played from the engine's
 * interrupt, phase-locked to the transport the preset follows, without Lua
 * per step; modulation.euclid, random and arp make step data. Every note
 * on gets its note off: at its gate's end, and at once when the pattern
 * stops, is muted or removed, the transport stops, the context ends or is
 * suspended, or All Notes Off arrives on its channel.
 */

#pragma once

#include "luaIntegration.h"
#include "MidiInterface.h"
#include "MidiMessage.h"

#include <stddef.h>
#include <stdint.h>

struct PresetContext;

/** The pattern functions into the modulation module's table (at the top of
 *  the stack), and the Pattern metatable. */
void pattern_register(lua_State *L);
/** From the engine's interrupt (modulation_tick, every 250 us): the steps
 *  coming up made into notes, the notes due sent. */
void pattern_tick(uint64_t now);
/** From the transport follower (main loop, interrupts masked:
 *  transportBeforeEpoch, luaTransport.h), before a Start, Continue, Stop or
 *  Song Position that arrived at @p atUs moves @p context's position: its
 *  patterns' steps due before it made (the last Clock's step plays,
 *  whether or not the interrupt ran since). */
void pattern_beforeEpoch(PresetContext &context, uint64_t atUs);
/** The main loop's part (modulation_run): the onStep callbacks. */
void pattern_run(void);
/** A context's patterns end, their notes off (its state is about to
 *  close). */
void pattern_reset(PresetContext &context);
/** A MIDI message that reached @p context: All Notes Off, All Sound Off and
 *  the mode messages (CC 120, 123-127) end its patterns' notes on that
 *  channel. */
void pattern_onMidi(PresetContext &context,
                    uint8_t channel,
                    MidiMessage::Type type,
                    uint8_t data1,
                    uint8_t data2);
/** The note @p id ended on @p context's input (the host's, docs/note-ids-plan.md
 *  N2): its patterns and steps made from it carry no parent from now on
 *  ("during the parent's life"). */
void pattern_parentEnded(PresetContext &context, uint32_t id);
/** modulation.stopAll(): every pattern of the context removed; how many. */
int pattern_removeAll(lua_State *L);
/** The figures, into the table at the top of the stack (modulation.stats:
 *  the context's and everyone's). */
void pattern_stats(lua_State *L);
/** modulation.stats(true): the most late a note went, from 0 again. */
void pattern_resetLate(void);
/** The patterns' figures as JSON members (no braces) for anton_stats. */
size_t pattern_describe(char *buffer, size_t size);

/*
 * The host's timed output (ANTON_HOST; nullptr on the unit): whether a
 * context's MIDI out takes messages stamped with a time ahead (the
 * library's JACK client places them at their frame), and the send. With it
 * the engine sends notes up to its lookahead early, stamped, so a stall of
 * the firmware thread (another preset's load) does not move them; without
 * it they are sent when due, from the interrupt. On the host's transport
 * (luaTransport.h transport_hostAnchor) a pattern's note also carries its
 * beat and the transport's generation it was made in (gen 0, beats -1:
 * none): the host places it where the transport reaches that beat
 * (host/bsp/hosttransport.h hostTransportPlace).
 */
extern bool (*patternTimedOutput)(uint8_t tag);
/* The timed output's period (us; 0 none): a message stamped T goes out at
 * its frame when sent before T + one period, and a MIDI message that
 * arrived in a JACK cycle reached the firmware stamped two periods after
 * the frame a message stamped then goes out at (the input is handed over a
 * period late, the output goes a period after its stamp). The engine's
 * patterns on MIDI clock make their steps that much earlier than the
 * pulses' arrivals predict, so they land on the clock's frames. */
extern uint32_t (*patternOutputPeriodUs)(uint8_t tag);
extern bool (*patternSendAt)(uint8_t tag,
                             MidiInterface::Type interface,
                             uint8_t port,
                             const uint8_t *bytes,
                             uint8_t length,
                             uint64_t micros64,
                             double beats,
                             uint32_t gen);
/* The host's note ids (docs/mpe-plan.md A2, A6; nullptr on the unit): a new
 * id for a note a pattern plays, and an expression for that note (kind 1
 * pitch in semitones, 2 pressure, 3 timbre 0..1; micros64 its time,
 * stamped, 0 now) */
extern uint32_t (*patternNewNoteId)(void);
extern bool (*patternSendExpression)(uint8_t tag,
                                     uint32_t id,
                                     uint8_t kind,
                                     float value,
                                     uint64_t micros64);
