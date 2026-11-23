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

#include "MacroControl.h"
#include "ControlMetrics.h"
#include "LookAndFeel.h"

#include <stdio.h>

MacroControl::MacroControl(PerformanceReference &newReference,
                           std::function<void(void)> newOnChange)
    : reference(newReference), onChange(newOnChange)
{
    setName(reference.name.c_str());
}

void MacroControl::setMacroValue(int16_t newValue)
{
    newValue = constrain(newValue, 0, 127);
    if (newValue == reference.macroValue) {
        return;
    }
    reference.macroValue = newValue;
    repaint();
    if (onChange) {
        onChange();
    }
}

void MacroControl::onPotChange(const PotEvent &potEvent)
{
    if (int16_t delta = potEvent.getAcceleratedChange()) {
        setMacroValue(reference.macroValue + delta);
    }
}

void MacroControl::onTouchDown(const TouchEvent &touchEvent)
{
    previousScreenX = touchEvent.getScreenX();
}

void MacroControl::onTouchMove(const TouchEvent &touchEvent)
{
    const int16_t delta = touchEvent.getScreenX() - previousScreenX;
    const float step = getWidth() / 127.0f;

    if ((delta >= step) || (delta <= -step)) {
        previousScreenX = touchEvent.getScreenX();
        setMacroValue(reference.macroValue + (int16_t)(delta / step));
    }
}

void MacroControl::paint(Graphics &g)
{
    constexpr uint16_t barHeight = 28;
    const uint16_t fill = (uint16_t)((uint32_t)getWidth() * reference.macroValue / 127);
    const uint16_t white = Colours888::toRGB565(colour);
    char text[8];

    g.fillAll(LookAndFeel::backgroundColour);
    g.setColour(Colours888::toRGB565(0x3A3A3A));
    g.fillRect(0, 0, getWidth(), barHeight);
    g.setColour(white);
    if (fill > 0) {
        g.fillRect(0, 0, fill, barHeight);
    }
    snprintf(text, sizeof(text), "%d", reference.macroValue);
    /* black over the white part, white over the track */
    g.user().printTextSplit(0, 4, text, getWidth() - 8, TextAlign::right, 0, fill,
                            Colours565::black, white, white, Colours565::black,
                            TextSize::medium);
    g.user().printText(0,
                       getHeight() - controlMetrics.nameInset,
                       reference.name.c_str(),
                       getWidth(),
                       TextAlign::center,
                       Colours565::white,
                       TextSize::medium);
}
