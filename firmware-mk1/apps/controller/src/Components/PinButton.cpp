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

#include "PinButton.h"
#include "Model/PresetContexts.h"

PinButton::PinButton()
{
    setName("PIN PRESET");
    setLabel("PIN PRESET");
    setColours(offColour, onColour);
}

void PinButton::paint(Graphics &g)
{
    const bool pinned = presetContexts().foreground().pinned;
    uint16_t backgroundColour = Colours888::toRGB565(pinned ? onColour : offColour);
    const uint16_t radius = getRadius();

    if (isHighlighted()) {
        backgroundColour = Colours565::lighter(backgroundColour, 0.1f);
    }
    g.fillAll(LookAndFeel::backgroundColour);
    g.setColour(backgroundColour);
    g.fillRoundRect(0, 0, getWidth(), getHeight(), radius);
    if (pinned) {
        g.setColour(Colours888::toRGB565(outlineColour));
        g.drawRoundRect(0, 0, getWidth(), getHeight(), radius);
    }
    g.system().printText(0,
                         getHeight() / 2 - 7,
                         getLabel(),
                         TextStyle::smallTransparent,
                         getWidth(),
                         TextAlign::center);
}
