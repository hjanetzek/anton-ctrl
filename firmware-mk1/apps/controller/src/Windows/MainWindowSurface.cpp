/**
 * @file MainWindowSurface.cpp
 *
 * @brief The generic provider's side of the main window (docs/surface-link.md
 *        6c): the page view (01 52), the active value of a control (14 56,
 *        Control:getActiveValueId/setActiveValueId) and the page view event
 *        (7E 62, sent from flushSurfaceEvents()).
 */

#include "MainWindow.h"
#include "SurfaceView.h"
#include "ControlComponent.h"
#include "MultiValue.h"
#include "ReplyWriter.h"
#include "ValueText.h"
#include "ElectraCommand.h"
#include "ParameterMap.h"
#include "luaCallbacks.h"
#include "luaHooks.h"
#include "MiniLayout.h"

#include <algorithm>
#include <stdio.h>
#include <string.h>

namespace
{
const char *typeName(Control::Type type)
{
    switch (type) {
        case Control::Type::Fader:
            return ("fader");
        case Control::Type::Vfader:
            return ("vfader");
        case Control::Type::List:
            return ("list");
        case Control::Type::Pad:
            return ("pad");
        case Control::Type::Adsr:
            return ("adsr");
        case Control::Type::Adr:
            return ("adr");
        case Control::Type::Dx7envelope:
            return ("dx7envelope");
        case Control::Type::Knob:
            return ("knob");
        case Control::Type::Relative:
            return ("relative");
        case Control::Type::Custom:
            return ("custom");
        case Control::Type::Ar:
            return ("ar");
        case Control::Type::Adssr:
            return ("adssr");
        case Control::Type::Ahdsr:
            return ("ahdsr");
        case Control::Type::XyPad:
            return ("xypad");
        case Control::Type::TextBox:
            return ("textBox");
        default:
            return ("none");
    }
}

const char *variantName(Control::Variant variant)
{
    switch (variant) {
        case Control::Variant::Thin:
            return ("thin");
        case Control::Variant::ValueOnly:
            return ("valueOnly");
        case Control::Variant::Dial:
            return ("dial");
        case Control::Variant::Checkbox:
            return ("checkbox");
        case Control::Variant::Baseline:
            return ("baseline");
        default:
            return ("default");
    }
}

const char *groupVariantName(Group::Variant variant)
{
    switch (variant) {
        case Group::Variant::Highlighted:
            return ("highlighted");
        case Group::Variant::Buttonlike:
            return ("buttonlike");
        default:
            return ("default");
    }
}

const char *modeName(Control::Mode mode)
{
    switch (mode) {
        case Control::Mode::Momentary:
            return ("momentary");
        case Control::Mode::Toggle:
            return ("toggle");
        case Control::Mode::Unipolar:
            return ("unipolar");
        case Control::Mode::Bipolar:
            return ("bipolar");
        case Control::Mode::Cycle:
            return ("cycle");
        default:
            return ("default");
    }
}

/* The mk2 grid the bounds are laid out on: six columns 167 pixels apart from
 * x 20, six rows 90 apart from y 28 (the gallery's and the editor's slots).
 * A control's cell is the one its top left corner is in, its span how many
 * pitches its size covers, at least one, and never past the grid's edge. */
constexpr int gridColumnPitch = 167;
constexpr int gridRowPitch = 90;
constexpr int gridX = 20;
constexpr int gridY = 28;

int clampTo(int v, int low, int high)
{
    return ((v < low) ? low : ((v > high) ? high : v));
}

int gridColumn(const Rectangle &bounds)
{
    const int x = bounds.getX() - gridX + gridColumnPitch / 2;

    return (clampTo((x < 0) ? 0 : (x / gridColumnPitch), 0, 5) + 1);
}

int gridRow(const Rectangle &bounds)
{
    const int y = bounds.getY() - gridY + gridRowPitch / 2;

    return (clampTo((y < 0) ? 0 : (y / gridRowPitch), 0, 5) + 1);
}

int gridSpan(int size, int pitch, int cell)
{
    const int span = (size + pitch / 2) / pitch;

    return (clampTo(span, 1, 7 - cell));
}

/* a control's or group's cell and span: the mk2 grid's, or a Mini preset's
 * 4 x 2 (row 3: its context buttons; MiniLayout.h) */
MiniLayout::Cell cellOf(const Preset *preset, const Rectangle &bounds)
{
    if (preset->isMini()) {
        return (MiniLayout::cellOf(
            bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight()));
    }

    MiniLayout::Cell cell;

    cell.row = gridRow(bounds);
    cell.column = gridColumn(bounds);
    cell.columns = gridSpan(bounds.getWidth(), gridColumnPitch, cell.column);
    cell.rows = gridSpan(bounds.getHeight(), gridRowPitch, cell.row);
    return (cell);
}

void writeCell(ReplyWriter &out, const MiniLayout::Cell &cell)
{
    out.text("\"cell\":{\"row\":");
    out.number(cell.row);
    out.text(",\"column\":");
    out.number(cell.column);
    out.text("},\"span\":{\"columns\":");
    out.number(cell.columns);
    out.text(",\"rows\":");
    out.number(cell.rows);
    out.text("}");
}

void writeOptionalId(ReplyWriter &out, const char *id)
{
    if (id) {
        out.string(id);
    } else {
        out.text("null");
    }
}

/* "overlay": the detail page shown over the current page (an Anton
 * extension), or null: its page, name, the panel's bounds (Electra One
 * pixels, as the controls'), the cells the panel's controls cover on the
 * page's grid (the top left cell and the span) and the control set whose
 * knobs its controls take */
void writeOverlay(ReplyWriter &out, const SurfaceViewSource &source)
{
    const Preset *preset = source.preset;
    const uint8_t detailPageId = source.detailPageId;

    out.text(",\"overlay\":");
    if (!detailPageId) {
        out.text("null");
        return;
    }
    const Page &page = preset->getPage(detailPageId);
    const Rectangle bounds = preset->getDetailBounds(detailPageId);
    int top = 0, left = 0, bottom = 0, right = 0;
    bool any = false;

    for (const Control &control : preset->controls) {
        if ((control.getPageId() != detailPageId) || !control.isVisible()) {
            continue;
        }
        const MiniLayout::Cell cell = cellOf(preset, control.getBounds());
        const int lastRow = cell.row + cell.rows - 1;
        const int lastColumn = cell.column + cell.columns - 1;
        if (!any) {
            top = cell.row;
            left = cell.column;
            bottom = lastRow;
            right = lastColumn;
            any = true;
        } else {
            top = std::min(top, (int)cell.row);
            left = std::min(left, (int)cell.column);
            bottom = std::max(bottom, lastRow);
            right = std::max(right, lastColumn);
        }
    }
    out.text("{\"page\":");
    out.number(detailPageId);
    out.text(",\"name\":");
    out.string(page.isValid() ? page.getName() : "");
    out.text(",\"bounds\":[");
    out.number(bounds.getX());
    out.text(",");
    out.number(bounds.getY());
    out.text(",");
    out.number(bounds.getWidth());
    out.text(",");
    out.number(bounds.getHeight());
    out.text("],");
    MiniLayout::Cell cell;
    if (any) {
        cell.row = (uint8_t)top;
        cell.column = (uint8_t)left;
        cell.rows = (uint8_t)(bottom - top + 1);
        cell.columns = (uint8_t)(right - left + 1);
    }
    writeCell(out, cell);
    out.text(",\"controlSetId\":");
    out.number(preset->getDetailControlSetId(detailPageId) + 1);
    out.text("}");
}
} // namespace

/* The value a control's knob turns: a multi-value control's handle, or the
 * value of its first input. */
uint8_t MainWindow::activeValueIndex(const Control &control) const
{
    if (MultiValue *mv = dynamic_cast<MultiValue *>(control.getComponent())) {
        return (mv->getActiveSegment());
    }
    if (!control.inputs.empty()) {
        return (control.inputs[0].getValueId());
    }
    return (0);
}

/* What knob potId turns now: a control of the current page and control set,
 * shown, that hears the knob - its first input's, or one of a Custom
 * control's others. The PotBroadcaster's own question, asked of the page's
 * controls in id order rather than of its listeners. */
bool MainWindow::knobTarget(uint8_t potId,
                            const Control *&target,
                            uint8_t &valueIndex) const
{
    /* a detail page shown over the page has the knobs (its window's
     * components listen, on its own control set) */
    const uint8_t detailPageId = preset->getDetailPageId();
    const uint8_t knobPageId = detailPageId ? detailPageId : currentPageId;
    const uint8_t knobSetId =
        detailPageId ? preset->getDetailControlSetId(detailPageId) : currentControlSetId;

    for (const Control &control : preset->controls) {
        if ((control.getPageId() != knobPageId)
            || (control.getControlSetId() != knobSetId)
            || control.values.empty()) {
            continue;
        }

        Component *component = control.getComponent();

        if (!component || !component->isVisible()
            || !PotListener::potBroadcaster.hasListener(component)
            || !component->listensToPot(potId)) {
            continue;
        }

        target = &control;
        valueIndex = activeValueIndex(control);

        if (control.getType() == Control::Type::Custom) {
            for (const auto &input : control.inputs) {
                if (input.getPotId() == potId) {
                    valueIndex = input.getValueId();
                    break;
                }
            }
        }
        if (valueIndex >= control.values.size()) {
            valueIndex = 0;
        }
        return (true);
    }
    return (false);
}

/* A knob's push (a Mini's knobs and context buttons are switches): the
 * control the knob turns now (knobTarget) hears it in its setSwitchCallback,
 * as the knob events' table (type 1 pressed, 3 released). False when no
 * control with a switch callback is on the knob. */
bool MainWindow::switchSurfaceKnob(uint8_t potId, bool pressed)
{
    const Control *target = nullptr;
    uint8_t valueIndex = 0;

    if ((potId >= Preset::MaxNumPots) || !knobTarget(potId, target, valueIndex)
        || !hasSwitchCallback(*target)) {
        return (false);
    }
    runSwitchCallback(*target, potId, pressed);
    return (true);
}

void MainWindow::pageViewChanged(void)
{
    viewEventDue = true;
}

void MainWindow::controlViewChanged(const Control &control)
{
    if ((control.getPageId() == currentPageId)
        || (control.getPageId() == preset->getDetailPageId())) {
        pageViewChanged();
    }
}

bool MainWindow::setActiveValue(uint16_t controlId, const char *valueId)
{
    const Control &control = preset->getControl(controlId);

    if (!control.isValid() || !valueId
        || ((control.getPageId() != currentPageId)
            && (control.getPageId() != preset->getDetailPageId()))) {
        return (false);
    }

    int index = -1;

    for (uint8_t i = 0; i < control.values.size(); i++) {
        if (strcmp(control.translateValueId(i), valueId) == 0) {
            index = i;
            break;
        }
    }
    if (index < 0) {
        return (false);
    }

    MultiValue *mv = dynamic_cast<MultiValue *>(control.getComponent());

    if (!mv) {
        /* one knob, one value: only that one is the active one */
        return (index == activeValueIndex(control));
    }
    if (!mv->hasHandle(index)) {
        return (false);
    }
    if (mv->getActiveSegment() != index) {
        mv->setActiveSegment(index);
        mv->repaint();
        pageViewChanged();
    }
    return (true);
}

bool MainWindow::stepActiveValue(uint16_t controlId, int8_t direction)
{
    const Control &control = preset->getControl(controlId);

    if (!control.isValid()
        || ((control.getPageId() != currentPageId)
            && (control.getPageId() != preset->getDetailPageId()))) {
        return (false);
    }

    Component *component = control.getComponent();

    if (!dynamic_cast<MultiValue *>(component)) {
        return (false);
    }
    if (direction > 0) {
        switchToNextHandle(component);
    } else {
        switchToPreviousHandle(component);
    }
    return (true);
}

const char *MainWindow::getActiveValueId(uint16_t controlId)
{
    const Control &control = preset->getControl(controlId);

    if (!control.isValid() || control.values.empty()) {
        return (nullptr);
    }

    const uint8_t index = activeValueIndex(control);

    return (control.translateValueId(
        (index < control.values.size()) ? index : 0));
}

/*
 * 01 52: the current page as the firmware has it now, Lua's changes and all.
 * The document, keys in this order:
 *
 *   {"version":1,"projectId":"...","page":{"id":1,"name":"..."},
 *    "controlSetId":1,"row":1,"selectedControlId":0,
 *    "pages":[{"id":1,"name":"VIEW","hidden":false}, ...],
 *    "controls":[{"id":1,"type":"fader","variant":"default","mode":"default",
 *      "name":"R1C1","color":"F49500","visible":true,"controlSetId":1,
 *      "bounds":[20,28,146,56],"cell":{"row":1,"column":1},
 *      "span":{"columns":1,"rows":1},
 *      "inputs":[{"potId":1,"valueId":"value"}],"activeValueId":"value",
 *      "values":[{"id":"value","min":0,"max":127,"default":0,"value":0,
 *        "midiValue":null,"text":"0","message":{"deviceId":1,"type":"cc7",
 *        "parameterNumber":11},"items":[{"value":0,"label":"Off"}]}]}],
 *    "knobs":[{"potId":1,"controlId":1,"valueId":"value"},
 *             {"potId":2,"controlId":null,"valueId":null}, ...],
 *    "grid":{"columns":6,"rows":6,"device":"mk2"},"buttons":[]}
 *
 * controlSetId and potId count from 1 as the preset does; "items" only for a
 * value with an overlay; "knobs" is the twelve knobs of the active control
 * set. Written a piece at a time, as 01 41.
 *
 * Each control ends with "custom" (a Custom control), "hasPaint" (it has
 * a Lua paint callback: a widget libanton's users draw),
 * "hasPotCallback" (its script gave it setPotCallback or
 * setPotTouchCallback: knob events reach it, anton_pot_control) and
 * "hasTouchCallback" (setTouchCallback: anton_touch_control),
 * "hasSwitchCallback" (setSwitchCallback: anton_switch_pot) and "button".
 * A Mini preset (Preset::isMini, MiniLayout.h): "cell" and "span" in the
 * Mini's 4 x 2 (row 3 its context buttons, a control there "button" 1-4,
 * 0 elsewhere), "grid" {"columns":4,"rows":2,"device":"mini"} and
 * "buttons" the four context buttons [{"slot","controlId","potId"}]; its
 * potIds are the Mini's (9-12 the buttons).
 * pageId: the page to show (libanton's page views), 0 for the
 * current one; for another page "knobs" names no control (the knobs belong
 * to the page on screen).
 */
void MainWindow::sendPageView(uint8_t port, uint8_t pageId)
{
    SurfaceViewSource source;

    source.preset = preset;
    source.map = &foregroundMap();
    source.currentPageId = currentPageId;
    source.currentControlSetId = currentControlSetId;
    source.row = getRow();
    source.selectedControlId = selectedControlId;
    source.detailPageId = preset->getDetailPageId();
    source.activeValueIndex = [this](const Control &control) {
        return (activeValueIndex(control));
    };
    source.knobTarget = [this](uint8_t potId, const Control *&target, uint8_t &valueIndex) {
        return (knobTarget(potId, target, valueIndex));
    };
    writeSurfaceView(port, pageId, source);
}

/* The document of 01 52 (above) from a source: the window's, or a preset in
 * the background's (libanton, host/bsp/hostsurface.cpp). */
void writeSurfaceView(uint8_t port, uint8_t pageId, const SurfaceViewSource &source)
{
    const Preset *preset = source.preset;
    ParameterMap &map = *source.map;
    const uint8_t currentPageId = source.currentPageId;
    const uint8_t currentControlSetId = source.currentControlSetId;
    auto activeValueId = [&source](const Control &control) -> const char * {
        if (control.values.empty()) {
            return (nullptr);
        }
        const uint8_t index = source.activeValueIndex(control);
        return (control.translateValueId((index < control.values.size()) ? index : 0));
    };
    ReplyWriter out(port);
    const uint8_t header[] = { 0xF0, 0x00, 0x21, 0x45, 0x01,
                               (uint8_t)ElectraCommand::Object::SurfaceView };
    const uint8_t viewPageId = pageId ? pageId : currentPageId;
    /* the page whose controls the knobs turn: a detail page shown over the
     * current page, else the current page */
    const uint8_t knobPageId = source.detailPageId ? source.detailPageId : currentPageId;
    const bool onScreen = (viewPageId == knobPageId);
    const Page &page = preset->getPage(viewPageId);

    out.bytes(header, sizeof(header));
    out.text("{\"version\":1,\"projectId\":");
    out.string(preset->getProjectId());
    out.text(",\"page\":{\"id\":");
    out.number(viewPageId);
    out.text(",\"name\":");
    out.string(page.isValid() ? page.getName() : "");
    out.text("},\"controlSetId\":");
    out.number(currentControlSetId + 1);
    out.text(",\"row\":");
    out.number(source.row);
    out.text(",\"selectedControlId\":");
    out.number(source.selectedControlId);
    out.text(",\"pages\":[");

    bool firstPage = true;

    /* the preset's pages, in id order (the map's), without getPage()'s
     * complaint about a page that is not there */
    for (const auto &entry : preset->pages) {
        const uint8_t pageId = entry.first;
        const Page &listed = entry.second;

        if (!listed.isValid()) {
            continue;
        }
        out.text(firstPage ? "{\"id\":" : ",{\"id\":");
        firstPage = false;
        out.number(pageId);
        out.text(",\"name\":");
        out.string(listed.getName());
        out.text(listed.isHidden() ? ",\"hidden\":true" : ",\"hidden\":false");
        out.text(listed.isDetail() ? ",\"detail\":true}" : "}");
    }
    out.text("]");
    out.text(",\"controls\":[");

    bool firstControl = true;

    for (const Control &control : preset->controls) {
        if (control.getPageId() != viewPageId) {
            continue;
        }

        const Rectangle bounds = control.getBounds();
        const MiniLayout::Cell cell = cellOf(preset, bounds);
        char colour[8];

        snprintf(colour,
                 sizeof(colour),
                 "%06lX",
                 (unsigned long)(control.getColour() & 0xFFFFFF));

        out.text(firstControl ? "{" : ",{");
        firstControl = false;
        out.text("\"id\":");
        out.number(control.getId());
        out.text(",\"type\":");
        out.string(typeName(control.getType()));
        out.text(",\"variant\":");
        out.string(variantName(control.getVariant()));
        out.text(",\"mode\":");
        out.string(modeName(control.getMode()));
        out.text(",\"name\":");
        out.string(control.getName());
        out.text(",\"color\":");
        out.string(colour);
        out.text(control.isVisible() ? ",\"visible\":true" : ",\"visible\":false");
        out.text(",\"controlSetId\":");
        out.number(control.getControlSetId() + 1);
        out.text(",\"bounds\":[");
        out.number(bounds.getX());
        out.text(",");
        out.number(bounds.getY());
        out.text(",");
        out.number(bounds.getWidth());
        out.text(",");
        out.number(bounds.getHeight());
        out.text("],");
        writeCell(out, cell);
        out.text(",\"inputs\":[");

        bool firstInput = true;

        for (const auto &input : control.inputs) {
            out.text(firstInput ? "{\"potId\":" : ",{\"potId\":");
            firstInput = false;
            out.number(input.getPotId() + 1);
            out.text(",\"valueId\":");
            out.string(control.translateValueId(input.getValueId()));
            out.text("}");
        }
        out.text("],\"activeValueId\":");
        writeOptionalId(out, activeValueId(control));
        out.text(",\"values\":[");

        for (uint8_t i = 0; i < control.values.size(); i++) {
            const ControlValue &value = control.values[i];
            const Message &message = value.message;
            const uint16_t midiValue =
                map.getValue(message.getDeviceId(),
                             message.getType(),
                             message.getParameterNumber());
            const bool set = (midiValue != MIDI_VALUE_DO_NOT_SEND);
            char text[ControlValue::MaxLabelLength + 1];

            formatValueText(value, midiValue, text, sizeof(text));

            out.text((i == 0) ? "{\"id\":" : ",{\"id\":");
            out.string(control.translateValueId(i));
            out.text(",\"min\":");
            out.number(value.getMin());
            out.text(",\"max\":");
            out.number(value.getMax());
            out.text(",\"default\":");
            out.number(value.getDefault());
            out.text(",\"value\":");
            out.number(set ? value.translateMidiValue(midiValue)
                           : value.getDefault());
            out.text(",\"midiValue\":");
            if (set) {
                out.number(midiValue);
            } else {
                out.text("null");
            }
            out.text(",\"text\":");
            out.string(text);
            out.text(",\"message\":{\"deviceId\":");
            out.number(message.getDeviceId());
            out.text(",\"type\":");
            out.string(Message::translateType(message.getType()));
            out.text(",\"parameterNumber\":");
            out.number(message.getParameterNumber());
            out.text("}");

            if (const Overlay *overlay = value.getOverlay()) {
                out.text(",\"items\":[");
                for (uint16_t n = 0; n < overlay->getNumItems(); n++) {
                    ListDataItem item = overlay->getByIndex(n);

                    out.text((n == 0) ? "{\"value\":" : ",{\"value\":");
                    out.number(item.getValue());
                    out.text(",\"label\":");
                    out.string(item.isLabelEmpty() ? "" : item.getLabel());
                    out.text("}");
                }
                out.text("]");
            }
            out.text("}");
        }
        out.text("]");
        out.text((control.getType() == Control::Type::Custom) ? ",\"custom\":true"
                                                               : ",\"custom\":false");
        out.text(hasPaintCallback(control) ? ",\"hasPaint\":true" : ",\"hasPaint\":false");
        out.text((hasPotCallback(control) || hasPotTouchCallback(control))
                     ? ",\"hasPotCallback\":true"
                     : ",\"hasPotCallback\":false");
        out.text(hasTouchCallback(control) ? ",\"hasTouchCallback\":true"
                                           : ",\"hasTouchCallback\":false");
        out.text(hasSwitchCallback(control) ? ",\"hasSwitchCallback\":true"
                                            : ",\"hasSwitchCallback\":false");
        out.text(",\"button\":");
        out.number((preset->isMini() && cell.row == 3) ? cell.column : 0);
        out.text("}");
    }

    /* the page's groups (the labelled frames), as the firmware has them now:
     * Lua's group:setLabel, setColor, setVisible, setBounds, setSlot, the
     * spans and setVariant included; cell and span as a control's */
    out.text("],\"groups\":[");

    bool firstGroup = true;

    for (const auto &entry : preset->groups) {
        const Group &group = entry.second;

        if (!group.isValid() || group.getPageId() != viewPageId) {
            continue;
        }

        const Rectangle bounds = group.getBounds();
        const MiniLayout::Cell cell = cellOf(preset, bounds);
        char colour[8];

        snprintf(colour,
                 sizeof(colour),
                 "%06lX",
                 (unsigned long)(group.getColour() & 0xFFFFFF));

        out.text(firstGroup ? "{\"id\":" : ",{\"id\":");
        firstGroup = false;
        out.number(group.getId());
        out.text(",\"name\":");
        out.string(group.getLabel());
        out.text(",\"color\":");
        out.string(colour);
        out.text(",\"variant\":");
        out.string(groupVariantName(group.getVariant()));
        out.text(group.isVisible() ? ",\"visible\":true" : ",\"visible\":false");
        out.text(",\"bounds\":[");
        out.number(bounds.getX());
        out.text(",");
        out.number(bounds.getY());
        out.text(",");
        out.number(bounds.getWidth());
        out.text(",");
        out.number(bounds.getHeight());
        out.text("],");
        writeCell(out, cell);
        out.text("}");
    }

    out.text("],\"knobs\":[");
    for (uint8_t potId = 0; potId < Preset::MaxNumPots; potId++) {
        const Control *target = nullptr;
        uint8_t valueIndex = 0;

        out.text((potId == 0) ? "{\"potId\":" : ",{\"potId\":");
        out.number(potId + 1);
        if (onScreen && source.knobTarget && source.knobTarget(potId, target, valueIndex)) {
            out.text(",\"controlId\":");
            out.number(target->getId());
            out.text(",\"valueId\":");
            out.string(target->translateValueId(valueIndex));
            out.text("}");
        } else {
            out.text(",\"controlId\":null,\"valueId\":null}");
        }
    }
    out.text("]");

    /* the grid the cells are in, and a Mini preset's context buttons: the
     * control in each (a shown one before a hidden one, then in id order)
     * and the switch-only pot that presses it */
    if (preset->isMini()) {
        out.text(",\"grid\":{\"columns\":4,\"rows\":2,\"device\":\"mini\"},\"buttons\":[");
        for (uint8_t slot = 1; slot <= MiniLayout::NumButtons; slot++) {
            const Control *found = nullptr;

            for (const Control &control : preset->controls) {
                if ((control.getPageId() != viewPageId)
                    || (cellOf(preset, control.getBounds()).row != 3)
                    || (cellOf(preset, control.getBounds()).column != slot)) {
                    continue;
                }
                if (!found || (control.isVisible() && !found->isVisible())) {
                    found = &control;
                }
            }
            out.text((slot == 1) ? "{\"slot\":" : ",{\"slot\":");
            out.number(slot);
            out.text(",\"controlId\":");
            if (found) {
                out.number(found->getId());
            } else {
                out.text("null");
            }
            out.text(",\"potId\":");
            out.number(MiniLayout::FirstButtonPot + slot);
            out.text("}");
        }
        out.text("]");
    } else {
        out.text(",\"grid\":{\"columns\":6,\"rows\":6,\"device\":\"mk2\"},\"buttons\":[]");
    }
    writeOverlay(out, source);
    out.text("}");

    const uint8_t end = 0xF7;

    out.bytes(&end, 1);
    out.flush();
}

/*
 * 14 55: a value set from the surface. The knob's own path from the display
 * value on - the parameter map and its onChange, so the MIDI goes out, the
 * value's function and formatter run at the next repaint pass, the Lua
 * callbacks and 7E 63 follow - as a turn on the panel (Origin::internal).
 * A relative value, and a relative control, have no value to set, only
 * steps to send.
 */
bool MainWindow::changeSurfaceValue(uint16_t controlId,
                                    const char *valueId,
                                    SurfaceValueChange change,
                                    int32_t amount)
{
    const Control &control = preset->getControl(controlId);

    if (!control.isValid() || control.values.empty()) {
        return (false);
    }
    return (applySurfaceValueChange(
        foregroundMap(), control, activeValueIndex(control), valueId, change, amount));
}

/* What 14 55 does to a value of a control (above) in a map: the window's,
 * or a preset in the background's (host/bsp/hostsurface.cpp). activeIndex:
 * the value valueId nullptr means. */
bool applySurfaceValueChange(ParameterMap &map,
                             const Control &control,
                             uint8_t activeIndex,
                             const char *valueId,
                             MainDelegate::SurfaceValueChange change,
                             int32_t amount)
{
    using SurfaceValueChange = MainDelegate::SurfaceValueChange;

    if (!control.isValid() || control.values.empty()) {
        return (false);
    }

    uint8_t index = activeIndex;
    if (valueId) {
        bool found = false;

        for (uint8_t i = 0; i < control.values.size(); i++) {
            if (strcmp(control.translateValueId(i), valueId) == 0) {
                index = i;
                found = true;
                break;
            }
        }
        if (!found) {
            return (false);
        }
    }
    if (index >= control.values.size()) {
        return (false);
    }

    const ControlValue &cv = control.values[index];
    const Message &message = cv.message;
    const Message::Type type = message.getType();

    if ((type == Message::Type::relcc) || cv.isRelative()) {
        if ((change != SurfaceValueChange::step) || (amount == 0)) {
            return (false);
        }

        const int16_t steps = (int16_t)clampTo(amount, -63, 63);

        map.setRelative(
            message.getDeviceId(),
            type,
            message.getParameterNumber(),
            ControlComponent::calculateRelativeMidiValue(
                cv.calculateRelativeDelta(steps), cv),
            Origin::internal);
        return (true);
    }

    if (control.getType() == Control::Type::Relative) {
        /* a relative control with an absolute message sends a step as the
         * value, as its knob does (RelativeControl::onPotChange) */
        if ((change != SurfaceValueChange::step) || (amount == 0)) {
            return (false);
        }

        const int16_t steps = (int16_t)clampTo(amount, -63, 63);

        map.setValue(
            message.getDeviceId(),
            type,
            message.getParameterNumber(),
            ControlComponent::calculateAbsoluteMidiValue(
                cv.isAccelerated() ? steps : ControlValue::sign(steps), cv),
            Origin::internal);
        return (true);
    }

    int32_t displayValue;

    if (change == SurfaceValueChange::reset) {
        displayValue = cv.getDefault();
    } else if (change == SurfaceValueChange::step) {
        const int16_t steps = (int16_t)clampTo(amount, -16383, 16383);

        if (control.getType() == Control::Type::List) {
            /* an item at a time, as a list's knob steps */
            const uint16_t live =
                map.getValue(message.getDeviceId(),
                                      type,
                                      message.getParameterNumber());
            const int32_t current = (live == MIDI_VALUE_DO_NOT_SEND)
                                        ? cv.getDefault()
                                        : cv.translateMidiValue(live);

            displayValue = current + steps;
        } else {
            displayValue = cv.turnedValue(cv.getDefault(), steps);
        }
    } else if (control.getType() == Control::Type::List) {
        /* a list is set by an item's value, the one its message sends */
        const Overlay *overlay = cv.getOverlay();

        if (!overlay) {
            return (false);
        }
        displayValue = overlay->getIndexByValue((int16_t)clampTo(amount, -32768, 32767));
        if (displayValue < 0) {
            return (false);
        }
    } else {
        displayValue = amount;
    }

    if (control.getType() == Control::Type::List) {
        /* a list's display value is an item's index */
        const Overlay *overlay = cv.getOverlay();

        if (!overlay || (overlay->getNumItems() == 0)) {
            return (false);
        }
        displayValue = clampTo(displayValue, 0, overlay->getMaxIndex());
    } else {
        displayValue = clampTo(displayValue, cv.getMin(), cv.getMax());
    }

    map.setValue(message.getDeviceId(),
                          type,
                          message.getParameterNumber(),
                          cv.translateValue((int16_t)displayValue),
                          Origin::internal);
    return (true);
}
