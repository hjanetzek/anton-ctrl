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
 * @file MacroControl.h
 *
 * @brief A performance's multi-reference on the page (UG p69: "a new
 * control"): a white fader 0-127 with the reference's name, driven by its
 * knob or a touch, telling its owner each new value. Its look is not
 * documented [I].
 */

#pragma once

#include "Component.h"
#include "Performance.h"

#include <functional>

class MacroControl : public Component
{
public:
    MacroControl(PerformanceReference &newReference, std::function<void(void)> newOnChange);
    virtual ~MacroControl() = default;

    void paint(Graphics &g) override;
    void onPotChange(const PotEvent &potEvent) override;
    void onTouchDown(const TouchEvent &touchEvent) override;
    void onTouchMove(const TouchEvent &touchEvent) override;

    static constexpr uint32_t colour = 0xFFFFFF;

private:
    void setMacroValue(int16_t newValue);

    PerformanceReference &reference;
    std::function<void(void)> onChange;
    int16_t previousScreenX = 0;
};
