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
 * @file luaMidi.h
 *
 * @brief An implementation of E1 Lua MIDI library. 
 */

#pragma once

#include "MidiInterface.h"
#include "MidiMessage.h"
#include "helpers.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

#define LUA_MAX_SYSEX_SIZE 60 // must be a multiply of 3
#define LUA_NR_OF_MIDI_INTERFACES 4 // includes MidiAll
#define LUA_NR_OF_MIDI_PORTS 3
#define LUA_MIDI_INTERFACE_MIDI_ALL 3

/*
 * midiMessage format
 *
 midiMessage = {
    channel = 16,
    type = "cc",
    data1 = 10,
    data2 = 20
  }
*/

/*
 * midiInput format
 *
 midiInput = {
    interface = "USB dev",
    port = 0
  }
*/

int luaopen_midi(lua_State *L);

int midi_sendMessage(lua_State *L);
int midi_sendControlChange(lua_State *L);
int midi_sendNoteOn(lua_State *L);
int midi_sendNoteOff(lua_State *L);
int midi_sendClock(lua_State *L);
int midi_sendStart(lua_State *L);
int midi_sendStop(lua_State *L);
int midi_sendContinue(lua_State *L);
int midi_sendTuneRequest(lua_State *L);
int midi_sendProgramChange(lua_State *L);
int midi_sendPitchBend(lua_State *L);
int midi_sendAfterTouchPoly(lua_State *L);
int midi_sendAfterTouchChannel(lua_State *L);
int midi_sendActiveSensing(lua_State *L);
int midi_sendSystemReset(lua_State *L);
int midi_sendSongSelect(lua_State *L);
int midi_sendSongPosition(lua_State *L);
int midi_sendSysEx(lua_State *L);
int midi_sendNrpn(lua_State *L);
int midi_sendRpn(lua_State *L);
int midi_sendControlChange14Bit(lua_State *L);
int midi_flush(lua_State *L);
void midi_onSingleByte(lua_State *L,
                       const char *module,
                       const char *function,
                       MidiInput midiInput);
void midi_onTwoBytes(lua_State *L,
                     const char *module,
                     const char *function,
                     MidiInput midiInput,
                     int data1);
void midi_onTwoBytesWithChannel(lua_State *L,
                                const char *module,
                                const char *function,
                                MidiInput midiInput,
                                uint8_t channel,
                                int data1);
void midi_onThreeBytesWithChannel(lua_State *L,
                                  const char *module,
                                  const char *function,
                                  MidiInput midiInput,
                                  uint8_t channel,
                                  uint8_t data1,
                                  uint8_t data2,
                                  uint32_t id = 0);
/* midi.onNoteExpression(id, kind, value), an Anton extension (the host's
 * input: docs/mpe-plan.md A3) */
void midi_onNoteExpression(lua_State *L, uint32_t id, const char *kind, float value);
void midi_onPitchBend(lua_State *L,
                      const char *module,
                      const char *function,
                      MidiInput midiInput,
                      uint8_t channel,
                      int data1);
void midi_onMidiSysex(lua_State *L,
                      MidiInput &midiInput,
                      SysexBlock &sysexBlock);

int midi_at(lua_State *L);
int midi_getPending(lua_State *L);
#ifdef ANTON_HOST
/* Anton extensions (LUA-API.md): the host's port map */
int midi_portName(lua_State *L);
int midi_portRoute(lua_State *L);
/* note ids and per-note expression (API 22) */
int midi_sendExpression(lua_State *L);
int midi_parent(lua_State *L);
/* the router's thru for the context (API 25) */
int midi_thru(lua_State *L);
/* "pitch" ("bend"), "pressure", "timbre": 1, 2, 3; 0 none */
uint8_t midi_expressionKind(const char *name);
/* (API 27) a follow option at index (true, false, a kind, a list of kinds)
 * as MidiNoteMeta::follow's bits (raises with who's name); and back */
uint8_t midi_followMask(lua_State *L, int index, const char *who);
void midi_pushFollow(lua_State *L, uint8_t mask);
#endif
/** Sends the held messages that are due (millis()), from the timer
 *  interrupt (SystemTasks::timerMidiClock). */
void midi_sendDue(uint32_t now);
/** Nothing held, for the next preset (its state is about to close). */
struct PresetContext;
void midi_resetPending(PresetContext &context);
/* note-offs for the notes the context's script left sounding (its end) */
void midi_releaseSounding(PresetContext &context);
/* the held messages' figures as JSON members (no braces) for anton_stats */
size_t midi_describeHeld(char *buffer, size_t size);

/*
 * The host's output ahead (ANTON_HOST; nullptr on the unit, whose ports
 * keep the output timer): docs/native-timing-plan.md T1, T2.
 *   midiAheadHorizonUs(tag): how far ahead of its time a message of the
 *     context with tag goes to the host, stamped (0: not at all, the
 *     output timer sends it when due);
 *   midiAheadSend: one message (1-3 bytes) stamped with its time (micros64,
 *     transport_micros64's clock), its target's key (1-256: a modulation's
 *     parameter or expression target, 257-512 a per-note modulation's
 *     voice; 0 midi.at's) and the revision it was made in; false
 *     when the interface and port have no such output;
 *   midiAheadRevise(key, from): what was sent ahead for key from that time
 *     on is void (the host drops it before it is placed); the new revision;
 *   midiAheadRevision(key): the revision now.
 */
extern uint32_t (*midiAheadHorizonUs)(uint8_t tag);
extern bool (*midiAheadSend)(uint8_t tag,
                             MidiInterface::Type interface,
                             uint8_t port,
                             const uint8_t *bytes,
                             uint8_t length,
                             uint64_t micros64,
                             uint16_t key,
                             uint32_t rev);
extern uint32_t (*midiAheadRevise)(uint16_t key, uint64_t fromMicros64);
extern uint32_t (*midiAheadRevision)(uint16_t key);
/* a channel or system message as bytes (the status from type and the
 * channel, 1-16): its length, 0 for none (SysEx, an unknown type) */
uint8_t midi_messageBytes(MidiMessage::Type type,
                          uint8_t channel,
                          uint8_t data1,
                          uint8_t data2,
                          uint8_t *out);

static const luaL_Reg midi_functions[] = {
    { "sendMessage", midi_sendMessage },
    { "sendControlChange", midi_sendControlChange },
    { "sendNoteOn", midi_sendNoteOn },
    { "sendNoteOff", midi_sendNoteOff },
    { "sendClock", midi_sendClock },
    { "sendStart", midi_sendStart },
    { "sendStop", midi_sendStop },
    { "sendContinue", midi_sendContinue },
    { "sendTuneRequest", midi_sendTuneRequest },
    { "sendProgramChange", midi_sendProgramChange },
    { "sendPitchBend", midi_sendPitchBend },
    { "sendAfterTouchPoly", midi_sendAfterTouchPoly },
    { "sendAfterTouchChannel", midi_sendAfterTouchChannel },
    { "sendActiveSensing", midi_sendActiveSensing },
    { "sendSystemReset", midi_sendSystemReset },
    { "sendSongSelect", midi_sendSongSelect },
    { "sendSongPosition", midi_sendSongPosition },
    { "sendSysex", midi_sendSysEx },
    { "sendNrpn", midi_sendNrpn },
    { "sendRpn", midi_sendRpn },
    { "sendControlChange14Bit", midi_sendControlChange14Bit },
    /* The name the released documentation gives it. Both are kept: presets
     * written against either one have to load. */
    { "sendControlChange14", midi_sendControlChange14Bit },
    { "flush", midi_flush },
    /* the mk2's: sends held until a time (luaMidi.cpp) */
    { "at", midi_at },
    { "getPending", midi_getPending },
#ifdef ANTON_HOST
    /* Anton's: what the host made of the unit's outputs (luaMidi.cpp) */
    { "portName", midi_portName },
    { "portRoute", midi_portRoute },
    /* Anton's: note ids and per-note expression (luaMidi.cpp) */
    { "sendExpression", midi_sendExpression },
    { "parent", midi_parent },
    /* Anton's: the router's thru for this context (luaMidi.cpp) */
    { "thru", midi_thru },
#endif
    { NULL, NULL }
};

#define checkInterface(interface)                                              \
    if ((interface < 0) || (interface > (LUA_NR_OF_MIDI_INTERFACES - 1))) {    \
        return (luaL_error(L, "interface %d is out of range", interface));     \
    }

#define checkPort(port)                                                        \
    if ((port < 0) || (port > (LUA_NR_OF_MIDI_PORTS - 1))) {                   \
        return (luaL_error(L, "port %d is out of range", port));               \
    }

#define checkChannel(channel)                                                  \
    if ((channel < 1) || (channel > 16)) {                                     \
        return (luaL_error(L, "channel %d is out of range", channel));         \
    }

#define check7bit(number, var)                                                 \
    if ((number < 0) || (number > 127)) {                                      \
        return (                                                               \
            luaL_error(L, "%s is out of 7bit range: value=%d", var, number));  \
    }

#define check14bit(number, var)                                                \
    if ((number < 0) || (number > 16383)) {                                    \
        return (                                                               \
            luaL_error(L, "%s is out of 14bit range: value=%d", var, number)); \
    }

#define checkPitchBend(number, var)                                            \
    if ((number < -8191) || (number > 8192)) {                                 \
        return (luaL_error(                                                    \
            L, "%s is out of pitchBend range: value=%d", var, number));        \
    }

/**
 * @brief Reads the optional leading interface argument.
 *
 * Every send function takes either (port, ...) or (interface, port, ...), and
 * which one it was given is decided by how many arguments arrived:
 * @p numMandatory is how many always follow the interface, so one more than
 * that means an interface came first.
 *
 * The count has to come from the caller because it differs per function -
 * midi.sendClock() has one, midi.sendControlChange() has four. It used to be
 * hardwired to five here, which is right for the four-argument messages and
 * wrong for every other one: midi.sendClock(PORT_1) read the port as an
 * interface, and midi.sendNrpn(PORT_1, 1, 100, 200) read its own port argument
 * back as resetRpn.
 *
 * @p nextIndex is left holding an absolute stack index - 1 or 2 - so that a
 * function reading an argument that was not given asks for an index past the
 * top, which luaL_optinteger() answers with the default. Walking backwards
 * from the top, as this used to, made that index 0 or 1 instead: never absent,
 * and sometimes an earlier argument read a second time.
 *
 * A trailing flag is what tells the one ambiguous case apart. Only the two
 * functions with optional flags can meet it, and only when the flag is given
 * as a boolean - which is what the argument's name asks for, and what
 * luaLE_optBoolean() now accepts.
 */
int getInterface(lua_State *L, int *nextIndex, int numMandatory);
