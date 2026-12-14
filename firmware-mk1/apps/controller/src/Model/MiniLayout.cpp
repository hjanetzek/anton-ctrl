/**
 * @file MiniLayout.cpp
 *
 * @brief See MiniLayout.h.
 */

#include "MiniLayout.h"
#include "Preset.h"
#include "PresetContexts.h"
#include "PotListener.h"

namespace
{
/* the Mini's pixels on this screen (tools/eproj_convert.py's scale) and back */
int toMiniX(int x)
{
    return ((x * 800 + 512) / 1024);
}

int toMiniY(int y)
{
    return ((y * 440 + 282) / 565);
}

int clampTo(int v, int low, int high)
{
    return ((v < low) ? low : ((v > high) ? high : v));
}

/* the cell a size covers: at least one, never past the edge */
int spanOf(int size, int pitch, int cell, int cells)
{
    return (clampTo((size + pitch / 2) / pitch, 1, cells + 1 - cell));
}

/* the context button row: below the lower row's controls (y 198 + 122) and
 * the label band over the buttons (y 338), in the Mini's pixels */
constexpr int buttonRowY = 330;

const Preset *foregroundPreset(void)
{
    const Preset *preset = presetContexts().foreground().preset;

    return ((preset && preset->isValid()) ? preset : nullptr);
}

int knobPot(uint8_t knob)
{
    const Preset *preset = foregroundPreset();

    if (!preset || !preset->isMini()) {
        return (knob);
    }

    const int potId = MiniLayout::potOfKnob(knob);

    return ((potId < 0 || MiniLayout::isButtonPot((uint8_t)potId)) ? -1 : potId);
}

bool switchOnly(uint8_t potId)
{
    return (MiniLayout::isSwitchOnly(foregroundPreset(), potId));
}
} // namespace

namespace MiniLayout
{
/* Controls 175 x 122 at x 20 + 196 c, y 36 + 162 r, labels at y 14 + 162 r
 * (the cell of the controls under them), the buttons 117 x 51 at
 * x 277 + 130 c, y 363 (with the label band over them, y 338): a cell is
 * the one the top left corner is nearest */
Cell cellOf(int16_t x, int16_t y, uint16_t width, uint16_t height)
{
    Cell cell;
    const int mx = toMiniX(x), my = toMiniY(y);
    const int mw = toMiniX(width), mh = toMiniY(height);

    if (my >= buttonRowY) {
        cell.row = 3;
        cell.column = clampTo((mx - 277 + 65 < 0) ? 0 : (mx - 277 + 65) / 130, 0, 3) + 1;
        cell.columns = spanOf(mw, 130, cell.column, 4);
        cell.rows = 1;
        return (cell);
    }
    cell.column = clampTo((mx - 20 + 98 < 0) ? 0 : (mx - 20 + 98) / 196, 0, 3) + 1;
    cell.row = clampTo((my - 36 + 81 < 0) ? 0 : (my - 36 + 81) / 162, 0, 1) + 1;
    cell.columns = spanOf(mw, 196, cell.column, 4);
    cell.rows = spanOf(mh, 162, cell.row, 2);
    return (cell);
}

int potOfKnob(uint8_t knob)
{
    static const int8_t pots[12] = { 0, 1, 2, 3, 8, 9, 4, 5, 6, 7, 10, 11 };

    return ((knob < 12) ? pots[knob] : -1);
}

bool isSwitchOnly(const Preset *preset, uint8_t potId)
{
    return (preset && preset->isMini() && isButtonPot(potId));
}

void installKnobLayout(void)
{
    PotLayout layout;

    layout.physical = &knobPot;
    layout.switchOnly = &switchOnly;
    PotListener::potBroadcaster.setLayout(layout);
}
} // namespace MiniLayout
