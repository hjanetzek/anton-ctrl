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

/**
 * @brief The knobs of the preset on screen, as the application sees them.
 *
 * physical: the pot (0-11) a hardware knob (0-11) is in the preset's own
 * numbering, or -1 for none; switchOnly: a pot that hears no turn and no
 * touch (only a press, PotBroadcaster::potSwitch). Both may be null: every
 * knob is its own pot and turns. The controller sets them for the
 * Electra One Mini's presets (Model/MiniLayout.h).
 */
struct PotLayout {
    int (*physical)(uint8_t knob) = nullptr;
    bool (*switchOnly)(uint8_t potId) = nullptr;
};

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

    /** @brief A hardware knob's events (the knob tasks): through the layout's
     *  physical map to the pot it is, then as potChange and the touches. */
    void knobChange(uint8_t knob, int16_t relativeChange);
    void knobTouchDown(uint8_t knob);
    void knobTouchUp(uint8_t knob);
    /** @brief The pot a hardware knob is now (the layout's map), or -1. */
    int potOfKnob(uint8_t knob) const;

    void setLayout(const PotLayout &newLayout);
    /** @brief Whether the pot hears turns and touches (not a switch only). */
    bool isTurnable(uint8_t potId) const;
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
    PotLayout layout;
    /* the pot each knob's touch went down on (+1; 0: none), so its release
     * goes there however the layout changed meanwhile */
    uint8_t touchedAs[16] = {};
};
