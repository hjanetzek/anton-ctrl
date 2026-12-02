/*
 * hostsurface.cpp - the generic provider's operations (docs/surface-link.md
 * 6c) as direct calls, for the zynelectra library (host/lib, hostapi.h):
 * the page view and the page list, a value set or stepped, the active value,
 * a knob turned or touched; what 02 52, 14 53, 14 54, 14 55 and 14 56 do,
 * with the answer handed back instead of sent as SysEx. Firmware thread.
 *
 * Each call names a slot (1-72) and acts on the preset context of that slot
 * (L2: several sources, each a pinned context). The context on screen goes
 * through the window (MainWindow: its components, the knobs' listeners, its
 * row and selection); one in the background through its model, with the
 * same page view writer and value change (Windows/SurfaceView.h) and the
 * view state the window would have kept: its page and control set (its
 * BackgroundDelegate's), and an active value per control kept here.
 */
#include "hostapi.h"
#include "Delegates/MainDelegate.h"
#include "Model/SurfaceOrigin.h"
#include "Model/PresetContexts.h"
#include "Model/Preset.h"
#include "Model/ValueEvents.h"
#include "Model/SubscribedEvents.h"
#include "Model/ParameterMap.h"
#include "Windows/SurfaceView.h"
#include "PotListener.h"

#include <map>
#include <string.h>
#include <string>

/* --- the reply capture (ReplyWriter::flush) --- */

static std::string *capture = nullptr;

bool hostReplyCapture(const uint8_t *data, size_t length)
{
    if (!capture) {
        return (false);
    }
    capture->append((const char *)data, length);
    return (true);
}

namespace
{

/* the context of a slot (1-72) with a preset, or nullptr */
PresetContext *contextWithPreset(int slot)
{
    if ((slot < 1) || (slot > 72)) {
        return (nullptr);
    }
    PresetContext *context =
        presetContexts().find((uint8_t)((slot - 1) / 12), (uint8_t)((slot - 1) % 12));
    if (!context || !context->delegate || !context->preset || !context->preset->isValid()
        || !context->map) {
        return (nullptr);
    }
    return (context);
}

/* on screen: the window has it (its delegate is the window's) */
bool onScreen(const PresetContext &context)
{
    return (&context == &presetContexts().foreground());
}

/* the active values of the controls of the contexts in the background (the
 * window keeps the foreground's in its components): slot -> control ->
 * value index, and the context they belong to */
struct ActiveValues {
    const PresetContext *context = nullptr;
    std::map<uint16_t, uint8_t> values;
};
std::map<int, ActiveValues> activeValues;

std::map<uint16_t, uint8_t> &activeValuesOf(const PresetContext &context)
{
    ActiveValues &entry = activeValues[contextTag(context)];
    if (entry.context != &context) {
        entry.context = &context;
        entry.values.clear();
    }
    return (entry.values);
}

uint8_t backgroundActiveIndex(const PresetContext &context, const Control &control)
{
    const auto &values = activeValuesOf(context);
    auto found = values.find(control.getId());
    uint8_t index = (found != values.end())
                        ? found->second
                        : (control.inputs.empty() ? 0 : control.inputs[0].getValueId());
    return ((index < control.values.size()) ? index : 0);
}

/* the knob's control and value on the context's current page and control
 * set: the first shown control (in id order) one of whose inputs is the
 * knob; a Custom control's value is that input's, another's the active
 * one */
bool backgroundKnobTarget(const PresetContext &context,
                          uint8_t potId,
                          const Control *&target,
                          uint8_t &valueIndex)
{
    const uint8_t page = context.delegate->getCurrentPageId();
    const uint8_t set = context.delegate->getCurrentControlSetId();

    for (const Control &control : context.preset->controls) {
        if ((control.getPageId() != page) || (control.getControlSetId() != set)
            || control.values.empty() || !control.isVisible()) {
            continue;
        }
        for (const auto &input : control.inputs) {
            if (input.getPotId() != potId) {
                continue;
            }
            target = &control;
            valueIndex = (control.getType() == Control::Type::Custom)
                             ? input.getValueId()
                             : backgroundActiveIndex(context, control);
            if (valueIndex >= control.values.size()) {
                valueIndex = 0;
            }
            return (true);
        }
    }
    return (false);
}

/* a JSON string as ReplyWriter writes one: the 7-bit printable characters,
 * quotes and backslashes escaped, anything else dropped */
void jsonString(std::string &out, const char *text)
{
    out += '"';
    for (const char *c = text ? text : ""; *c; c++) {
        if (*c == '"' || *c == '\\') {
            out += '\\';
        }
        if ((uint8_t)*c >= 0x20 && (uint8_t)*c < 0x7F) {
            out += *c;
        }
    }
    out += '"';
}

bool pageExists(const Preset &preset, int page)
{
    for (const auto &entry : preset.pages) {
        if (entry.first == page && entry.second.isValid()) {
            return (true);
        }
    }
    return (false);
}

/* FNV-1a */
struct Hash {
    uint32_t h = 2166136261u;
    void bytes(const void *data, size_t n)
    {
        const uint8_t *p = (const uint8_t *)data;
        for (size_t i = 0; i < n; i++) {
            h = (h ^ p[i]) * 16777619u;
        }
    }
    void number(int32_t n)
    {
        bytes(&n, sizeof n);
    }
    void text(const char *t)
    {
        if (t) {
            bytes(t, strlen(t) + 1);
        } else {
            number(-1);
        }
    }
};

} // namespace

bool hostPageView(int slot, int page, std::string *json)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context || page < 0 || page > 255 || (page > 0 && !pageExists(*context->preset, page))) {
        return (false);
    }
    std::string reply;
    capture = &reply;
    if (onScreen(*context)) {
        context->delegate->sendPageView(2, (uint8_t)page);
    } else {
        SurfaceViewSource source;
        source.preset = context->preset;
        source.map = context->map;
        source.currentPageId = context->delegate->getCurrentPageId();
        source.currentControlSetId = context->delegate->getCurrentControlSetId();
        source.row = 1;
        source.selectedControlId = 0;
        source.activeValueIndex = [context](const Control &control) {
            return (backgroundActiveIndex(*context, control));
        };
        source.knobTarget = [context](uint8_t potId, const Control *&target,
                                      uint8_t &valueIndex) {
            return (backgroundKnobTarget(*context, potId, target, valueIndex));
        };
        writeSurfaceView(2, (uint8_t)page, source);
    }
    capture = nullptr;
    /* F0 00 21 45 01 52 {...} F7 */
    const size_t start = reply.find('{');
    const size_t end = reply.rfind('}');
    if (start == std::string::npos || end == std::string::npos || end < start) {
        return (false);
    }
    *json = reply.substr(start, end - start + 1);
    return (true);
}

bool hostPages(int slot, std::string *json)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context) {
        return (false);
    }
    std::string out = "{\"current\":" + std::to_string(context->delegate->getCurrentPageId())
                      + ",\"pages\":[";
    bool first = true;
    for (const auto &entry : context->preset->pages) {
        if (!entry.second.isValid()) {
            continue;
        }
        out += first ? "{\"id\":" : ",{\"id\":";
        first = false;
        out += std::to_string(entry.first) + ",\"name\":";
        jsonString(out, entry.second.getName());
        out += entry.second.isHidden() ? ",\"hidden\":true}" : ",\"hidden\":false}";
    }
    out += "]}";
    *json = out;
    return (true);
}

bool hostSurfaceSetValue(int slot, int controlId, const char *valueId, int kind, int amount)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context || controlId <= 0 || controlId >= 0x4000 || kind < 0 || kind > 2) {
        return (false);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    const MainDelegate::SurfaceValueChange change =
        (kind == 0) ? MainDelegate::SurfaceValueChange::value
        : (kind == 1) ? MainDelegate::SurfaceValueChange::step
                      : MainDelegate::SurfaceValueChange::reset;
    const char *id = (valueId && valueId[0]) ? valueId : nullptr;
    if (onScreen(*context)) {
        return (context->delegate->changeSurfaceValue((uint16_t)controlId, id, change, amount));
    }
    const Control &control = context->preset->getControl((uint16_t)controlId);
    if (!control.isValid() || control.values.empty()) {
        return (false);
    }
    return (applySurfaceValueChange(*context->map, control,
                                    backgroundActiveIndex(*context, control), id, change,
                                    amount));
}

/* in the background: a value of a multi-value control of the current page
 * (the window's MultiValue handles; here any of its values) */
bool hostSurfaceSetActiveValue(int slot, int controlId, const char *valueId)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context || controlId <= 0 || controlId >= 0x4000 || !valueId) {
        return (false);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    if (onScreen(*context)) {
        return (context->delegate->setActiveValue((uint16_t)controlId, valueId));
    }
    const Control &control = context->preset->getControl((uint16_t)controlId);
    if (!control.isValid() || (control.getPageId() != context->delegate->getCurrentPageId())) {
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
    if (control.values.size() < 2) {
        return (index == backgroundActiveIndex(*context, control));
    }
    activeValuesOf(*context)[control.getId()] = (uint8_t)index;
    return (true);
}

bool hostSurfaceStepActiveValue(int slot, int controlId, int direction)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context || controlId <= 0 || controlId >= 0x4000 || direction == 0) {
        return (false);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    if (onScreen(*context)) {
        return (context->delegate->stepActiveValue((uint16_t)controlId, direction > 0 ? 1 : -1));
    }
    const Control &control = context->preset->getControl((uint16_t)controlId);
    if (!control.isValid() || (control.getPageId() != context->delegate->getCurrentPageId())
        || control.values.size() < 2) {
        return (false);
    }
    const int count = control.values.size();
    const int index = (backgroundActiveIndex(*context, control) + (direction > 0 ? 1 : -1) + count)
                      % count;
    activeValuesOf(*context)[control.getId()] = (uint8_t)index;
    return (true);
}

/* 14 53's arithmetic (SysexApi::turnSurfaceKnob) on screen; in the
 * background the knob's value stepped (a step per 1/64 turn, a fine one per
 * 1/512), as 14 55's steps */
bool hostSurfaceTurnPot(int slot, int pot, int steps, bool fine, bool withTouch)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context || pot < 0 || pot > 11 || steps < -8192 || steps > 8191) {
        return (false);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    if (!onScreen(*context)) {
        const Control *target = nullptr;
        uint8_t valueIndex = 0;
        if (!backgroundKnobTarget(*context, (uint8_t)pot, target, valueIndex)) {
            return (true); /* a knob with nothing on it, as on screen */
        }
        int amount = fine ? steps / 8 : steps;
        if (amount == 0 && steps != 0) {
            amount = steps > 0 ? 1 : -1;
        }
        if (amount == 0) {
            return (true);
        }
        applySurfaceValueChange(*context->map, *target, valueIndex,
                                target->translateValueId(valueIndex),
                                MainDelegate::SurfaceValueChange::step, amount);
        return (true);
    }
    const int32_t stepCounts = POT_COUNTS_PER_REVOLUTION / 64;
    const int32_t chunkCounts = POT_COUNTS_PER_REVOLUTION / 2;
    int32_t counts = steps * (fine ? stepCounts / 8 : stepCounts);
    if (withTouch) {
        PotListener::potBroadcaster.potTouchDown((uint8_t)pot);
    }
    while (counts != 0) {
        const int32_t chunk = (counts > chunkCounts)    ? chunkCounts
                              : (counts < -chunkCounts) ? -chunkCounts
                                                        : counts;
        PotListener::potBroadcaster.potChange((uint8_t)pot, (int16_t)chunk);
        counts -= chunk;
    }
    if (withTouch) {
        PotListener::potBroadcaster.potTouchUp((uint8_t)pot);
    }
    return (true);
}

/* a touch is the window's (the knob's listeners, events.onPotTouch): in the
 * background it means nothing and is taken */
bool hostSurfaceTouchPot(int slot, int pot, bool on)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context || pot < 0 || pot > 11) {
        return (false);
    }
    if (!onScreen(*context)) {
        return (true);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    if (on) {
        PotListener::potBroadcaster.potTouchDown((uint8_t)pot);
    } else {
        PotListener::potBroadcaster.potTouchUp((uint8_t)pot);
    }
    return (true);
}

bool hostSurfaceSubscribe(void)
{
    MainDelegate *delegate = presetContexts().foreground().delegate;
    if (!delegate) {
        return (false);
    }
    /* as 14 79 03 01 on CTRL: the page and control-set events (7E 62, 7E 60,
     * 7E 61 among them) and the value changes (7E 63), to the control port */
    delegate->setSubscribedEvents(delegate->getSubscribedEvents() | SubscribedEvents::pages
                                  | SubscribedEvents::controlSet);
    valueEvents.setPort(delegate->getControlPort());
    valueEvents.setEnabled(true);
    /* every context's values, each event sent for its context */
    valueEvents.setAllContexts(true);
    return (true);
}

namespace
{
void hashStructure(Hash &hash, const Preset &preset)
{
    hash.text(preset.getProjectId());
    for (const auto &entry : preset.pages) {
        if (!entry.second.isValid()) {
            continue;
        }
        hash.number(entry.first);
        hash.text(entry.second.getName());
        hash.number(entry.second.isHidden());
    }
    for (const Control &control : preset.controls) {
        const Rectangle bounds = control.getBounds();
        hash.number(control.getId());
        hash.number(control.getPageId());
        hash.number((int32_t)control.getType());
        hash.text(control.getName());
        hash.number(control.isVisible());
        hash.number(control.getControlSetId());
        hash.number(bounds.getX());
        hash.number(bounds.getY());
        hash.number(bounds.getWidth());
        hash.number(bounds.getHeight());
        for (const auto &input : control.inputs) {
            hash.number(input.getPotId());
            hash.number(input.getValueId());
        }
        for (uint8_t i = 0; i < control.values.size(); i++) {
            const ControlValue &value = control.values[i];
            hash.text(control.translateValueId(i));
            hash.number(value.getMin());
            hash.number(value.getMax());
            if (const Overlay *overlay = value.getOverlay()) {
                for (uint16_t n = 0; n < overlay->getNumItems(); n++) {
                    ListDataItem item = overlay->getByIndex(n);
                    hash.number(item.getValue());
                    hash.text(item.isLabelEmpty() ? "" : item.getLabel());
                }
            }
        }
    }
    /* the groups (the page view's "groups"), every page's: a script's
     * group:setLabel, setColor, setVisible, setBounds, setSlot, the spans
     * and setVariant are "controls changed" as a control's change is */
    for (const auto &entry : preset.groups) {
        const Group &group = entry.second;
        if (!group.isValid()) {
            continue;
        }
        const Rectangle bounds = group.getBounds();
        hash.number(group.getId());
        hash.number(group.getPageId());
        hash.text(group.getLabel());
        hash.number((int32_t)group.getColour());
        hash.number((int32_t)group.getVariant());
        hash.number(group.isVisible());
        hash.number(bounds.getX());
        hash.number(bounds.getY());
        hash.number(bounds.getWidth());
        hash.number(bounds.getHeight());
    }
}
} // namespace

uint32_t hostStructureHash(int slot)
{
    PresetContext *context = contextWithPreset(slot);
    Hash hash;
    if (!context) {
        return (0);
    }
    hashStructure(hash, *context->preset);
    return (hash.h);
}

bool hostViewState(int slot, uint32_t *viewHash, int *page)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context) {
        return (false);
    }
    Hash hash;
    hashStructure(hash, *context->preset);
    const uint8_t current = context->delegate->getCurrentPageId();
    hash.number(current);
    hash.number(context->delegate->getCurrentControlSetId());
    /* what else the page view of the current page shows, values aside */
    for (const Control &control : context->preset->controls) {
        if (control.getPageId() != current) {
            continue;
        }
        hash.number((int32_t)control.getColour());
        hash.number((int32_t)control.getVariant());
        if (!onScreen(*context)) {
            hash.number(backgroundActiveIndex(*context, control));
        }
    }
    *viewHash = hash.h;
    *page = current;
    return (true);
}

int hostShownSlot(void)
{
    PresetContext &context = presetContexts().foreground();
    return (context.bank * 12 + context.slot + 1);
}

int hostForegroundSlot(void)
{
    PresetContext &context = presetContexts().foreground();
    if (!context.preset || !context.preset->isValid()) {
        return (0);
    }
    return (context.bank * 12 + context.slot + 1);
}

bool hostSwitchPreset(int slot)
{
    MainDelegate *delegate = presetContexts().foreground().delegate;
    if (!delegate || slot < 1 || slot > 72) {
        return (false);
    }
    /* as 09 08 does it (SysexApi::switchPreset), without the ACK */
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    delegate->switchPreset((uint8_t)((slot - 1) / 12), (uint8_t)((slot - 1) % 12));
    return (true);
}
