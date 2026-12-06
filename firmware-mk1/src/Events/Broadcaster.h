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
 * @file Broadcaster.h
 *
 * @brief A base template class for Broadcasters.
 */

#pragma once

#include <map>
#include <cstdint>
#include "helpers.h"

template <class T>
class Broadcaster
{
public:
    Broadcaster() : lastSerial(0)
    {
    }
    virtual ~Broadcaster() = default;

    void addListener(T *newListener)
    {
        registration(newListener).active = 1; // make active immedia
    }

    void removeListener(T *listenerToRemove)
    {
        listeners.erase(listenerToRemove);
    }

    void suspendListener(T *listenerToSuspend)
    {
        registration(listenerToSuspend).active = 0; // suspend
    }

    void resumeListener(T *listenerToSuspend)
    {
        registration(listenerToSuspend).active = 1; // make active
    }

protected:
    /* Whether the listener is active, and the serial it was registered under:
     * a dispatch that noted a listener can tell it from another one allocated
     * where it was after it was deleted. */
    struct Registration {
        uint8_t active = 0;
        uint32_t serial = 0;
    };

    /* the listener's registration, made when there is none */
    Registration &registration(T *listener)
    {
        Registration &entry = listeners[listener];

        if (entry.serial == 0) {
            entry.serial = ++lastSerial;
        }
        return (entry);
    }

    std::map<T *, Registration> listeners;

private:
    uint32_t lastSerial;
};
