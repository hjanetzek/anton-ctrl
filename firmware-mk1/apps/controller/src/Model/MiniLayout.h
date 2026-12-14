/**
 * @file MiniLayout.h
 *
 * @brief The Electra One Mini's presets on this firmware (docs/mini-plan.md).
 *
 * A preset whose "targetDevice" is "mini" (Preset::isMini) keeps the Mini's
 * own pot numbers: 1-4 the upper row of knobs, 5-8 the lower row, 9-12 the
 * four context buttons, which are switches only (a press reaches the
 * control's setSwitchCallback; a turn or a touch reaches nothing). Its
 * controls are drawn scaled from the Mini's 800 x 480 onto this screen, so
 * the upper row is where the mk2's first knob row is and the lower row
 * where its second is; the hardware knobs follow that (counted from 1):
 *
 *   knob  1  2  3  4  5  6  7  8  9 10 11 12
 *   pot   1  2  3  4  9 10  5  6  7  8 11 12
 *
 * the knobs the Mini has no knob for (5, 6, 11, 12) being its context
 * buttons, switch-only. Pot numbers here count from zero.
 */
#pragma once

#include <cstdint>

class Preset;

namespace MiniLayout
{
/** the first context button's pot (counted from zero: pot 9) */
constexpr uint8_t FirstButtonPot = 8;
constexpr uint8_t NumButtons = 4;

/** The Mini grid on this screen: the Mini's pixels scaled by 1024/800 x
 *  565/440 (tools/eproj_convert.py), read back as the Mini's cells. */
struct Cell {
    uint8_t row = 1;     /* 1-2 the control rows, 3 the context buttons */
    uint8_t column = 1;  /* 1-4 */
    uint8_t rows = 1;    /* the span */
    uint8_t columns = 1;
};
Cell cellOf(int16_t x, int16_t y, uint16_t width, uint16_t height);

/** the pot a hardware knob (0-11) is for a Mini preset, or -1 */
int potOfKnob(uint8_t knob);

/** a context button's pot (8-11) */
inline bool isButtonPot(uint8_t potId)
{
    return ((potId >= FirstButtonPot) && (potId < FirstButtonPot + NumButtons));
}

/** whether a pot of the preset hears no turn or touch (a Mini's context
 *  button) */
bool isSwitchOnly(const Preset *preset, uint8_t potId);

/** The knobs of the preset on screen (PotBroadcaster::setLayout): the map
 *  above while it is a Mini preset. */
void installKnobLayout(void);
} // namespace MiniLayout
