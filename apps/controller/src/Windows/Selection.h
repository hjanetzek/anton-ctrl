#pragma once

#include "Component.h"
#include "Button.h"
#include "PresetButton.h"

class Selection : public Component
{
public:
    /* presetButtons: the twelve are PresetButtons (a flag for a pinned
     * preset, the preset selection) */
    Selection(uint8_t newActive,
              uint32_t newColour,
              uint32_t newActiveColour,
              bool presetButtons = false);
    virtual ~Selection() = default;

    virtual void paint(Graphics &g) override;
    virtual void resized(void) override;

protected:
    uint8_t active;
    uint32_t colour;
    uint32_t activeColour;
    Button *button[12];
};
