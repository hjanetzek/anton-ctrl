/**
 * @file ValueText.cpp
 *
 * @brief See ValueText.h.
 */

#include "ValueText.h"
#include "Control.h"
#include "ControlValue.h"
#include "Preset.h"
#include "luaExtension.h"
#include "luaHooks.h"
#include "helpers.h"

#include <stdio.h>
#include <string.h>

/* The formatter's text for a display value, or false when it has none or
 * gave none: as ControlValue::callFormatter() runs it, without setting the
 * label. */
static bool runValueFormatter(const ControlValue &value,
                              int16_t displayValue,
                              char *out,
                              size_t size)
{
    lua_State *L = value.getLuaState();

    if (!value.isFormatterAssigned() || (L == nullptr)) {
        return (false);
    }

    const std::string formatter = value.getFormatter();

    if (formatter.empty()) {
        return (false);
    }

    char formatted[ControlValue::MaxLabelLength + 1] = {};

    runFormatter(L,
                 formatter.c_str(),
                 &value,
                 displayValue,
                 formatted,
                 ControlValue::MaxLabelLength);

    if (formatted[0] == '\0') {
        return (false);
    }
    copyString(out, formatted, size - 1);
    return (true);
}

static bool overrideText(const ControlValue &value, char *out, size_t size)
{
    if (!value.isLabelSet()) {
        return (false);
    }
    copyString(out, value.getLabel(), size - 1);
    return (true);
}

void formatValueText(const ControlValue &value,
                     uint16_t midiValue,
                     char *out,
                     size_t size)
{
    if (size == 0) {
        return;
    }
    out[0] = '\0';

    const Control *control = value.getControl();
    const int16_t displayValue = (midiValue == MIDI_VALUE_DO_NOT_SEND)
                                     ? value.getDefault()
                                     : value.translateMidiValue(midiValue);
    const Overlay *overlay = value.getOverlay();

    if (control && (control->getType() == Control::Type::List)) {
        if (runValueFormatter(value, displayValue, out, size)
            || overrideText(value, out, size)) {
            return;
        }
        if (overlay && (displayValue >= 0)
            && (displayValue < (int16_t)overlay->getNumItems())) {
            ListDataItem item = overlay->getByIndex(displayValue);

            if (!item.isLabelEmpty()) {
                copyString(out, item.getLabel(), size - 1);
                return;
            }
        }
        snprintf(out, size, "%d", displayValue);
        return;
    }

    if (overlay) {
        ListDataItem item = overlay->getByValue(displayValue);

        if (!item.isLabelEmpty()) {
            copyString(out, item.getLabel(), size - 1);
            return;
        }
    }
    if (runValueFormatter(value, displayValue, out, size)
        || overrideText(value, out, size)) {
        return;
    }
    snprintf(out, size, "%d", displayValue);
}

bool appendJsonString(char *out, size_t size, const char *text)
{
    size_t length = strlen(out);

    if (length + 2 >= size) {
        return (false);
    }
    out[length++] = '"';

    for (const char *c = text ? text : ""; *c; c++) {
        const uint8_t ch = (uint8_t)*c;

        if ((ch < 0x20) || (ch >= 0x7F)) {
            continue;
        }
        if ((ch == '"') || (ch == '\\')) {
            if (length + 3 >= size) {
                return (false);
            }
            out[length++] = '\\';
        }
        if (length + 2 >= size) {
            return (false);
        }
        out[length++] = (char)ch;
    }
    out[length++] = '"';
    out[length] = '\0';
    return (true);
}
