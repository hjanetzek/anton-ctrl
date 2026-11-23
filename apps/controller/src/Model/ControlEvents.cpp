/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*/

/**
 * @file ControlEvents.cpp
 *
 * @brief A control's "events" from the preset. See ControlEvents.h.
 */

#include "ControlEvents.h"
#include "Control.h"
#include "Midi.h"
#include "MainDelegate.h"
#include "System.h"
#include "luaIntegration.h"
#include "luaControl.h"

#include <string.h>

Midi *controlEventsMidi = nullptr;

namespace ControlEvents
{
    namespace
    {
        struct Entry {
            std::vector<Event> events;
            bool toggleSwitch = false;
            bool toggleTouch = false;
            bool switchOn = false; /* toggle state */
            bool touchOn = false;
        };
        /* by the control's preset and id: each preset's own (a preset
         * context's controls may share ids with another's) */
        using Key = std::pair<const void *, uint16_t>;
        std::map<Key, Entry> entries;

        Key keyOf(const Control &control)
        {
            return (Key(control.getPreset(), control.getId()));
        }

        /* NAME(control, source, event, potId, valueId, value); its first
         * result when results wants one */
        bool callLua(const char *name,
                     const Control &control,
                     uint8_t source,
                     uint8_t type,
                     uint8_t potId,
                     const char *valueId,
                     int32_t value,
                     int results,
                     int32_t *result)
        {
            /* the control's preset's state */
            const Preset *preset = control.getPreset();
            lua_State *L = (preset && preset->context) ? preset->context->L : nullptr;

            if (!L || !name || !name[0]) {
                return (false);
            }
            LuaStackGuard guard(L);

            lua_getglobal(L, name);
            if (!lua_isfunction(L, -1)) {
                System::logger.write(LOG_LUA,
                                     "control event: no Lua function '%s'",
                                     name);
                return (false);
            }
            luaLE_pushControlInstance(L, control);
            lua_pushinteger(L, source);
            lua_pushinteger(L, type);
            lua_pushinteger(L, potId);
            lua_pushstring(L, valueId ? valueId : "");
            lua_pushinteger(L, value);
            if (lua_pcall(L, 6, results, 0) != 0) {
                System::logger.write(LOG_LUA,
                                     "error running function '%s': %s",
                                     name,
                                     lua_tostring(L, -1));
                return (false);
            }
            if (results > 0) {
                if (!lua_isnumber(L, -1)) {
                    return (false);
                }
                *result = (int32_t)lua_tointeger(L, -1);
            }
            return (true);
        }

        void runCommand(const Action &action, uint16_t controlId)
        {
            /* UI input: the foreground's */
            MainDelegate *luaDelegate = foregroundContext().delegate;

            if (!luaDelegate) {
                return;
            }
            const std::string &name = action.name;

            if (name == "switchPage" && action.numArguments >= 1) {
                luaDelegate->switchPage((uint8_t)action.arguments[0]);
            } else if (name == "openDetail") {
                luaDelegate->openDetail(controlId);
            } else if (name == "loadSnapshot" && action.numArguments >= 2) {
                const char *projectId = luaDelegate->getCurrentProjectId();
                if (projectId && projectId[0] && action.arguments[0] >= 1
                    && action.arguments[1] >= 1) {
                    luaDelegate->loadSnapshot(projectId,
                                              (uint8_t)(action.arguments[0] - 1),
                                              (uint8_t)(action.arguments[1] - 1));
                }
            }
        }
    } // namespace

    void clear(const void *owner)
    {
        for (auto it = entries.begin(); it != entries.end();) {
            it = (it->first.first == owner) ? entries.erase(it) : std::next(it);
        }
    }

    void add(const Control &control, const Event &event, bool toggle)
    {
        const uint16_t controlId = control.getId();
        Entry &entry = entries[keyOf(control)];

        for (const Event &existing : entry.events) {
            if ((existing.source == event.source) && (existing.type == event.type)) {
                System::logger.write(
                    LOG_ERROR,
                    "control %d: a second event for the same source and event, dropped",
                    controlId);
                return;
            }
        }
        entry.events.push_back(event);
        if (toggle) {
            if (event.source == switchSource) {
                entry.toggleSwitch = true;
            } else {
                entry.toggleTouch = true;
            }
        }
    }

    bool hasSwitch(const Control &control)
    {
        auto found = entries.find(keyOf(control));
        if (found == entries.end()) {
            return (false);
        }
        for (const Event &event : found->second.events) {
            if (event.source == switchSource) {
                return (true);
            }
        }
        return (false);
    }

    bool hasAny(const Control &control)
    {
        return (entries.find(keyOf(control)) != entries.end());
    }

    void fire(const Control &control,
              uint8_t source,
              uint8_t type,
              uint8_t potId,
              const char *valueId,
              int32_t value)
    {
        auto found = entries.find(keyOf(control));
        if (found == entries.end()) {
            return;
        }
        Entry &entry = found->second;

        /* toggle: press, (release: nothing), press as release */
        const bool toggle =
            (source == switchSource) ? entry.toggleSwitch : entry.toggleTouch;
        if (toggle) {
            bool &on = (source == switchSource) ? entry.switchOn : entry.touchOn;
            const bool starting = (type == press) || (type == begin);
            if (!starting) {
                return;
            }
            if (on) {
                type = (source == switchSource) ? release : end;
            }
            on = !on;
        }

        const Event *event = nullptr;
        for (const Event &candidate : entry.events) {
            if ((candidate.source == source) && (candidate.type == type)) {
                event = &candidate;
                break;
            }
        }
        if (!event) {
            return;
        }

        /* a copy: an action may load another preset and clear the events */
        const std::vector<Action> actions = event->actions;
        const uint16_t controlId = control.getId();

        for (const Action &action : actions) {
            if (action.kind == Action::luaAction) {
                callLua(action.name.c_str(), control, source, type, potId, valueId,
                        value, 0, nullptr);
            } else if (action.kind == Action::messageAction) {
                int32_t send = action.value;
                if (action.valueIsFunction
                    && !callLua(action.valueFunction.c_str(), control, source, type,
                                potId, valueId, value, 1, &send)) {
                    continue; /* nothing is sent when it answers no number */
                }
                const uint8_t bits = action.message.getBitWidth();
                const int32_t top = (bits >= 1 && bits <= 16) ? ((1 << bits) - 1) : 127;
                send = (send < 0) ? 0 : (send > top) ? top : send;
                if (controlEventsMidi) {
                    controlEventsMidi->sendMessage(action.message, (uint16_t)send);
                }
            }
        }
        for (const Action &action : actions) {
            if (action.kind == Action::commandAction) {
                runCommand(action, controlId);
            }
        }
    }

    uint8_t translateSource(const char *text)
    {
        if (text && !strcmp(text, "switch")) {
            return (switchSource);
        }
        if (text && !strcmp(text, "touch")) {
            return (touchSource);
        }
        return (0);
    }

    uint8_t translateType(const char *text)
    {
        if (!text) {
            return (0);
        }
        if (!strcmp(text, "press")) {
            return (press);
        }
        if (!strcmp(text, "release")) {
            return (release);
        }
        if (!strcmp(text, "begin")) {
            return (begin);
        }
        if (!strcmp(text, "end")) {
            return (end);
        }
        return (0);
    }
} // namespace ControlEvents
