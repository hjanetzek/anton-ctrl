/*
 * MIDI in to the scripts (docs/per-preset-contexts.md 5.1): the
 * MidiInputCallback pointers are set once to the dispatchers below, which
 * walk every preset context - the foreground first, then the others in the
 * order they were made - and call midi.onX in each that has it (looked for
 * once, after its main chunk: assignLuaCallbacks), and transport.onX in each
 * that defines it (the mk2 runs them without transport.enable()).
 */
#include "MidiCallbacks.h"
#include "MidiOwner.h"
#include "luaMidi.h"
#include "luaTransport.h"
#include "luaIntegration.h"
#include "PresetContexts.h"
#include "System.h"

#include <algorithm>
#include <vector>

namespace
{
    enum Handler : uint8_t {
        Clock,
        Start,
        Stop,
        Continue,
        ActiveSensing,
        SystemReset,
        TuneRequest,
        ProgramChange,
        AfterTouchChannel,
        PitchBend,
        SongSelect,
        SongPosition,
        ControlChange,
        NoteOn,
        NoteOff,
        AfterTouchPoly,
        Sysex,
        AnyMessage,
        NoteExpression,
        HandlerCount
    };

    const char *const handlerNames[HandlerCount] = {
        "onClock",       "onStart",          "onStop",
        "onContinue",    "onActiveSensing",  "onSystemReset",
        "onTuneRequest", "onProgramChange",  "onAfterTouchChannel",
        "onPitchBend",   "onSongSelect",     "onSongPosition",
        "onControlChange", "onNoteOn",       "onNoteOff",
        "onAfterTouchPoly", "onSysex",       "onMessage",
        "onNoteExpression"
    };

    /* the contexts, foreground first; a copy, as a callback may end one
     * (a preset switch from a script) */
    std::vector<PresetContext *> ordered(void)
    {
        PresetContexts &contexts = presetContexts();
        PresetContext *shown = &contexts.foreground();
        std::vector<PresetContext *> list;

        list.push_back(shown);
        for (PresetContext *context : contexts.all()) {
            if (context != shown) {
                list.push_back(context);
            }
        }
        return (list);
    }

    /* in memory and running (not suspended), and the message being
     * handled is meant for it (MidiOwner.h) */
    bool alive(PresetContext *context)
    {
        const auto &all = presetContexts().all();
        return ((std::find(all.begin(), all.end(), context) != all.end())
                && !context->suspended && midiInReaches(*context));
    }

    template <typename F>
    void forEach(Handler handler, F call)
    {
        for (PresetContext *context : ordered()) {
            if (alive(context) && context->L && context->state
                && (context->state->midiHandlers & (1u << handler))) {
                call(context->L);
            }
        }
    }

    /* the expression the message being handled carries (the host's input:
     * poly pressure through the plain decoder), as midi.onNoteExpression
     * (an Anton extension) */
    void noteExpression(void)
    {
        const char *kind = (midiInExprKind == 1)   ? "pitch"
                           : (midiInExprKind == 2) ? "pressure"
                           : (midiInExprKind == 3) ? "timbre"
                                                   : nullptr;
        if (!kind || (midiInNoteId == 0)) {
            return;
        }
        forEach(NoteExpression, [&](lua_State *L) {
            midi_onNoteExpression(L, midiInNoteId, kind, midiInExprValue);
        });
    }

    /* transport.onX in every context whose source it is */
    void transport(MidiMessage::Type type, MidiInput midiInput, int value)
    {
        for (PresetContext *context : ordered()) {
            if (alive(context)) {
                transport_onMidi(*context, type, midiInput, value);
            }
        }
    }
} // namespace

#ifdef ANTON_HOST
/* (N3) a note's expression without a message (TaskReadMidi.cpp processMidi:
 * a note ring's UMP record), in the scopes of the message being handled */
void midiNoteExpressionIn(void)
{
    noteExpression();
}
#endif

void assignLuaCallbacks(lua_State *L)
{
    uint32_t handlers = 0;

    for (uint8_t i = 0; i < HandlerCount; i++) {
        if (luaLE_functionExists(L, "midi", handlerNames[i])) {
            System::logger.write(LOG_INFO, "lua callback assigned: %s", handlerNames[i]);
            handlers |= (1u << i);
        }
    }
    ctx(L).state->midiHandlers = handlers;
}

void resetMidiCallbacks(PresetContext &context)
{
    if (context.state) {
        context.state->midiHandlers = 0;
    }
}

void installMidiDispatch(void)
{
    MidiInputCallback::onMidiClockCallback = &onMidiClock;
    MidiInputCallback::onMidiStartCallback = &onMidiStart;
    MidiInputCallback::onMidiStopCallback = &onMidiStop;
    MidiInputCallback::onMidiContinueCallback = &onMidiContinue;
    MidiInputCallback::onMidiActiveSensingCallback = &onMidiActiveSensing;
    MidiInputCallback::onMidiSystemResetCallback = &onMidiSystemReset;
    MidiInputCallback::onMidiTuneRequestCallback = &onMidiTuneRequest;
    MidiInputCallback::onMidiProgramChangeCallback = &onMidiProgramChange;
    MidiInputCallback::onMidiAfterTouchChannelCallback = &onMidiAfterTouchChannel;
    MidiInputCallback::onMidiPitchBendCallback = &onMidiPitchBend;
    MidiInputCallback::onMidiSongSelectCallback = &onMidiSongSelect;
    MidiInputCallback::onMidiSongPositionCallback = &onMidiSongPosition;
    MidiInputCallback::onMidiControlChangeCallback = &onMidiControlChange;
    MidiInputCallback::onMidiNoteOnCallback = &onMidiNoteOn;
    MidiInputCallback::onMidiNoteOffCallback = &onMidiNoteOff;
    MidiInputCallback::onMidiAfterTouchPolyCallback = &onMidiAfterTouchPoly;
    MidiInputCallback::onMidiSysexCallback = &onMidiSysex;
    MidiInputCallback::onMidiMessageCallback = &onMidiMessage;
}

void onMidiClock(MidiInput midiInput)
{
    transport(MidiMessage::Type::Clock, midiInput, 0);
    forEach(Clock, [&](lua_State *L) { midi_onSingleByte(L, "midi", "onClock", midiInput); });
}

void onMidiStart(MidiInput midiInput)
{
    transport(MidiMessage::Type::Start, midiInput, 0);
    forEach(Start, [&](lua_State *L) { midi_onSingleByte(L, "midi", "onStart", midiInput); });
}

void onMidiStop(MidiInput midiInput)
{
    transport(MidiMessage::Type::Stop, midiInput, 0);
    forEach(Stop, [&](lua_State *L) { midi_onSingleByte(L, "midi", "onStop", midiInput); });
}

void onMidiContinue(MidiInput midiInput)
{
    transport(MidiMessage::Type::Continue, midiInput, 0);
    forEach(Continue,
            [&](lua_State *L) { midi_onSingleByte(L, "midi", "onContinue", midiInput); });
}

void onMidiActiveSensing(MidiInput midiInput)
{
    forEach(ActiveSensing,
            [&](lua_State *L) { midi_onSingleByte(L, "midi", "onActiveSensing", midiInput); });
}

void onMidiSystemReset(MidiInput midiInput)
{
    forEach(SystemReset,
            [&](lua_State *L) { midi_onSingleByte(L, "midi", "onSystemReset", midiInput); });
}

void onMidiTuneRequest(MidiInput midiInput)
{
    forEach(TuneRequest,
            [&](lua_State *L) { midi_onSingleByte(L, "midi", "onTuneRequest", midiInput); });
}

void onMidiProgramChange(MidiInput midiInput, uint8_t channel, uint8_t programNumber)
{
    forEach(ProgramChange, [&](lua_State *L) {
        midi_onTwoBytesWithChannel(L, "midi", "onProgramChange", midiInput, channel, programNumber);
    });
}

void onMidiAfterTouchChannel(MidiInput midiInput, uint8_t channel, uint8_t pressure)
{
    forEach(AfterTouchChannel, [&](lua_State *L) {
        midi_onTwoBytesWithChannel(L, "midi", "onAfterTouchChannel", midiInput, channel, pressure);
    });
    noteExpression();
}

void onMidiSongSelect(MidiInput midiInput, uint8_t songNumber)
{
    transport(MidiMessage::Type::SongSelect, midiInput, songNumber);
    forEach(SongSelect, [&](lua_State *L) {
        midi_onTwoBytes(L, "midi", "onSongSelect", midiInput, songNumber);
    });
}

void onMidiPitchBend(MidiInput midiInput, uint8_t channel, int value)
{
    forEach(PitchBend, [&](lua_State *L) {
        midi_onTwoBytesWithChannel(L, "midi", "onPitchBend", midiInput, channel, value);
    });
    noteExpression();
}

void onMidiSongPosition(MidiInput midiInput, int position)
{
    transport(MidiMessage::Type::SongPosition, midiInput, position);
    forEach(SongPosition, [&](lua_State *L) {
        midi_onTwoBytes(L, "midi", "onSongPosition", midiInput, position);
    });
}

void onMidiControlChange(MidiInput midiInput,
                         uint8_t channel,
                         uint8_t controllerNumber,
                         uint8_t value)
{
    forEach(ControlChange, [&](lua_State *L) {
        midi_onThreeBytesWithChannel(
            L, "midi", "onControlChange", midiInput, channel, controllerNumber, value);
    });
    noteExpression();
}

void onMidiNoteOn(MidiInput midiInput, uint8_t channel, uint8_t noteNumber, uint8_t velocity)
{
    forEach(NoteOn, [&](lua_State *L) {
        midi_onThreeBytesWithChannel(
            L, "midi", "onNoteOn", midiInput, channel, noteNumber, velocity, midiInNoteId);
    });
}

void onMidiNoteOff(MidiInput midiInput, uint8_t channel, uint8_t noteNumber, uint8_t velocity)
{
    forEach(NoteOff, [&](lua_State *L) {
        midi_onThreeBytesWithChannel(
            L, "midi", "onNoteOff", midiInput, channel, noteNumber, velocity, midiInNoteId);
    });
}

void onMidiAfterTouchPoly(MidiInput midiInput,
                          uint8_t channel,
                          uint8_t noteNumber,
                          uint8_t pressure)
{
    forEach(AfterTouchPoly, [&](lua_State *L) {
        midi_onThreeBytesWithChannel(
            L, "midi", "onAfterTouchPoly", midiInput, channel, noteNumber, pressure, midiInNoteId);
    });
    noteExpression();
}

static void sysexIn(lua_State *L, MidiInput &midiInput, MidiMessage &midiMessage)
{
    LuaStackGuard guard(L);

    luaLE_pushModuleFunction(L, "midi", "onSysex");

    if (lua_isfunction(L, -1)) {
        SysexBlock sysexBlock = midiMessage.getSysExBlock();
        lua_newtable(L);
        luaLE_pushTableInteger(
            L, "interface", (uint8_t)midiInput.getInterfaceType());
        luaLE_pushTableInteger(L, "port", midiInput.getPort());
        luaLE_pushObject(L, "SysexBlock", &sysexBlock);

        if (lua_pcall(L, 2, 0, 0) != 0) {
            System::logger.write(LOG_ERROR,
                                 "error running function 'onSysex': %s",
                                 lua_tostring(L, -1));
        }
    }
}

static void messageIn(lua_State *L, MidiInput &midiInput, MidiMessage &midiMessage)
{
    LuaStackGuard guard(L);

    luaLE_pushModuleFunction(L, "midi", "onMessage");

    if (lua_isfunction(L, -1)) {
        if (midiMessage.isSysEx()) {
            SysexBlock sysexBlock = midiMessage.getSysExBlock();
            MidiMessage::Type type = MidiMessage::Type::SystemExclusive;

            lua_newtable(L);
            luaLE_pushTableInteger(
                L, "interface", (uint8_t)midiInput.getInterfaceType());
            luaLE_pushTableInteger(L, "port", midiInput.getPort());

            lua_newtable(L);
            luaLE_pushTableInteger(L, "type", (uint8_t)type);
            luaLE_pushTableObject(L, "sysexBlock", "SysexBlock", &sysexBlock);

            if (lua_pcall(L, 2, 0, 0) != 0) {
                System::logger.write(
                    LOG_ERROR,
                    "error running function 'midi.onMessage': %s",
                    lua_tostring(L, -1));
            }
        } else {
            lua_newtable(L);
            luaLE_pushTableInteger(
                L, "interface", (uint8_t)midiInput.getInterfaceType());
            luaLE_pushTableInteger(L, "port", midiInput.getPort());

            MidiMessage::Type type = midiMessage.getType();

            lua_newtable(L);
            luaLE_pushTableInteger(L, "channel", midiMessage.getChannel());
            luaLE_pushTableInteger(L, "type", (uint8_t)type);
            luaLE_pushTableInteger(L, "data1", midiMessage.getData1());
            luaLE_pushTableInteger(L, "data2", midiMessage.getData2());

            if (type == MidiMessage::Type::ControlChange) {
                luaLE_pushTableInteger(
                    L, "controllerNumber", midiMessage.getData1());
                luaLE_pushTableInteger(L, "value", midiMessage.getData2());
            } else if (type == MidiMessage::Type::NoteOn) {
                luaLE_pushTableInteger(L, "noteNumber", midiMessage.getData1());
                luaLE_pushTableInteger(L, "velocity", midiMessage.getData2());
            } else if (type == MidiMessage::Type::NoteOff) {
                luaLE_pushTableInteger(L, "noteNumber", midiMessage.getData1());
                luaLE_pushTableInteger(L, "velocity", midiMessage.getData2());
            } else if (type == MidiMessage::Type::AfterTouchPoly) {
                luaLE_pushTableInteger(L, "noteNumber", midiMessage.getData1());
                luaLE_pushTableInteger(L, "pressure", midiMessage.getData2());
            } else if (type == MidiMessage::Type::ProgramChange) {
                luaLE_pushTableInteger(
                    L, "programNumber", midiMessage.getData1());
            } else if (type == MidiMessage::Type::SongSelect) {
                luaLE_pushTableInteger(L, "songNumber", midiMessage.getData1());
            } else if (type == MidiMessage::Type::AfterTouchChannel) {
                luaLE_pushTableInteger(L, "pressure", midiMessage.getData1());
            } else if (type == MidiMessage::Type::PitchBend) {
                luaLE_pushTableInteger(L,
                                       "value",
                                       midiMessage.getData1()
                                           | midiMessage.getData2() << 7);
            } else if (type == MidiMessage::Type::SongPosition) {
                luaLE_pushTableInteger(L,
                                       "position",
                                       midiMessage.getData1()
                                           | midiMessage.getData2() << 7);
            }

            if (lua_pcall(L, 2, 0, 0) != 0) {
                System::logger.write(
                    LOG_ERROR,
                    "error running function 'midi.onMessage': %s",
                    lua_tostring(L, -1));
            }
        }
    }
}

void onMidiSysex(MidiInput &midiInput, MidiMessage &midiMessage)
{
    forEach(Sysex, [&](lua_State *L) { sysexIn(L, midiInput, midiMessage); });
}

void onMidiMessage(MidiInput &midiInput, MidiMessage &midiMessage)
{
    forEach(AnyMessage, [&](lua_State *L) { messageIn(L, midiInput, midiMessage); });
}
