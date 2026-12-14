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
 * @file PotBroadcaster.cpp
 *
 * @brief A broadcaster of hardware potentiometer events.
 */

#include "PotBroadcaster.h"
#include "PotListener.h"
#include "Component.h"
#include "System.h"
#include <utility>
#include <vector>

PotBroadcaster::PotBroadcaster()
    : lastSerial(0), removals(0), propagationStopped(false)
{
}

void PotBroadcaster::addListener(PotListener *newListener)
{
    /* assignPot() is called again to change the knob: the listener keeps the
     * registration it has. A new one gets a serial of its own, so that one
     * allocated where a deleted listener was is not taken for it. */
    if (listeners.find(newListener) == listeners.end()) {
        listeners[newListener] = ++lastSerial;
    }
}

void PotBroadcaster::removeListener(PotListener *listenerToRemove)
{
    /* Counted whether it was registered or not: every Component releases its
     * pot when it is destroyed. */
    removals++;
    listeners.erase(listenerToRemove);
}

bool PotBroadcaster::isRegistered(PotListener *listener, uint32_t serial) const
{
    auto entry = listeners.find(listener);

    return ((entry != listeners.end()) && (entry->second == serial));
}

void PotBroadcaster::potChange(uint8_t potId, int16_t relativeChange)
{
    if (!isTurnable(potId)) {
        return;
    }
    PotEvent potEvent(potId, relativeChange);
    triggerCallbacks(potEvent, &PotListener::onPotChange);
}

void PotBroadcaster::potTouchDown(uint8_t potId)
{
    if (!isTurnable(potId)) {
        return;
    }
    PotEvent potEvent(potId);
    triggerCallbacks(potEvent, &PotListener::onPotTouchDown);
}

void PotBroadcaster::potTouchUp(uint8_t potId)
{
    if (!isTurnable(potId)) {
        return;
    }
    PotEvent potEvent(potId);
    triggerCallbacks(potEvent, &PotListener::onPotTouchUp);
}

void PotBroadcaster::setLayout(const PotLayout &newLayout)
{
    layout = newLayout;
}

bool PotBroadcaster::isTurnable(uint8_t potId) const
{
    return (!layout.switchOnly || !layout.switchOnly(potId));
}

int PotBroadcaster::potOfKnob(uint8_t knob) const
{
    return (layout.physical ? layout.physical(knob) : knob);
}

void PotBroadcaster::knobChange(uint8_t knob, int16_t relativeChange)
{
    const int potId = potOfKnob(knob);

    if (potId >= 0) {
        potChange((uint8_t)potId, relativeChange);
    }
}

void PotBroadcaster::knobTouchDown(uint8_t knob)
{
    const int potId = potOfKnob(knob);

    if (knob < sizeof(touchedAs)) {
        touchedAs[knob] = (potId >= 0) ? (uint8_t)(potId + 1) : 0;
    }
    if (potId >= 0) {
        potTouchDown((uint8_t)potId);
    }
}

void PotBroadcaster::knobTouchUp(uint8_t knob)
{
    int potId = potOfKnob(knob);

    if (knob < sizeof(touchedAs)) {
        potId = (int)touchedAs[knob] - 1;
        touchedAs[knob] = 0;
    }
    if (potId >= 0) {
        potTouchUp((uint8_t)potId);
    }
}

bool PotBroadcaster::hasListener(const PotListener *listener) const
{
    return (listeners.count(const_cast<PotListener *>(listener)) > 0);
}

void PotBroadcaster::stopPropagation(void)
{
    propagationStopped = true;
}

void PotBroadcaster::triggerCallbacks(PotEvent &potEvent, plFunction function)
{
    /* A callback may close a window or switch a page, and with it delete
     * listeners still to be walked, the one called among them: a knob lifted
     * over a tile of the page selection chooses the page and closes the
     * selection from its onPotTouchUp, deleting the tile's button and its
     * siblings. The walk used to read the button again afterwards (to reset
     * its step count) and went on in the live map.
     *
     * So: the event goes to the listeners registered when it came, each one
     * looked up again before it is called; nothing a callback may have
     * deleted is touched after it; and, as before, a listener removed during
     * the dispatch ends it (it used to be there for the map iterator, it
     * stays as the behaviour). */
    Window *originatingWindow = System::windowManager.getActiveWindow();
    const std::vector<std::pair<PotListener *, uint32_t>> registered(
        listeners.begin(), listeners.end());
    const uint32_t removalsAtStart = removals;

    propagationStopped = false;

    for (const auto &entry : registered) {
        PotListener *listener = entry.first;

        if (propagationStopped || (removals != removalsAtStart)) {
            break;
        }
        if (!isRegistered(listener, entry.second)) {
            continue;
        }

        if (listener->listensToPot(potEvent.getPotId())) {
            Component *eventComponent = static_cast<Component *>(listener);
            potEvent.setEventCompoment(eventComponent);

            /* Every listener is scaled, including one that never declared a
             * range: what arrives here is raw phase counts, which mean nothing
             * to anything downstream. A listener with no range of its own is
             * read as an encoder - one step per detent of travel. */
            potEvent.setAcceleratedChange(
                listener->computeRate(potEvent.getRelativeChange(),
                                      potEvent.getPotId()));

            if ((eventComponent->getWindow() == originatingWindow)
                || eventComponent->isWindow()) {
                for (Component *c = eventComponent; c;
                     c = c->getParentComponent()) {
                    if (PotListener *pl = dynamic_cast<PotListener *>(c)) {
                        /* Before the callback, which may delete pl. Nothing
                         * the callback does reads the step count. */
                        if (function == &PotListener::onPotTouchUp) {
                            pl->resetStepCount();
                        }

                        const uint32_t destroyedBefore =
                            Component::getDestroyedCount();

                        (pl->*function)(potEvent);

                        if (Component::getDestroyedCount() != destroyedBefore) {
                            /* c and its parents may be gone; the removal
                             * that came with it ends the dispatch */
                            break;
                        }
                    }

                    if (originatingWindow
                        != System::windowManager.getActiveWindow()) {
                        break;
                    }
                    if (propagationStopped || (removals != removalsAtStart)) {
                        break;
                    }
                }
            }
        }
    }
}
