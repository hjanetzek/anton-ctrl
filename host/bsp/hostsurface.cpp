/*
 * hostsurface.cpp - the generic provider's operations (docs/surface-link.md
 * 6c) as direct calls, for the zynelectra library (host/lib, hostapi.h):
 * the page view and the page list, a value set or stepped, the active value,
 * a knob turned or touched; what 02 52, 14 53, 14 54, 14 55 and 14 56 do,
 * with the answer handed back instead of sent as SysEx. Firmware thread.
 * Built with the firmware's flags; no firmware change beyond the reply
 * capture (ReplyWriter, ELECTRA_HOST) and the page argument of
 * sendPageView.
 */
#include "hostapi.h"
#include "Delegates/MainDelegate.h"
#include "Model/SurfaceOrigin.h"
#include "Model/PresetContexts.h"
#include "Model/Preset.h"
#include "Model/ValueEvents.h"
#include "Model/SubscribedEvents.h"
#include "PotListener.h"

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

PresetContext *foregroundWithPreset(void)
{
    PresetContext &context = presetContexts().foreground();
    if (!context.delegate || !context.preset || !context.preset->isValid()) {
        return (nullptr);
    }
    return (&context);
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

bool hostPageView(int page, std::string *json)
{
    PresetContext *context = foregroundWithPreset();
    if (!context || page < 0 || page > 255 || (page > 0 && !pageExists(*context->preset, page))) {
        return (false);
    }
    std::string reply;
    capture = &reply;
    context->delegate->sendPageView(2, (uint8_t)page);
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

bool hostPages(std::string *json)
{
    PresetContext *context = foregroundWithPreset();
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

bool hostSurfaceSetValue(int controlId, const char *valueId, int kind, int amount)
{
    PresetContext *context = foregroundWithPreset();
    if (!context || controlId <= 0 || controlId >= 0x4000 || kind < 0 || kind > 2) {
        return (false);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    const MainDelegate::SurfaceValueChange change =
        (kind == 0) ? MainDelegate::SurfaceValueChange::value
        : (kind == 1) ? MainDelegate::SurfaceValueChange::step
                      : MainDelegate::SurfaceValueChange::reset;
    return (context->delegate->changeSurfaceValue((uint16_t)controlId,
                                                  (valueId && valueId[0]) ? valueId : nullptr,
                                                  change, amount));
}

bool hostSurfaceSetActiveValue(int controlId, const char *valueId)
{
    PresetContext *context = foregroundWithPreset();
    if (!context || controlId <= 0 || controlId >= 0x4000 || !valueId) {
        return (false);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    return (context->delegate->setActiveValue((uint16_t)controlId, valueId));
}

bool hostSurfaceStepActiveValue(int controlId, int direction)
{
    PresetContext *context = foregroundWithPreset();
    if (!context || controlId <= 0 || controlId >= 0x4000 || direction == 0) {
        return (false);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    return (context->delegate->stepActiveValue((uint16_t)controlId, direction > 0 ? 1 : -1));
}

/* 14 53's arithmetic (SysexApi::turnSurfaceKnob) */
bool hostSurfaceTurnPot(int pot, int steps, bool fine, bool withTouch)
{
    if (pot < 0 || pot > 11 || steps < -8192 || steps > 8191) {
        return (false);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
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

bool hostSurfaceTouchPot(int pot, bool on)
{
    if (pot < 0 || pot > 11) {
        return (false);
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
    return (true);
}

uint32_t hostStructureHash(void)
{
    PresetContext *context = foregroundWithPreset();
    Hash hash;
    if (!context) {
        return (0);
    }
    const Preset &preset = *context->preset;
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
    return (hash.h);
}

int hostForegroundSlot(void)
{
    PresetContext *context = foregroundWithPreset();
    return (context ? context->bank * 12 + context->slot + 1 : 0);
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
