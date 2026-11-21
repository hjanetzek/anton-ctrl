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
#include <algorithm>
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
     * snapshots, depending on where the windows were allocated). Listeners
     * are still looked up in the live map, so one deleted meanwhile is
     * skipped. */
    std::vector<ButtonListener *> activeAtStart;

    for (const auto &entry : listeners) {
        if (entry.second == 1) {
            activeAtStart.push_back(entry.first);
        }
    }

    auto i = listeners.begin();

    while (i != listeners.end()) {
        auto current = i++;
        auto listener = current->first;

        if ((current->second == 1)
            && (std::find(activeAtStart.begin(), activeAtStart.end(), listener)
                != activeAtStart.end())) {
            if ((listener->buttonId == ButtonListener::AllButtons)
                || (buttonId == listener->buttonId)) {
                (listener->*function)(buttonId);
            }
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
                             listeners[listener]);
    }
}
