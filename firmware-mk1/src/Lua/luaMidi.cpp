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

#include "luaMidi.h"

#include <string.h>
#include <vector>
#include "MidiOutput.h"
#include "System.h"
#include "luaExtensionBase.h"
#include "luaContext.h"
#include <map>
#include <set>
#include "luaPaint.h"
#include "luaTransport.h"
#include "MidiOwner.h"
#include <math.h>
#include <stdio.h>

/*
 * midi.at(time), the mk2's (documented): every message the script sends
 * after it is held until time, on the schedule.now() clock (milliseconds,
 * a fraction rounded); midi.at() or a time not in the future sends at once
 * again. More than ten seconds ahead is an error. SysEx is never held. At
 * most 256 messages are held; more are sent at once.
 *
 * Each send function of the module is registered behind heldSend(), which
 * calls it with MidiOutput::hold set when a time is given: the function
 * checks its arguments as ever, and the messages it would send are kept,
 * as bytes, instead. midi_sendDue() sends them when their time comes, from
 * a timer interrupt (SystemTasks::timerMidiClock), so a repaint does not
 * hold them back, and no Lua runs there.
 *
 * With the host's timed output (ANTON_HOST, midiAheadHorizonUs: a JACK
 * client or a host-I/O port; docs/native-timing-plan.md T1) a held message
 * keeps its time in us, and the same interrupt hands it to the host once
 * its time is within the horizon (the output's period and 2 ms), stamped:
 * the host places it at its time's frame, whatever the firmware thread does
 * meanwhile. Until then it is held as on the mk2 (a preset's end drops it,
 * its note-offs go); handed over, it is the host's (a preset's end sends
 * the note-offs for its notes after the last of them). The unit's ports,
 * and a host output without a time (ALSA), keep the timer.
 */
#ifdef ANTON_HOST
/* note ids and per-note expression (host/bsp/hostmidi.cpp; docs/mpe-plan.md
 * A2, A3) */
uint32_t hostNoteIdOut(void);
bool hostNoteExpression(uint8_t tag, uint32_t id, uint8_t kind, float value, uint64_t micros64);
#endif

namespace
{
    /* whose send is being held now (heldSend sets it) */
    PresetContext *holdOwner = nullptr;

    struct HeldMessage {
        uint32_t due;
        uint64_t dueUs;
        MidiInterface::Type interface;
        uint8_t port;
        MidiMessage::Type type;
        uint8_t channel;
        uint8_t data1;
        uint8_t data2;
        /* the context that sent it: its end drops its held messages only */
        PresetContext *owner;
        /* the note it is for (the host's: MidiOwner.h midiSendNote), and an
         * expression instead of a message (exprKind not 0: midi.sendExpression
         * held) */
        MidiNoteMeta note;
        uint8_t exprKind;
        float exprValue;
    };
    /* In time order; the same time in the order they were sent. Added to on
     * the main loop with interrupts masked, taken from on the interrupt. */
    constexpr size_t maxHeld = 256;
    HeldMessage held[maxHeld];
    volatile size_t heldCount = 0;

    /* the latest time a context's messages were handed to the host's timed
     * output for (by its tag): its end's note-offs go after it */
    constexpr size_t maxTags = 73;
    uint64_t lastAheadUs[maxTags] = {};
    /* the figures: handed ahead, of them after their time (late), sent by
     * the timer */
    volatile uint64_t heldAhead = 0;
    volatile uint64_t heldAheadLate = 0;
    volatile uint64_t heldByTimer = 0;

    /*
     * The notes each context's script left sounding, a key per interface,
     * port, channel and note: a note-on adds, a note-off (or a note-on at
     * velocity 0) takes away. At the context's end the rest get a note-off
     * (midi_releaseSounding): a note whose end was scheduled with
     * schedule.after(), dropped with the context, does not hang.
     */
    std::map<PresetContext *, std::set<uint32_t>> sounding;

    uint32_t noteKey(MidiInterface::Type interface, uint8_t port, uint8_t channel, uint8_t note)
    {
        return (((uint32_t)interface << 24) | ((uint32_t)port << 16) | ((uint32_t)channel << 8)
                | note);
    }

    void track(PresetContext *owner,
               MidiInterface::Type interface,
               uint8_t port,
               MidiMessage::Type type,
               uint8_t channel,
               uint8_t data1,
               uint8_t data2)
    {
        if (!owner) {
            return;
        }
        if ((type == MidiMessage::Type::NoteOn) && (data2 > 0)) {
            sounding[owner].insert(noteKey(interface, port, channel, data1));
        } else if ((type == MidiMessage::Type::NoteOff)
                   || (type == MidiMessage::Type::NoteOn)) {
            auto it = sounding.find(owner);
            if (it != sounding.end()) {
                it->second.erase(noteKey(interface, port, channel, data1));
            }
        }
    }

    bool holdMessage(MidiInterface::Type interface,
                     uint8_t port,
                     MidiMessage::Type type,
                     uint8_t channel,
                     uint8_t data1,
                     uint8_t data2)
    {
        bool taken = false;

        /* every send of a script passes here (heldSend): its notes noted */
        track(holdOwner, interface, port, type, channel, data1, data2);

        if (!holdOwner || !holdOwner->midiHolding
            || ((int32_t)(holdOwner->midiHoldUntil - millis()) <= 0)) {
            return (false);
        }

        __disable_irq();
        if (heldCount < maxHeld) {
            size_t at = heldCount;
            while ((at > 0) && (held[at - 1].dueUs > holdOwner->midiHoldUntilUs)) {
                held[at] = held[at - 1];
                at--;
            }
            held[at] = { holdOwner->midiHoldUntil, holdOwner->midiHoldUntilUs, interface, port,
                         type, channel, data1, data2, holdOwner, midiSendNote, 0, 0 };
            heldCount = heldCount + 1;
            taken = true;
        }
        __enable_irq();
        return (taken);
    }

    /* midi.sendExpression under midi.at: held as a message is (true), or
     * not (false: send it now) */
    bool holdExpression(uint32_t id, uint8_t kind, float value)
    {
        bool taken = false;
        if (!holdOwner || !holdOwner->midiHolding
            || ((int32_t)(holdOwner->midiHoldUntil - millis()) <= 0)) {
            return (false);
        }
        __disable_irq();
        if (heldCount < maxHeld) {
            size_t at = heldCount;
            while ((at > 0) && (held[at - 1].dueUs > holdOwner->midiHoldUntilUs)) {
                held[at] = held[at - 1];
                at--;
            }
            held[at] = { holdOwner->midiHoldUntil,
                         holdOwner->midiHoldUntilUs,
                         MidiInterface::Type::MidiAll,
                         0,
                         MidiMessage::Type::InvalidType,
                         0,
                         0,
                         0,
                         holdOwner,
                         { id, 0, 0 },
                         kind,
                         value };
            heldCount = heldCount + 1;
            taken = true;
        }
        __enable_irq();
        return (taken);
    }

    int heldSend(lua_State *L)
    {
        lua_CFunction send = lua_tocfunction(L, lua_upvalueindex(1));

        /* Every send goes through the hook (its notes are tracked; held when
         * midi.at is in force). Called protected, so that an error in the arguments does not
         * leave the hold set: it is raised again once it is cleared. */
        int count = lua_gettop(L);
        lua_pushcfunction(L, send);
        lua_insert(L, 1);
        MidiOutput::hold = &holdMessage;
        holdOwner = &ctx(L);
        int status = lua_pcall(L, count, LUA_MULTRET, 0);
        MidiOutput::hold = nullptr;
        holdOwner = nullptr;

        if (status != LUA_OK) {
            return (lua_error(L));
        }
        return (lua_gettop(L));
    }

    /* to the host's timed output, stamped at @p atUs: on every interface
     * the message names (false: none takes it) */
    bool sendAhead(uint8_t tag,
                   MidiInterface::Type interface,
                   uint8_t port,
                   MidiMessage::Type type,
                   uint8_t channel,
                   uint8_t data1,
                   uint8_t data2,
                   uint64_t atUs)
    {
        uint8_t bytes[3];
        const uint8_t length = midi_messageBytes(type, channel, data1, data2, bytes);
        if (!midiAheadSend || (length == 0)) {
            return (false);
        }
        bool sent = false;
        if (interface == MidiInterface::Type::MidiAll) {
            for (const auto &each : MidiInterface::allInterfaceTypes) {
                sent = midiAheadSend(tag, each, port, bytes, length, atUs, 0, 0) || sent;
            }
        } else {
            sent = midiAheadSend(tag, interface, port, bytes, length, atUs, 0, 0);
        }
        return (sent);
    }

    uint32_t horizonOf(uint8_t tag)
    {
        return (midiAheadHorizonUs ? midiAheadHorizonUs(tag) : 0);
    }

    /* a note-off of a context's end: after the last message it handed to
     * the host (a note on in the host's ring, not placed yet, gets its off
     * after it), else at once. True when it went (or the DIN line took it) */
    bool sendEndOff(PresetContext &context,
                    MidiInterface::Type interface,
                    uint8_t port,
                    MidiMessage::Type type,
                    uint8_t channel,
                    uint8_t data1,
                    uint8_t data2)
    {
        const uint8_t tag = contextTag(context);
        if ((tag < maxTags) && (lastAheadUs[tag] != 0) && (horizonOf(tag) > 0)) {
            const uint64_t now = transport_micros64();
            if ((lastAheadUs[tag] >= now)
                && sendAhead(tag, interface, port, type, channel, data1, data2, lastAheadUs[tag])) {
                return (true);
            }
        }
        return (MidiOutput::sendNow(interface, port, type, channel, data1, data2));
    }
} // namespace

uint8_t midi_messageBytes(MidiMessage::Type type,
                          uint8_t channel,
                          uint8_t data1,
                          uint8_t data2,
                          uint8_t *out)
{
    const uint8_t status = (uint8_t)type;
    if ((status >= 0x80) && (status < 0xF0)) {
        out[0] = (uint8_t)(status | ((channel - 1) & 0x0F));
        out[1] = (uint8_t)(data1 & 0x7F);
        out[2] = (uint8_t)(data2 & 0x7F);
        return (((status == 0xC0) || (status == 0xD0)) ? 2 : 3);
    }
    switch (status) {
        case 0xF1:
        case 0xF3:
            out[0] = status;
            out[1] = (uint8_t)(data1 & 0x7F);
            return (2);
        case 0xF2:
            out[0] = status;
            out[1] = (uint8_t)(data1 & 0x7F);
            out[2] = (uint8_t)(data2 & 0x7F);
            return (3);
        case 0xF6:
        case 0xF8:
        case 0xFA:
        case 0xFB:
        case 0xFC:
        case 0xFE:
        case 0xFF:
            out[0] = status;
            return (1);
        default:
            return (0);
    }
}

uint32_t (*midiAheadHorizonUs)(uint8_t tag) = nullptr;
bool (*midiAheadSend)(uint8_t tag,
                      MidiInterface::Type interface,
                      uint8_t port,
                      const uint8_t *bytes,
                      uint8_t length,
                      uint64_t micros64,
                      uint16_t key,
                      uint32_t rev) = nullptr;
uint32_t (*midiAheadRevise)(uint16_t key, uint64_t fromMicros64) = nullptr;
uint32_t (*midiAheadRevision)(uint16_t key) = nullptr;

int luaopen_midi(lua_State *L)
{
    luaL_newlib(L, midi_functions);

    for (const luaL_Reg *function = midi_functions; function->name; function++) {
        if (!strcmp(function->name, "sendSysex") || !strcmp(function->name, "flush")
            || !strcmp(function->name, "at") || !strcmp(function->name, "getPending")
            || !strcmp(function->name, "portName") || !strcmp(function->name, "portRoute")
            || !strcmp(function->name, "parent") || !strcmp(function->name, "thru")) {
            continue;
        }
        lua_pushcfunction(L, function->func);
        lua_pushcclosure(L, heldSend, 1);
        lua_setfield(L, -2, function->name);
    }
    return 1;
}

#ifdef ANTON_HOST
/*
 * midi.portName(interface, port), midi.portRoute(interface, port): Anton's
 * (LUA-API.md "Anton extensions"). The host says per preset what each of
 * the unit's outputs is (libanton's anton_source_ports,
 * host/bsp/hostports.cpp): its label, and where its MIDI goes. portName:
 * the host's label, else the unit's name ("MIDI IO 1", "USB DEV 2",
 * "USB HOST 1", "CTRL"); portRoute: "chain" (into the chain's MIDI),
 * "port" (an output of its own the host connects where it wants) or nil
 * (dropped). nil for both where there is no output (ALL_INTERFACES, CTRL
 * but on USB_DEV). Nothing changes: no paint purity check.
 */
const char *hostPortLabel(int tag, int index, bool output);
int hostPortRoute(int tag, int index);
int hostPortIndex(int interface, int port);
const char *hostPortUnitName(int index);

namespace
{
    int portIndexArg(lua_State *L)
    {
        lua_Integer interface = luaL_checkinteger(L, 1);
        lua_Integer port = luaL_checkinteger(L, 2);
        if ((interface < 0) || (interface > 3) || (port < 0) || (port > 2)) {
            return (-1);
        }
        return (hostPortIndex((int)interface, (int)port));
    }
} // namespace

int midi_portName(lua_State *L)
{
    int index = portIndexArg(L);
    if (index < 0) {
        lua_pushnil(L);
        return (1);
    }
    const char *label = hostPortLabel(contextTag(ctx(L)), index, true);
    lua_pushstring(L, label ? label : hostPortUnitName(index));
    return (1);
}

int midi_portRoute(lua_State *L)
{
    int index = portIndexArg(L);
    if (index < 0) {
        lua_pushnil(L);
        return (1);
    }
    switch (hostPortRoute(contextTag(ctx(L)), index)) {
        case 1:
            lua_pushstring(L, "chain");
            break;
        case 2:
            lua_pushstring(L, "port");
            break;
        default:
            lua_pushnil(L);
            break;
    }
    return (1);
}

/*
 * Note ids and per-note expression, Anton's (LUA-API.md "Anton
 * extensions", docs/mpe-plan.md A3): midi.sendExpression(id, kind, value)
 * for a note the script sent (its id from midi.sendNoteOn): kind "pitch"
 * (semitones off its key, -96..96), "pressure" or "timbre" (0..1); held by
 * midi.at as a message is. True when the note sounds (or is on its way),
 * false when not. midi.parent(id [, {replay = true}]): the notes sent after
 * it are made from note id (a received one's, or a sent one's) until
 * midi.parent(); replay: they take its modulation from its start (an echo)
 * rather than its present (an arpeggio's step); follow (API 27): the
 * parent's expressions (true, or a list of kinds) passed on to them live by
 * the host's audio thread, amount the part of them (0-1).
 */
uint8_t midi_expressionKind(const char *name)
{
    if (!strcmp(name, "pitch") || !strcmp(name, "bend")) {
        return (1);
    }
    if (!strcmp(name, "pressure")) {
        return (2);
    }
    if (!strcmp(name, "timbre")) {
        return (3);
    }
    return (0);
}

int midi_sendExpression(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendExpression");
    const lua_Integer id = luaL_checkinteger(L, 1);
    const char *name = luaL_checkstring(L, 2);
    lua_Number value = luaL_checknumber(L, 3);
    const uint8_t kind = midi_expressionKind(name);
    if (kind == 0) {
        return (luaL_error(L, "midi.sendExpression: kind is \"pitch\", \"pressure\" or \"timbre\", not \"%s\"", name));
    }
    if ((id <= 0) || (id > 0x7FFFFFFF)) {
        return (luaL_error(L, "midi.sendExpression: %d is not a note's id", (int)id));
    }
    if (kind == 1) {
        value = (value < -96) ? -96 : (value > 96) ? 96 : value;
    } else {
        value = (value < 0) ? 0 : (value > 1) ? 1 : value;
    }
    PresetContext &context = ctx(L);
    bool sent = true;
    if (!holdExpression((uint32_t)id, kind, (float)value)) {
        sent = hostNoteExpression(contextTag(context), (uint32_t)id, kind, (float)value, 0);
    }
    lua_pushboolean(L, sent);
    return (1);
}

/* a follow option (API 27): true (pitch, pressure and timbre), false
 * (none), or a list of "pitch", "pressure", "timbre": the bits 1 << kind
 * (MidiOwner.h MidiNoteMeta::follow); raises on anything else */
uint8_t midi_followMask(lua_State *L, int index, const char *who)
{
    index = lua_absindex(L, index);
    if (lua_isboolean(L, index)) {
        return (lua_toboolean(L, index) ? 0x0E : 0);
    }
    if (lua_type(L, index) == LUA_TSTRING) {
        const uint8_t kind = midi_expressionKind(lua_tostring(L, index));
        if (kind == 0) {
            luaL_error(L, "%s: follow is true, false or a list of \"pitch\", \"pressure\", \"timbre\"", who);
        }
        return ((uint8_t)(1u << kind));
    }
    if (!lua_istable(L, index)) {
        luaL_error(L, "%s: follow is true, false or a list of \"pitch\", \"pressure\", \"timbre\"", who);
    }
    uint8_t mask = 0;
    const lua_Integer n = (lua_Integer)lua_rawlen(L, index);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, index, i);
        const uint8_t kind = (lua_type(L, -1) == LUA_TSTRING) ? midi_expressionKind(lua_tostring(L, -1)) : 0;
        lua_pop(L, 1);
        if (kind == 0) {
            luaL_error(L, "%s: follow is true, false or a list of \"pitch\", \"pressure\", \"timbre\"", who);
        }
        mask |= (uint8_t)(1u << kind);
    }
    return (mask);
}

/* the follow option's kinds as a list (none: false) */
void midi_pushFollow(lua_State *L, uint8_t mask)
{
    if (mask == 0) {
        lua_pushboolean(L, 0);
        return;
    }
    static const char *const names[4] = { nullptr, "pitch", "pressure", "timbre" };
    lua_createtable(L, 3, 0);
    int n = 0;
    for (uint8_t kind = 1; kind <= 3; kind++) {
        if (mask & (1u << kind)) {
            lua_pushstring(L, names[kind]);
            lua_rawseti(L, -2, ++n);
        }
    }
}

int midi_parent(lua_State *L)
{
    PresetContext &context = ctx(L);
    if (lua_isnoneornil(L, 1)) {
        context.midiParent = 0;
        context.midiParentFlags = 0;
        context.midiParentFollow = 0;
        context.midiParentAmount = 1.0f;
        return (0);
    }
    const lua_Integer id = luaL_checkinteger(L, 1);
    if ((id < 0) || (id > 0x7FFFFFFF)) {
        return (luaL_error(L, "midi.parent: %d is not a note's id", (int)id));
    }
    bool replay = false;
    uint8_t follow = 0;
    float amount = 1.0f;
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_getfield(L, 2, "replay");
        replay = lua_toboolean(L, -1);
        lua_pop(L, 1);
        /* (API 27) the parent's expressions passed on to its children
         * live, by the host's audio thread: not for a replay (an echo
         * takes the parent's modulation from its start, not as it is) */
        lua_getfield(L, 2, "follow");
        if (!lua_isnil(L, -1)) {
            follow = midi_followMask(L, -1, "midi.parent");
        }
        lua_pop(L, 1);
        lua_getfield(L, 2, "amount");
        if (!lua_isnil(L, -1)) {
            const lua_Number a = luaL_checknumber(L, -1);
            if (!(a >= 0 && a <= 1)) {
                return (luaL_error(L, "midi.parent: amount %f is out of range (0-1)", (double)a));
            }
            amount = (float)a;
        }
        lua_pop(L, 1);
        if (replay && (follow != 0)) {
            return (luaL_error(L, "midi.parent: a replay does not follow (follow or replay)"));
        }
    }
    context.midiParent = (uint32_t)id;
    /* (host/bsp/hostnotes.h hostNoteFlagReplay) */
    context.midiParentFlags = (id != 0 && replay) ? 0x20 : 0;
    context.midiParentFollow = (id != 0) ? follow : 0;
    context.midiParentAmount = amount;
    return (0);
}

/*
 * midi.thru([on]) (Anton's, API 25; LUA-API.md "Anton extensions"): the
 * router's thru (the unit's MIDI router: USB DEV, MIDI IO and USB HOST
 * forwarding their input to each other as the unit's settings say) for the
 * MIDI meant for this context. false: none of its channel messages are
 * forwarded (notes, poly pressure, control and program changes, pitch
 * bend, channel pressure: a preset that plays the notes itself, from what
 * comes in, sends what it wants); system messages (the clock, Start,
 * Stop, Song Position) and SysEx still are. true (the default) as the unit.
 * Answers what it was; without an argument only that. Back to true when
 * the preset's script ends.
 */
int midi_thru(lua_State *L)
{
    PresetContext &context = ctx(L);
    const bool was = context.midiThru;
    if (!lua_isnoneornil(L, 1)) {
        luaL_checktype(L, 1, LUA_TBOOLEAN);
        context.midiThru = lua_toboolean(L, 1);
    }
    lua_pushboolean(L, was);
    return (1);
}
#endif

int midi_at(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.at");
    lua_settop(L, 1);

    PresetContext &context = ctx(L);

    if (lua_isnil(L, 1)) {
        context.midiHolding = false;
        return (0);
    }

    lua_Number time = luaL_checknumber(L, 1);
    uint32_t due = (uint32_t)(int64_t)(time + 0.5f);
    int32_t ahead = (int32_t)(due - millis());

    if (ahead > 10000) {
        return (luaL_error(L, "midi.at: %d ms ahead, more than ten seconds", (int)ahead));
    }
    context.midiHolding = (ahead > 0);
    context.midiHoldUntil = due;
    /* in us on transport_micros64's clock, the fraction kept: schedule.now()
     * is millis(), the us clock's thousandths (the 32-bit ms wrapped) */
    const uint64_t nowUs = transport_micros64();
    const uint32_t nowMs = (uint32_t)(nowUs / 1000);
    double aheadMs = (double)time - (double)nowMs;
    if (aheadMs < -2147483648.0) {
        aheadMs += 4294967296.0;
    } else if (aheadMs >= 2147483648.0) {
        aheadMs -= 4294967296.0;
    }
    const int64_t at = (int64_t)(nowUs - (nowUs % 1000)) + (int64_t)llround(aheadMs * 1000.0);
    context.midiHoldUntilUs = (at > 0) ? (uint64_t)at : 0;
    return (0);
}

int midi_getPending(lua_State *L)
{
    /* the script's own, not another preset's */
    PresetContext *context = &ctx(L);
    lua_Integer count = 0;

    __disable_irq();
    for (size_t i = 0; i < heldCount; i++) {
        count += (held[i].owner == context) ? 1 : 0;
    }
    __enable_irq();
    lua_pushinteger(L, count);
    return (1);
}

void midi_sendDue(uint32_t now)
{
    /* the interrupt: nothing preempts this, so no masking */
    if (heldCount == 0) {
        return;
    }
    /* the horizon per tag, asked once a call (0xFFFFFFFF: not yet) */
    uint32_t horizons[maxTags];
    bool asked[maxTags] = {};
    const bool ahead = (midiAheadHorizonUs != nullptr) && (midiAheadSend != nullptr);
    const uint64_t nowUs = ahead ? transport_micros64(true) : 0;
    /* no horizon is longer (hostSetMidiHorizon's cap) */
    constexpr uint64_t maxHorizonUs = 100000;
    size_t kept = 0;
    bool blocked = false;
    size_t i = 0;

    for (; i < heldCount; i++) {
        const HeldMessage &message = held[i];
        const bool due = (int32_t)(now - message.due) >= 0;
        if (!due && (!ahead || (message.dueUs > nowUs + maxHorizonUs))) {
            /* (in time order: nothing after it either) */
            break;
        }
        const uint8_t tag = message.owner ? contextTag(*message.owner) : 0;
        bool gone = false;
        /* the note it is for (the host's ids) */
        MidiSendNoteScope note(message.note.id, message.note.parent, message.note.flags,
                               message.note.follow, message.note.amount);
#ifdef ANTON_HOST
        if (message.exprKind != 0) {
            /* a held midi.sendExpression: stamped within the horizon, else
             * when due */
            uint32_t horizon = 0;
            if (ahead && (tag < maxTags)) {
                if (!asked[tag]) {
                    horizons[tag] = midiAheadHorizonUs(tag);
                    asked[tag] = true;
                }
                horizon = horizons[tag];
            }
            if ((horizon > 0) && (message.dueUs <= nowUs + horizon)) {
                hostNoteExpression(tag, message.note.id, message.exprKind, message.exprValue,
                                   message.dueUs);
                gone = true;
            } else if (due) {
                hostNoteExpression(tag, message.note.id, message.exprKind, message.exprValue, 0);
                gone = true;
            }
            if (!gone) {
                if (kept != i) {
                    held[kept] = message;
                }
                kept++;
            }
            continue;
        }
#endif
        if (ahead && (tag < maxTags)) {
            if (!asked[tag]) {
                horizons[tag] = midiAheadHorizonUs(tag);
                asked[tag] = true;
            }
            if ((horizons[tag] > 0) && (message.dueUs <= nowUs + horizons[tag])
                && sendAhead(tag,
                             message.interface,
                             message.port,
                             message.type,
                             message.channel,
                             message.data1,
                             message.data2,
                             message.dueUs)) {
                gone = true;
                heldAhead = heldAhead + 1;
                if (message.dueUs < nowUs) {
                    heldAheadLate = heldAheadLate + 1;
                }
                if (message.dueUs > lastAheadUs[tag]) {
                    lastAheadUs[tag] = message.dueUs;
                }
            }
        }
        if (!gone && due && !blocked) {
            /* an interrupt: for the context that held it (MidiOwner.h) */
            MidiOwnerScope owner(tag);
            if (MidiOutput::sendNow(message.interface,
                                    message.port,
                                    message.type,
                                    message.channel,
                                    message.data1,
                                    message.data2)) {
                gone = true;
                heldByTimer = heldByTimer + 1;
            } else {
                /* the DIN line is full: the rest at the next tick, in order */
                blocked = true;
            }
        }
        if (!gone) {
            if (kept != i) {
                held[kept] = message;
            }
            kept++;
        }
    }
    if (kept != i) {
        for (size_t j = i; j < heldCount; j++) {
            held[kept++] = held[j];
        }
        heldCount = kept;
    }
}

size_t midi_describeHeld(char *buffer, size_t size)
{
    const int n = snprintf(buffer,
                           size,
                           "\"held\":%u,\"ahead\":%llu,\"aheadLate\":%llu,\"byTimer\":%llu",
                           (unsigned)heldCount,
                           (unsigned long long)heldAhead,
                           (unsigned long long)heldAheadLate,
                           (unsigned long long)heldByTimer);
    return ((n < 0) ? 0 : ((size_t)n < size ? (size_t)n : size - 1));
}

/*
 * The preset's end (a switch, a reload of its script, a refused load): what
 * midi.at holds is dropped, except the note-offs - a note-off, or a note-on
 * with velocity 0 - which go out at once, in order, on their ports. A
 * sequencer schedules its gate ends this way (Euclidean); dropped, the
 * synth was left holding the notes that were sounding.
 */
void midi_releaseSounding(PresetContext &context)
{
    MidiOwnerScope owner(contextTag(context));
    auto it = sounding.find(&context);

    if (it == sounding.end()) {
        return;
    }
    const std::set<uint32_t> notes = it->second;
    sounding.erase(it);

    for (uint32_t key : notes) {
        const auto interface = (MidiInterface::Type)((key >> 24) & 0xFF);
        const uint8_t port = (key >> 16) & 0xFF;
        const uint8_t channel = (key >> 8) & 0xFF;
        const uint8_t note = key & 0xFF;

        for (uint8_t attempt = 0; attempt < 50; attempt++) {
            if (sendEndOff(context, interface, port, MidiMessage::Type::NoteOff, channel, note, 0)) {
                break;
            }
            delay(1);
        }
    }
}

void midi_resetPending(PresetContext &context)
{
    MidiOwnerScope owner(contextTag(context));
    /* the context's note-offs out of the queue, its other messages dropped,
     * everyone else's kept in order */
    static HeldMessage offs[maxHeld];
    size_t offCount = 0;
    size_t kept = 0;

    __disable_irq();
    for (size_t i = 0; i < heldCount; i++) {
        const HeldMessage &message = held[i];

        if (message.owner != &context) {
            held[kept++] = message;
            continue;
        }

        const bool noteOff =
            (message.exprKind == 0)
            && ((message.type == MidiMessage::Type::NoteOff)
                || ((message.type == MidiMessage::Type::NoteOn) && (message.data2 == 0)));
        if (noteOff) {
            offs[offCount++] = message;
        }
    }
    heldCount = kept;
    __enable_irq();
    context.midiHolding = false;

    /* Sent on the main loop, outside the mask. A full DIN line is waited
     * for, a little. */
    for (size_t i = 0; i < offCount; i++) {
        const HeldMessage &message = offs[i];
        MidiSendNoteScope note(message.note.id, message.note.parent, message.note.flags,
                               message.note.follow, message.note.amount);
        for (uint8_t attempt = 0; attempt < 50; attempt++) {
            if (sendEndOff(context,
                           message.interface,
                           message.port,
                           message.type,
                           message.channel,
                           message.data1,
                           message.data2)) {
                break;
            }
            delay(1);
        }
    }
}

/**
 * sends a MidiMessage out
 * @params a midiMessage table
 */
int midi_sendMessage(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendMessage");
    MidiInterface::Type interface =
        static_cast<MidiInterface::Type>(LUA_MIDI_INTERFACE_MIDI_ALL);

    int portIndex = 1;
    int tableIndex = 2;

    if (lua_gettop(L) == 3) { // if number of parameters is 3
        interface = static_cast<MidiInterface::Type>(luaL_checkinteger(L, 1));
        portIndex = 2;
        tableIndex = 3;
    }

    int port = luaL_checkinteger(L, portIndex);

    // get the message table
    luaL_checktype(L, tableIndex, LUA_TTABLE);

    // parse type
    lua_getfield(L, tableIndex, "type");
    int type = luaL_checkinteger(L, -1);

    // process type specific parts
    if (type == (uint8_t)MidiMessage::Type::ControlChange) {
        lua_getfield(L, tableIndex, "channel");
        lua_getfield(L, tableIndex, "controllerNumber");
        lua_getfield(L, tableIndex, "value");

        int channel = luaL_checkinteger(L, -3);
        int data1 = luaL_checkinteger(L, -2);
        int data2 = luaL_checkinteger(L, -1);

        MidiOutput::sendControlChange(interface, port, channel, data1, data2);
    } else if (type == (uint8_t)MidiMessage::Type::ProgramChange) {
        lua_getfield(L, tableIndex, "channel");
        lua_getfield(L, tableIndex, "programNumber");

        int channel = luaL_checkinteger(L, -2);
        int data1 = luaL_checkinteger(L, -1);

        MidiOutput::sendProgramChange(interface, port, channel, data1);
    } else if (type == (uint8_t)MidiMessage::Type::NoteOn) {
        lua_getfield(L, tableIndex, "channel");
        lua_getfield(L, tableIndex, "noteNumber");
        lua_getfield(L, tableIndex, "velocity");

        int channel = luaL_checkinteger(L, -3);
        int data1 = luaL_checkinteger(L, -2);
        int data2 = luaL_checkinteger(L, -1);

#ifdef ANTON_HOST
        if (data2 > 0) {
            PresetContext &context = ctx(L);
            const uint32_t id = hostNoteIdOut();
            MidiSendNoteScope note(id, context.midiParent, context.midiParentFlags,
                                   context.midiParentFollow, context.midiParentAmount);
            MidiOutput::sendNoteOn(interface, port, channel, data1, data2);
            lua_pushinteger(L, (lua_Integer)id);
            return (1);
        }
#endif
        MidiOutput::sendNoteOn(interface, port, channel, data1, data2);
    } else if (type == (uint8_t)MidiMessage::Type::NoteOff) {
        lua_getfield(L, tableIndex, "channel");
        lua_getfield(L, tableIndex, "noteNumber");
        lua_getfield(L, tableIndex, "velocity");

        int channel = luaL_checkinteger(L, -3);
        int data1 = luaL_checkinteger(L, -2);
        int data2 = luaL_checkinteger(L, -1);

        MidiOutput::sendNoteOff(interface, port, channel, data1, data2);
    } else if (type == (uint8_t)MidiMessage::Type::PitchBend) {
        lua_getfield(L, tableIndex, "channel");
        lua_getfield(L, tableIndex, "value");

        int channel = luaL_checkinteger(L, -2);
        int value = luaL_checkinteger(L, -1);

        MidiOutput::sendPitchBend(interface, port, channel, value);
    } else if (type == (uint8_t)MidiMessage::Type::AfterTouchPoly) {
        lua_getfield(L, tableIndex, "channel");
        lua_getfield(L, tableIndex, "noteNumber");
        lua_getfield(L, tableIndex, "pressure");

        int channel = luaL_checkinteger(L, -3);
        int data1 = luaL_checkinteger(L, -2);
        int data2 = luaL_checkinteger(L, -1);

        MidiOutput::sendAfterTouchPoly(interface, port, channel, data1, data2);
    } else if (type == (uint8_t)MidiMessage::Type::AfterTouchChannel) {
        lua_getfield(L, tableIndex, "channel");
        lua_getfield(L, tableIndex, "pressure");

        int channel = luaL_checkinteger(L, -2);
        int data1 = luaL_checkinteger(L, -1);

        MidiOutput::sendAfterTouchChannel(interface, port, channel, data1);
    } else if (type == (uint8_t)MidiMessage::Type::Clock) {
        MidiOutput::sendClock(interface, port);
    } else if (type == (uint8_t)MidiMessage::Type::Start) {
        MidiOutput::sendStart(interface, port);
    } else if (type == (uint8_t)MidiMessage::Type::Stop) {
        MidiOutput::sendStop(interface, port);
    } else if (type == (uint8_t)MidiMessage::Type::Continue) {
        MidiOutput::sendContinue(interface, port);
    } else if (type == (uint8_t)MidiMessage::Type::ActiveSensing) {
        MidiOutput::sendActiveSensing(interface, port);
    } else if (type == (uint8_t)MidiMessage::Type::SystemReset) {
        MidiOutput::sendSystemReset(interface, port);
    } else if (type == (uint8_t)MidiMessage::Type::SongSelect) {
        lua_getfield(L, tableIndex, "songNumber");
        int songNumber = luaL_checkinteger(L, -1);

        MidiOutput::sendSongSelect(interface, port, songNumber);
    } else if (type == (uint8_t)MidiMessage::Type::SongPosition) {
        lua_getfield(L, tableIndex, "position");
        int position = luaL_checkinteger(L, -1);

        MidiOutput::sendSongPosition(interface, port, position);
    } else if (type == (uint8_t)MidiMessage::Type::TuneRequest) {
        MidiOutput::sendTuneRequest(interface, port);
    } else {
        return (luaL_error(L, "type %d is not supported", type));
    }

    return (0);
}

/**
 * sends out a Continuous Controller MIDI message
 * @param port an identifier of the port number
 * @param channel a MIDI channel
 * @param parameterNumber a numeric identifier of the continuous controller
 * @param value a numeric value to send
 * @returns status and error code if present
 */
int midi_sendControlChange(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendControlChange");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 4);
    int port = luaL_checkinteger(L, nextIndex++);
    int channel = luaL_checkinteger(L, nextIndex++);
    int controllerNumber = luaL_checkinteger(L, nextIndex++);
    int value = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);
    checkChannel(channel);
    check7bit(controllerNumber, "controllerNumber");
    check7bit(value, "value");

    MidiOutput::sendControlChange(static_cast<MidiInterface::Type>(interface),
                                  port,
                                  channel,
                                  controllerNumber,
                                  value);

    return (0);
}

/**
 * sends out a Note On MIDI message
 * @param port an identifier of the port number
 * @param channel a MIDI channel
 * @param noteNumber a numeric identifier of the MIDI note
 * @param velocity a velocity of the note
 * @returns status and error code if present
 */
int midi_sendNoteOn(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendNoteOn");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 4);
    int port = luaL_checkinteger(L, nextIndex++);
    int channel = luaL_checkinteger(L, nextIndex++);
    int noteNumber = luaL_checkinteger(L, nextIndex++);
    int velocity = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);
    checkChannel(channel);
    check7bit(noteNumber, "noteNumber");
    check7bit(velocity, "velocity");

#ifdef ANTON_HOST
    /* the note's id, at once (an Anton extension): its note on carries it,
     * and the parent midi.parent set */
    if (velocity > 0) {
        PresetContext &context = ctx(L);
        const uint32_t id = hostNoteIdOut();
        MidiSendNoteScope note(id, context.midiParent, context.midiParentFlags,
                                   context.midiParentFollow, context.midiParentAmount);
        MidiOutput::sendNoteOn(static_cast<MidiInterface::Type>(interface),
                               port,
                               channel,
                               noteNumber,
                               velocity);
        lua_pushinteger(L, (lua_Integer)id);
        return (1);
    }
#endif
    MidiOutput::sendNoteOn(static_cast<MidiInterface::Type>(interface),
                           port,
                           channel,
                           noteNumber,
                           velocity);

    return (0);
}

/**
 * sends out a Note Off MIDI message
 * @param port an identifier of the port number
 * @param channel a MIDI channel
 * @param noteNumber a numeric identifier of the MIDI note
 * @param velocity a velocity of the note
 * @returns status and error code if present
 */
int midi_sendNoteOff(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendNoteOff");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 4);
    int port = luaL_checkinteger(L, nextIndex++);
    int channel = luaL_checkinteger(L, nextIndex++);
    int noteNumber = luaL_checkinteger(L, nextIndex++);
    int velocity = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);
    checkChannel(channel);
    check7bit(noteNumber, "noteNumber");
    check7bit(velocity, "velocity");

    MidiOutput::sendNoteOff(static_cast<MidiInterface::Type>(interface),
                            port,
                            channel,
                            noteNumber,
                            velocity);

    return (0);
}

/**
 * sends out a Pitch Bend MIDI message
 * @param port an identifier of the port number
 * @param channel a MIDI channel
 * @param value a rate of the pitch bend applied
 * @returns status and error code if present
 */
int midi_sendPitchBend(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendPitchBend");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 3);
    int port = luaL_checkinteger(L, nextIndex++);
    int channel = luaL_checkinteger(L, nextIndex++);
    int value = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);
    checkChannel(channel);
    checkPitchBend(value, "value");

    MidiOutput::sendPitchBend(static_cast<MidiInterface::Type>(interface),
                              port,
                              channel,
                              value + 8191);

    return (0);
}

/**
 * sends out a Polyphonic Aftertouch MIDI message
 * @param port an identifier of the port number
 * @param channel a MIDI channel
 * @param noteNumber a numeric identifier of the MIDI note
 * @param pressure a velocity of the note
 * @returns status and error code if present
 */
int midi_sendAfterTouchPoly(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendAfterTouchPoly");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 4);
    int port = luaL_checkinteger(L, nextIndex++);
    int channel = luaL_checkinteger(L, nextIndex++);
    int noteNumber = luaL_checkinteger(L, nextIndex++);
    int pressure = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);
    checkChannel(channel);
    check7bit(noteNumber, "noteNumber");
    check7bit(pressure, "pressure");

    MidiOutput::sendAfterTouchPoly(static_cast<MidiInterface::Type>(interface),
                                   port,
                                   channel,
                                   noteNumber,
                                   pressure);

    return (0);
}

/**
 * sends out a Channel Aftertouch MIDI message
 * @param port an identifier of the port number
 * @param channel a MIDI channel
 * @param pressure a velocity of the note
 * @returns status and error code if present
 */
int midi_sendAfterTouchChannel(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendAfterTouchChannel");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 3);
    int port = luaL_checkinteger(L, nextIndex++);
    int channel = luaL_checkinteger(L, nextIndex++);
    int pressure = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);
    checkChannel(channel);
    check7bit(pressure, "pressure");

    MidiOutput::sendAfterTouchChannel(
        static_cast<MidiInterface::Type>(interface), port, channel, pressure);

    return (0);
}

/**
 * sends out a MIDI RealTime Clock message
 * @param port an identifier of the port number
 * @returns status and error code if present
 */
int midi_sendClock(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendClock");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 1);
    int port = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);

    MidiOutput::sendClock(static_cast<MidiInterface::Type>(interface), port);

    return (0);
}

/**
 * sends out a MIDI RealTime Start message
 * @param port an identifier of the port number
 * @returns status and error code if present
 */
int midi_sendStart(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendStart");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 1);
    int port = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);

    MidiOutput::sendStart(static_cast<MidiInterface::Type>(interface), port);

    return (0);
}

/**
 * sends out a MIDI RealTime Stop message
 * @param port an identifier of the port number
 * @returns status and error code if present
 */
int midi_sendStop(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendStop");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 1);
    int port = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);

    MidiOutput::sendStop(static_cast<MidiInterface::Type>(interface), port);

    return (0);
}

/**
 * sends out a MIDI RealTime Continue message
 * @param port an identifier of the port number
 * @returns status and error code if present
 */
int midi_sendContinue(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendContinue");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 1);
    int port = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);

    MidiOutput::sendContinue(static_cast<MidiInterface::Type>(interface), port);

    return (0);
}

/**
 * sends out a MIDI RealTime Active Sensing message
 * @param port an identifier of the port number
 * @returns status and error code if present
 */
int midi_sendActiveSensing(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendActiveSensing");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 1);
    int port = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);

    MidiOutput::sendActiveSensing(static_cast<MidiInterface::Type>(interface),
                                  port);

    return (0);
}

/**
 * sends out a MIDI RealTime System Reset message
 * @param port an identifier of the port number
 * @returns status and error code if present
 */
int midi_sendSystemReset(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendSystemReset");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 1);
    int port = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);

    MidiOutput::sendSystemReset(static_cast<MidiInterface::Type>(interface),
                                port);

    return (0);
}

/**
 * sends out a MIDI Song Select message
 * @param port an identifier of the port number
 * @param songNumber an identifier of the song
 * @returns status and error code if present
 */
int midi_sendSongSelect(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendSongSelect");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 2);
    int port = luaL_checkinteger(L, nextIndex++);
    int song = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);
    check7bit(song, "song");

    MidiOutput::sendSongSelect(
        static_cast<MidiInterface::Type>(interface), port, song);

    return (0);
}

/**
 * sends out a MIDI Song Select message
 * @param port an identifier of the port number
 * @param songNumber an identifier of the song
 * @returns status and error code if present
 */
int midi_sendSongPosition(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendSongPosition");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 2);
    int port = luaL_checkinteger(L, nextIndex++);
    int position = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);
    check14bit(position, "position");

    MidiOutput::sendSongPosition(
        static_cast<MidiInterface::Type>(interface), port, position);

    return (0);
}

/**
 * sends out a MIDI Tune Request message
 * @param port an identifier of the port number
 * @returns status and error code if present
 */
int midi_sendTuneRequest(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendTuneRequest");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 1);
    int port = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);

    MidiOutput::sendTuneRequest(static_cast<MidiInterface::Type>(interface),
                                port);

    return (0);
}

/**
 * sends out a Program Change MIDI message
 * @param port an identifier of the port number
 * @param channel a MIDI channel
 * @param programNumber a numeric identifier of the MIDI program
 * @returns status and error code if present
 */
int midi_sendProgramChange(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendProgramChange");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 3);
    int port = luaL_checkinteger(L, nextIndex++);
    int channel = luaL_checkinteger(L, nextIndex++);
    int programNumber = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);
    checkChannel(channel);
    check7bit(programNumber, "programNumber");

    MidiOutput::sendProgramChange(static_cast<MidiInterface::Type>(interface),
                                  port,
                                  channel,
                                  programNumber);

    return (0);
}

/**
 * @brief midi.sendSysex([interface,] port, data)
 *
 * The data is either an array of bytes, without the leading 0xF0 and the
 * trailing 0xF7, or a SysexBlock - the object a script is handed by
 * midi.onSysex() and patch.onResponse(), which is what makes answering a
 * device's response with a message derived from it possible without copying
 * the whole thing through a Lua table.
 */
int midi_sendSysEx(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendSysex");
    int interface = LUA_MIDI_INTERFACE_MIDI_ALL;
    int portIndex = 1;
    int dataIndex = 2;

    if (lua_gettop(L) == 3) { // if number of parameters is 3
        interface = luaL_checkinteger(L, 1);
        portIndex = 2;
        dataIndex = 3;
    }

    int port = luaL_checkinteger(L, portIndex);

    checkInterface(interface);
    checkPort(port);

    if (void *block = luaL_testudata(L, dataIndex, "SysexBlock")) {
        SysexBlock *sysexBlock = *reinterpret_cast<SysexBlock **>(block);

        if (sysexBlock == nullptr) {
            return (luaL_error(L, "sendSysex: invalid SysexBlock"));
        }

        MidiOutput::sendSysEx(
            static_cast<MidiInterface::Type>(interface), port, *sysexBlock);
        return (0);
    }

    luaL_checktype(L, dataIndex, LUA_TTABLE);

    /* expects a true array of integers, with no keys and no gaps */
    const int length = (int)lua_rawlen(L, dataIndex);

    /* One byte more than a chunk: a message whose last data byte exactly
     * fills a chunk still has the end byte appended to it rather than sent in
     * a packet of its own. */
    uint8_t buffer[LUA_MAX_SYSEX_SIZE + 1];

    /* The SysEx start byte, then as much of the message as fits, then the end
     * byte: the chunks in between carry data only. */
    buffer[0] = 0xf0;

    int bufferIndex = 1;

    for (int item = 1; item <= length; item++) {
        lua_rawgeti(L, dataIndex, item);

        /* Converted rather than just tested for being a number: a fraction is
         * a number and is not a byte, and lua_tointeger() would have turned it
         * into a silent zero in the middle of the message. */
        int isByte = 0;
        const lua_Integer byte = lua_tointegerx(L, -1, &isByte);

        lua_pop(L, 1);

        if (isByte == 0) {
            /* The message is already on its way out, so it has to be closed
             * before the error is raised. Leaving it open locks up whatever is
             * listening until it gives up on the message. */
            buffer[bufferIndex++] = 0xf7;
            MidiOutput::sendSysExPartial(
                static_cast<MidiInterface::Type>(interface),
                port,
                buffer,
                bufferIndex,
                true);
            return (luaL_error(
                L, "sendSysex: data[%d] is not a whole number", item));
        }

        if ((byte < 0) || (byte > 127)) {
            buffer[bufferIndex++] = 0xf7;
            MidiOutput::sendSysExPartial(
                static_cast<MidiInterface::Type>(interface),
                port,
                buffer,
                bufferIndex,
                true);
            return (
                luaL_error(L,
                           "sendSysex: data[%d] is out of 7bit range: value=%d",
                           item,
                           (int)byte));
        }

        buffer[bufferIndex++] = (uint8_t)byte;

        /* Full, and there is more to come. A chunk that turns out to be the
         * last is held back so that the end byte goes out with it rather than
         * in a packet of its own. */
        if ((bufferIndex == LUA_MAX_SYSEX_SIZE) && (item < length)) {
            MidiOutput::sendSysExPartial(
                static_cast<MidiInterface::Type>(interface),
                port,
                buffer,
                LUA_MAX_SYSEX_SIZE,
                false);
            bufferIndex = 0;
        }
    }

    /* Room for the end byte is what the odd size of the buffer buys: a full
     * chunk is LUA_MAX_SYSEX_SIZE, and the byte that closes the message goes
     * after it. */
    buffer[bufferIndex++] = 0xf7;

    MidiOutput::sendSysExPartial(static_cast<MidiInterface::Type>(interface),
                                 port,
                                 buffer,
                                 bufferIndex,
                                 true);

    return (0);
}

/**
 * sends out a NRPN MIDI message
 * @param port an identifier of the port number
 * @param channel a MIDI channel
 * @param parameterNumber a numeric identifier of the NPRN parameter
 * @param value a numeric value to send
 * @param lsbFirst a switch to swap an order of LSB and MSB bytes
 * @returns status and error code if present
 */
int midi_sendNrpn(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendNrpn");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 4);
    int port = luaL_checkinteger(L, nextIndex++);
    int channel = luaL_checkinteger(L, nextIndex++);
    int parameterNumber = luaL_checkinteger(L, nextIndex++);
    int value = luaL_checkinteger(L, nextIndex++);
    bool lsbFirst = luaLE_optBoolean(L, nextIndex++, false);
    bool resetRpn = luaLE_optBoolean(L, nextIndex, true);

    checkInterface(interface);
    checkPort(port);
    checkChannel(channel);
    check14bit(parameterNumber, "parameterNumber");
    check14bit(value, "value");

    MidiOutput::sendNrpn(static_cast<MidiInterface::Type>(interface),
                         port,
                         channel,
                         parameterNumber,
                         value,
                         lsbFirst,
                         resetRpn);

    return (0);
}

/**
 * sends out a RPN MIDI message
 * @param port an identifier of the port number
 * @param channel a MIDI channel
 * @param parameterNumber a numeric identifier of the PRN parameter
 * @param value a numeric value to send
 * @returns status and error code if present
 */
int midi_sendRpn(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendRpn");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 4);
    int port = luaL_checkinteger(L, nextIndex++);
    int channel = luaL_checkinteger(L, nextIndex++);
    int parameterNumber = luaL_checkinteger(L, nextIndex++);
    int value = luaL_checkinteger(L, nextIndex);

    checkInterface(interface);
    checkPort(port);
    checkChannel(channel);
    check14bit(parameterNumber, "parameterNumber");
    check14bit(value, "value");

    MidiOutput::sendRpn(static_cast<MidiInterface::Type>(interface),
                        port,
                        channel,
                        parameterNumber,
                        value);

    return (0);
}

/**
 * sends out a 14-bit Continuous Controller MIDI message
 * @param port an identifier of the port number
 * @param channel a MIDI channel
 * @param parameterNumber a numeric identifier of the CC14 parameter
 * @param value a numeric value to send
 * @param lsbFirst a switch to swap an order of LSB and MSB bytes
 * @returns status and error code if present
 */
int midi_sendControlChange14Bit(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.sendControlChange14Bit");
    int nextIndex = 0;
    int interface = getInterface(L, &nextIndex, 4);
    int port = luaL_checkinteger(L, nextIndex++);
    int channel = luaL_checkinteger(L, nextIndex++);
    int controllerNumber = luaL_checkinteger(L, nextIndex++);
    int value = luaL_checkinteger(L, nextIndex++);
    bool lsbFirst = luaLE_optBoolean(L, nextIndex, false);

    checkInterface(interface);
    checkPort(port);
    checkChannel(channel);
    check14bit(controllerNumber, "controllerNumber");
    check14bit(value, "value");

    MidiOutput::sendControlChange14Bit(
        static_cast<MidiInterface::Type>(interface),
        port,
        channel,
        controllerNumber,
        value,
        lsbFirst);

    return (0);
}

int midi_flush(lua_State *L)
{
    LUA_PAINT_PURITY(L, "midi.flush");
    lua_settop(L, 0);
    System::tasks.flushMidi();

    return (0);
}

void midi_onSingleByte(lua_State *L,
                       const char *module,
                       const char *function,
                       MidiInput midiInput)
{
    LuaStackGuard guard(L);

    luaLE_getModuleFunction(L, module, function);

    if (lua_isfunction(L, -1)) {
        lua_newtable(L);
        luaLE_pushTableInteger(
            L, "interface", (uint8_t)midiInput.getInterfaceType());
        luaLE_pushTableInteger(L, "port", midiInput.getPort());

        if (lua_pcall(L, 1, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function '%s': %s",
                                 function,
                                 lua_tostring(L, -1));
        }
    }
}

void midi_onTwoBytes(lua_State *L,
                     const char *module,
                     const char *function,
                     MidiInput midiInput,
                     int data1)
{
    LuaStackGuard guard(L);

    luaLE_getModuleFunction(L, module, function);

    if (lua_isfunction(L, -1)) {
        lua_newtable(L);
        luaLE_pushTableInteger(
            L, "interface", (uint8_t)midiInput.getInterfaceType());
        luaLE_pushTableInteger(L, "port", midiInput.getPort());
        lua_pushnumber(L, data1);

        if (lua_pcall(L, 2, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function '%s': %s",
                                 function,
                                 lua_tostring(L, -1));
        }
    }
}

void midi_onTwoBytesWithChannel(lua_State *L,
                                const char *module,
                                const char *function,
                                MidiInput midiInput,
                                uint8_t channel,
                                int data1)
{
    LuaStackGuard guard(L);

    luaLE_getModuleFunction(L, module, function);

    if (lua_isfunction(L, -1)) {
        lua_newtable(L);
        luaLE_pushTableInteger(
            L, "interface", (uint8_t)midiInput.getInterfaceType());
        luaLE_pushTableInteger(L, "port", midiInput.getPort());
        lua_pushnumber(L, channel);
        lua_pushnumber(L, data1);

        if (lua_pcall(L, 3, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function '%s': %s",
                                 function,
                                 lua_tostring(L, -1));
        }
    }
}

void midi_onThreeBytesWithChannel(lua_State *L,
                                  const char *module,
                                  const char *function,
                                  MidiInput midiInput,
                                  uint8_t channel,
                                  uint8_t data1,
                                  uint8_t data2,
                                  uint32_t id)
{
    LuaStackGuard guard(L);

    luaLE_getModuleFunction(L, module, function);

    if (lua_isfunction(L, -1)) {
        lua_newtable(L);
        luaLE_pushTableInteger(
            L, "interface", (uint8_t)midiInput.getInterfaceType());
        luaLE_pushTableInteger(L, "port", midiInput.getPort());
        lua_pushnumber(L, channel);
        lua_pushnumber(L, data1);
        lua_pushnumber(L, data2);
        /* the note's id, an Anton extension (a trailing argument: an mk2
         * script's three ignore it) */
        int count = 4;
        if (id != 0) {
            lua_pushinteger(L, (lua_Integer)id);
            count = 5;
        }

        if (lua_pcall(L, count, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function '%s': %s",
                                 function,
                                 lua_tostring(L, -1));
        }
    }
}

void midi_onNoteExpression(lua_State *L, uint32_t id, const char *kind, float value)
{
    LuaStackGuard guard(L);

    luaLE_getModuleFunction(L, "midi", "onNoteExpression");

    if (lua_isfunction(L, -1)) {
        lua_pushinteger(L, (lua_Integer)id);
        lua_pushstring(L, kind);
        lua_pushnumber(L, value);

        if (lua_pcall(L, 3, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function 'onNoteExpression': %s",
                                 lua_tostring(L, -1));
        }
    }
}

void midi_onPitchBend(lua_State *L,
                      const char *module,
                      const char *function,
                      MidiInput midiInput,
                      uint8_t channel,
                      int data1)
{
    LuaStackGuard guard(L);

    luaLE_getModuleFunction(L, module, function);

    if (lua_isfunction(L, -1)) {
        lua_newtable(L);
        luaLE_pushTableInteger(
            L, "interface", (uint8_t)midiInput.getInterfaceType());
        luaLE_pushTableInteger(L, "port", midiInput.getPort());
        lua_pushnumber(L, channel);
        lua_pushnumber(L, data1 - 8191);

        if (lua_pcall(L, 3, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function '%s': %s",
                                 function,
                                 lua_tostring(L, -1));
        }
    }
}

void midi_onMidiSysex(lua_State *L,
                      MidiInput &midiInput,
                      SysexBlock &sysexBlock)
{
    LuaStackGuard guard(L);

    luaLE_getModuleFunction(L, "midi", "onSysex");

    if (lua_isfunction(L, -1)) {
        lua_newtable(L);
        luaLE_pushTableInteger(
            L, "interface", (uint8_t)midiInput.getInterfaceType());
        luaLE_pushTableInteger(L, "port", midiInput.getPort());
        luaLE_pushObject(L, "SysexBlock", &sysexBlock);

        if (lua_pcall(L, 2, 0, 0) != 0) {
            System::logger.write(LOG_LUA,
                                 "error running function 'onSysex': %s",
                                 lua_tostring(L, -1));
        }
    }
}

int getInterface(lua_State *L, int *nextIndex, int numMandatory)
{
    const int numParameters = lua_gettop(L);
    int interface = LUA_MIDI_INTERFACE_MIDI_ALL;

    *nextIndex = 1;

    if (numParameters <= numMandatory) {
        return (interface);
    }

    /* The one ambiguous shape: as many arguments as the interface form needs,
     * but the extra one is a flag rather than a port. Only sendNrpn() and
     * sendControlChange14Bit() have flags to be confused with. */
    if (lua_isboolean(L, numMandatory + 1)) {
        return (interface);
    }

    interface = luaL_checkinteger(L, 1);
    *nextIndex = 2;

    return (interface);
}
