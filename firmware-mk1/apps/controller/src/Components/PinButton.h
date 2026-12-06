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
 * @file PinButton.h
 *
 * @brief The PIN PRESET button (UG p33-34, p71-73): dark while the preset on
 * screen is not pinned, blue with a light grey outline while it is. It
 * reads the state when it paints, so whatever pinned the preset - this
 * button, the togglePinPreset command, the control port - shows.
 */

#pragma once

#include "ActionButton.h"

class PinButton : public ActionButton
{
public:
    PinButton();
    virtual ~PinButton() = default;

    void paint(Graphics &g) override;

    static constexpr uint32_t offColour = 0x262626;
    static constexpr uint32_t onColour = 0x1550A8;
    static constexpr uint32_t outlineColour = 0xB0B0B0;
};
