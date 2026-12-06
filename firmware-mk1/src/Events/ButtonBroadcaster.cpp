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
 * @file ButtonBroadcaster.cpp
 *
 * @brief A broadcaster of hardware button events.
 */

#include "ButtonBroadcaster.h"
#include "ButtonListener.h"
#include "System.h"
#include <utility>
#include <vector>

void ButtonBroadcaster::buttonDown(uint8_t buttonId)
{
    triggerCallbacks(buttonId, &ButtonListener::onButtonDown);
}

void ButtonBroadcaster::buttonUp(uint8_t buttonId)
{
    triggerCallbacks(buttonId, &ButtonListener::onButtonUp);
}

void ButtonBroadcaster::buttonLongHold(uint8_t buttonId)
{
    triggerCallbacks(buttonId, &ButtonListener::onButtonLongHold);
}

void ButtonBroadcaster::triggerCallbacks(uint8_t buttonId, blFunction function)
{
    /* A press goes to the listeners that were active when it came. A window
     * that closes on it activates the one beneath, and the map is ordered by
     * address: when that window sorts later, it used to get the same press
     * (closing the preset selection with the right middle button opened the
     * snapshots, depending on where the windows were allocated). The ones
     * noted are walked, not the map, which a callback may change under the
     * walk (a window closed is erased from it), and each is looked up again
     * before it is called: one removed, suspended or deleted meanwhile is
     * skipped, and so is another listener allocated where a deleted one
     * was. */
    std::vector<std::pair<ButtonListener *, uint32_t>> activeAtStart;

    for (const auto &entry : listeners) {
        if (entry.second.active == 1) {
            activeAtStart.emplace_back(entry.first, entry.second.serial);
        }
    }

    for (const auto &noted : activeAtStart) {
        auto entry = listeners.find(noted.first);

        if ((entry == listeners.end()) || (entry->second.serial != noted.second)
            || (entry->second.active != 1)) {
            continue;
        }

        ButtonListener *listener = noted.first;

        if ((listener->buttonId == ButtonListener::AllButtons)
            || (buttonId == listener->buttonId)) {
            (listener->*function)(buttonId);
        }
    }
}

void ButtonBroadcaster::listListeners(void)
{
    for (auto i = listeners.begin(); i != listeners.end(); i++) {
        auto listener = i->first;
        System::logger.write(LOG_ERROR,
                             "listListeners: buttonListener: %x is active: %d",
                             listener,
                             i->second.active);
    }
}
