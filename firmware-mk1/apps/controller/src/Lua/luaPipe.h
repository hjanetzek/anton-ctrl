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
 * @file luaPipe.h
 *
 * @brief Data pipes: the mk2's pipe module.
 *
 * Undocumented on the mk2; the semantics are inferred from the presets that
 * use it (Send LFO sends, Euclidean 1.2 subscribes), see
 * docs/mk2-lua-gaps.md in the host build:
 *
 *   handle = pipe.acquire(name)          a pipe of the running preset, named
 *   pipe.send(handle, value)             one sample (a number) down it
 *   pipe.release(handle)
 *   pipe.subscribe(bank, slot, name, function (value, time) ... end)
 *   pipe.unsubscribe(bank, slot, name)   bank 1-6, slot 1-12: the preset
 *                                        slot of the sender
 *   pipe.isAvailable()                   true
 *
 * A pipe is addressed by its sender's preset slot and its name. A sample
 * goes to the subscriptions of the running preset that match (its own
 * pipes included) and, on the host build, out to the host (other instances
 * running a pinned preset, a watcher on the control port). Samples are
 * queued per subscription (64, the oldest dropped when full) and the
 * subscribed functions run from the 1 ms scheduler task, never inside the
 * send nor inside a paint.
 */

#pragma once

#include "luaIntegration.h"

int luaopen_pipe(lua_State *L);


#include <functional>

/** A listener in the firmware itself (a performance's dataPipe reference):
 *  called at once with every sample the preset in BANK/SLOT (1-based, as
 *  pipe.subscribe) sends on NAME, from the sender's pipe.send. Removed by
 *  its owner. */
void pipe_listen(uint8_t bank,
                 uint8_t slot,
                 const char *name,
                 const void *owner,
                 std::function<void(float)> listener);
void pipe_unlisten(const void *owner);

/* --- a sender in the firmware itself (the modulation engine's pipe
 * targets, luaModulation.cpp) --- */

/** A pipe of @p context named @p name, as pipe.acquire makes it (the same
 *  pipe for a name already acquired): its index in the table, and its
 *  handle in @p handle; -1 when all 16 of the context's are in use. Main
 *  loop. */
int16_t pipe_acquireFor(PresetContext &context, const char *name, lua_Integer *handle);
/** The range a pipe's sender declares for its samples (the modulation
 *  engine: its output's range), so the host's lanes report it from the
 *  start rather than what they have seen. */
enum class PipeRange : uint8_t { none, unipolar /* 0..1 */, bipolar /* -1..1 */ };
/** Declares that pipe's range (none: back to what is seen); false when the
 *  pipe is no longer the one acquired. Main loop. */
bool pipe_declareRange(PresetContext &context, int16_t index, lua_Integer handle,
                       PipeRange range);
/** Whether the context's slot has a host's own outputs (anton.lv2's: a
 *  host-I/O port), which a modulation's {output = N} targets feed. Main
 *  loop. */
bool pipe_outputsAvailable(PresetContext &context);
/** Declares a name for people on that pipe (an output target's name: the
 *  host's lanes list it as the lane's label; "" none). Main loop. */
bool pipe_declareLabel(PresetContext &context, int16_t index, lua_Integer handle,
                       const char *label);
/** One sample on that pipe to the firmware's own listeners: the
 *  subscribed functions' queues (they run from pipe_run) and the
 *  performances' dataPipe references. false when the pipe is no longer
 *  the one acquired (released, the handle reused). Main loop. */
bool pipe_sampleLocal(PresetContext &context, int16_t index, lua_Integer handle, float value,
                      uint32_t timeUs);
/** One sample on that pipe out to the host (ANTON_HOST: hostPipeOut, the
 *  library's lane table, the control port's watchers); nothing on the unit.
 *  Safe from the timer interrupt: no allocation, no Lua. */
bool pipe_sampleOut(PresetContext &context, int16_t index, lua_Integer handle, float value,
                    uint32_t timeUs);
/** One record of that pipe's timestamped lane to the host (ANTON_HOST:
 *  hostPipeRecord, the library's lane ring; nothing on the unit): a sample
 *  at timeUs (the modulation engine's, made ahead of its time or at it),
 *  or with @p marker a revision marker (the lane changes from timeUs on,
 *  value unused). The latest-value table is pipe_sampleOut's. Safe from
 *  the timer interrupt: no allocation, no Lua. */
bool pipe_recordOut(PresetContext &context, int16_t index, lua_Integer handle, float value,
                    uint32_t timeUs, bool marker);

/** Runs the subscribed functions for what has been queued (scheduler task). */
void pipe_run(void);

/** Drops the pipes and subscriptions of a state about to close. */
struct PresetContext;
void pipe_reset(PresetContext &context);

/** A sample from outside the firmware (the host: another instance, a tool),
 *  as if a preset in that slot had sent it. timeUs is on micros(). Not sent
 *  out again. Safe to call from anywhere on the firmware thread: it only
 *  queues. */
void pipe_fromOutside(uint8_t bank,
                      uint8_t slot,
                      const char *name,
                      float value,
                      uint32_t timeUs);

/** What there is, as text (the host's "pipe list"): one line each. */
size_t pipe_describe(char *buffer, size_t size);
/** Every pipe a preset in memory (any context, not only the one on screen)
 *  has acquired, a line each: "lane BANK SLOT NAME sent N [label L]
 *  [declared R]" (NAME and L with %XX for a space, a control character or
 *  %; L pipe_declareLabel's; R 0..1 or -1..1, pipe_declareRange); the
 *  host's "lanes list". */
size_t pipe_describeAll(char *buffer, size_t size);
