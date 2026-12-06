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
 * @file PotBroadcaster.h
 *
 * @brief A broadcaster of hardware potentiometer events.
 */

#pragma once

#include <map>
#include <cstdint>

class PotListener;
class PotEvent;
class Component;

typedef void (PotListener::*plFunction)(const PotEvent &);

class PotBroadcaster
{
public:
    PotBroadcaster();
    ~PotBroadcaster() = default;

    void addListener(PotListener *newListener);
    void removeListener(PotListener *listenerToRemove);
    void potChange(uint8_t potId, int16_t relativeChange);
    void potTouchDown(uint8_t potId);
    void potTouchUp(uint8_t potId);
    void stopPropagation(void);
    /** @brief Whether @p listener is registered now (hears the knobs). */
    bool hasListener(const PotListener *listener) const;

private:
    void triggerCallbacks(PotEvent &pe, plFunction function);
    bool isRegistered(PotListener *listener, uint32_t serial) const;

    /* each listener with the serial it was registered under */
    std::map<PotListener *, uint32_t> listeners;
    uint32_t lastSerial;
    /* listeners removed so far: a dispatch ends when one goes meanwhile */
    uint32_t removals;
    bool propagationStopped;
};
