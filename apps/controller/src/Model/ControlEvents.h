/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*/

/**
 * @file ControlEvents.h
 *
 * @brief A control's "events" from the preset, as the mk2 has them.
 *
 * "events": [ { "source": "touch" | "switch", "event": "begin" | "end" |
 * "press" | "release", "mode": "momentary" | "toggle", "actions": [ ... ] } ]
 *
 * - touch: the control's knob being touched (begin) and let go (end).
 *   Additive: the control's own pot handling goes on.
 * - switch: on the mk2 a touch of the control on the screen (press, release).
 *   A control with a switch event takes over its whole screen touch
 *   handling: a pad no longer toggles, a fader no longer drags.
 * - toggle mode: the first press runs the press actions, its release
 *   nothing, the next press the release actions.
 * - actions, in order: { "type": "lua", "function": NAME } calls
 *   NAME(control, source, event, potId, valueId, value);
 *   { "type": "message", "message": { type, deviceId, parameterNumber,
 *   value } } sends the message, its value a number or the name of a Lua
 *   function (the same arguments) that returns it; { "type": "command",
 *   "command": NAME, "value": n | [bank, slot] }: switchPage, openDetail,
 *   loadSnapshot. Commands run after the other actions of the event.
 *
 * From the mk2 reference (docs.electra.one, preset format and Lua
 * extension). The EVENT_SOURCE_* and EVENT_TYPE_* numbers are this
 * firmware's; the reference names them without numbers.
 */

#pragma once

#include "Message.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

class Control;
class Midi;

/** Where message actions are sent (the controller app sets it). */
extern Midi *controlEventsMidi;

namespace ControlEvents
{
    enum Source : uint8_t { switchSource = 1, touchSource = 2 };
    enum Type : uint8_t { press = 1, release = 2, begin = 3, end = 4 };

    struct Action {
        enum Kind : uint8_t { luaAction, messageAction, commandAction } kind = luaAction;
        std::string name; /* the Lua function, or the command */
        Message message;
        bool valueIsFunction = false;
        int32_t value = 0;
        std::string valueFunction;
        int16_t arguments[2] = { 0, 0 };
        uint8_t numArguments = 0;
    };

    struct Event {
        uint8_t source = 0;
        uint8_t type = 0;
        std::vector<Action> actions;
    };

    /** Forgets the events of one preset's controls (@p owner, a Preset:
     *  it goes away). */
    void clear(const void *owner);
    void add(const Control &control, const Event &event, bool toggle);
    bool hasSwitch(const Control &control);
    bool hasAny(const Control &control);

    /** Runs the actions of the control's event for what happened, the
     *  toggle mode applied. */
    void fire(const Control &control,
              uint8_t source,
              uint8_t type,
              uint8_t potId,
              const char *valueId,
              int32_t value);

    uint8_t translateSource(const char *text);
    uint8_t translateType(const char *text);
} // namespace ControlEvents
