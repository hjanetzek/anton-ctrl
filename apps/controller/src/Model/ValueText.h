/**
 * @file ValueText.h
 *
 * @brief A value as the panel shows it, as text (docs/surface-link.md 6c).
 *
 * What the 7E 0D event's "text" and the page view's (01 52) carry, so a host
 * never has to reimplement a formatter or look an overlay up itself.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

class ControlValue;

/**
 * @brief The text of a value at a MIDI value.
 *
 * A list: the formatter's output, the override text, or the overlay item's
 * label, in the order a list paints them. Anything else: the overlay item
 * whose value is the display value, the formatter's output, the override
 * text, or the display value as a number, in the order a fader paints them.
 * The formatter is run for the value asked about, not read from the label it
 * left behind at the last repaint, which can be up to 25 ms old.
 *
 * @param midiValue the MIDI value, or MIDI_VALUE_DO_NOT_SEND for one not set
 *        (the default display value is shown then)
 */
void formatValueText(const ControlValue &value,
                     uint16_t midiValue,
                     char *out,
                     size_t size);

/** @brief Appends @p text to @p out as a JSON string (quoted, escaped, the
 *  7-bit printable characters only); false when it did not fit. */
bool appendJsonString(char *out, size_t size, const char *text);
