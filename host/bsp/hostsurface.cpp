/*
 * hostsurface.cpp - the generic provider's operations (docs/surface-link.md
 * 6c) as direct calls, for libanton (host/lib, hostapi.h):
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
#include "Model/MiniLayout.h"
#include "Lua/luaCallbacks.h"
#include "Lua/luaHooks.h"
#include "PotListener.h"
#include "ChangeAccumulator.h"
#include "settings.h"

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

/* the control's active value index in values (a context's active values) */
uint8_t activeIndexIn(const std::map<uint16_t, uint8_t> &values, const Control &control)
{
    auto found = values.find(control.getId());
    uint8_t index = (found != values.end())
                        ? found->second
                        : (control.inputs.empty() ? 0 : control.inputs[0].getValueId());
    return ((index < control.values.size()) ? index : 0);
}

uint8_t backgroundActiveIndex(const PresetContext &context, const Control &control)
{
    return (activeIndexIn(activeValuesOf(context), control));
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
    /* a detail page shown over the page has the knobs, on its control set */
    const uint8_t detail = context.preset->getDetailPageId();
    const uint8_t page = detail ? detail : context.delegate->getCurrentPageId();
    const uint8_t set = detail ? context.preset->getDetailControlSetId(detail)
                               : context.delegate->getCurrentControlSetId();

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

/* a control of the current page or of the detail page shown over it */
bool onKnobPages(const PresetContext &context, const Control &control)
{
    return ((control.getPageId() == context.delegate->getCurrentPageId())
            || (control.getPageId() == context.preset->getDetailPageId()));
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
        source.detailPageId = context->preset->getDetailPageId();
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
                      + ",\"device\":" + (context->preset->isMini() ? "\"mini\"" : "\"mk2\"")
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
        out += entry.second.isHidden() ? ",\"hidden\":true" : ",\"hidden\":false";
        out += entry.second.isDetail() ? ",\"detail\":true}" : "}";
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
    bool changed = false;
    if (onScreen(*context)) {
        changed = context->delegate->changeSurfaceValue((uint16_t)controlId, id, change, amount);
    } else {
        const Control &control = context->preset->getControl((uint16_t)controlId);
        if (!control.isValid() || control.values.empty()) {
            return (false);
        }
        changed = applySurfaceValueChange(*context->map, control,
                                          backgroundActiveIndex(*context, control), id, change,
                                          amount);
    }
    /* its value function (a pad's script recolouring its page) at the next
     * pass, not up to 25 ms later: with the view hook, a pad pressed on a
     * host's controller lights a few ms after the press */
    if (changed) {
        ParameterMap::passSoon();
    }
    return (changed);
}

/* in the background: a value of a multi-value control of the current page
 * (the window's MultiValue handles; here any of its values) */
static bool setActiveValueOf(int slot, int controlId, const char *valueId)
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
    if (!control.isValid() || !onKnobPages(*context, control)) {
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

static bool stepActiveValueOf(int slot, int controlId, int direction)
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
    if (!control.isValid() || !onKnobPages(*context, control) || control.values.size() < 2) {
        return (false);
    }
    const int count = control.values.size();
    const int index = (backgroundActiveIndex(*context, control) + (direction > 0 ? 1 : -1) + count)
                      % count;
    activeValuesOf(*context)[control.getId()] = (uint8_t)index;
    return (true);
}

/* the active value changed: its page marked (hostSetViewMark) */
static void activeValueChanged(int slot, int controlId)
{
    PresetContext *context = contextWithPreset(slot);
    if (context && controlViewHook) {
        const Control &control = context->preset->getControl((uint16_t)controlId);
        if (control.isValid()) {
            controlViewHook(context->preset, control.getPageId(), ControlView::active);
        }
    }
}

bool hostSurfaceSetActiveValue(int slot, int controlId, const char *valueId)
{
    const bool changed = setActiveValueOf(slot, controlId, valueId);
    if (changed) {
        activeValueChanged(slot, controlId);
    }
    return (changed);
}

bool hostSurfaceStepActiveValue(int slot, int controlId, int direction)
{
    const bool changed = stepActiveValueOf(slot, controlId, direction);
    if (changed) {
        activeValueChanged(slot, controlId);
    }
    return (changed);
}

/* --- the view hook (Control.h: controlViewHook) --- */

static void (*viewMark)(int slot, int page, int what) = nullptr;

/* firmware thread: a preset's control or group changed what a page view
 * shows; its context's slot (1-72) told */
static void viewChangedHook(const Preset *preset, uint8_t pageId, uint8_t what)
{
    const PresetContext *context = preset->context;
    if (viewMark && context) {
        viewMark(contextTag(*context), pageId, what);
    }
}

void hostSetViewMark(void (*mark)(int slot, int page, int what))
{
    viewMark = mark;
    controlViewHook = mark ? viewChangedHook : nullptr;
}

namespace
{
/* anton_turn_pot's knob steps on a source off screen (ANTON_POT_KNOB_STEPS): what
 * the unit's ChangeAccumulator makes of a turn for the value on the knob,
 * one accumulator per slot, knob and control, as one per component on
 * screen (PotListener::computeRate), forgotten at the knob's touch end
 * (PotBroadcaster: resetStepCount) */
typedef ChangeAccumulator<POT_SWEEP_COUNTS, POT_ENCODER_DETENT_COUNTS> TurnAccumulator;
std::map<uint64_t, TurnAccumulator> turnAccumulators;

uint64_t turnKey(int slot, int pot, uint16_t controlId)
{
    return ((uint64_t)slot << 24) | ((uint64_t)pot << 16) | controlId;
}

void forgetTurns(int slot, int pot)
{
    for (auto it = turnAccumulators.begin(); it != turnAccumulators.end();) {
        if ((it->first >> 16) == (((uint64_t)slot << 8) | (uint64_t)pot)) {
            it = turnAccumulators.erase(it);
        } else {
            ++it;
        }
    }
}

/* steps of 1/64 turn (fine: 1/512) through the scaling the unit's knob gets
 * for the value it drives: a proportional value spans its range in
 * POT_SWEEP_DEGREES, a list or pad (encoder mode: ListControl, PadControl),
 * a short range or no value steps once per POT_ENCODER_DETENT_DEGREES; the
 * value's sensitivity scales both. The whole values of the change */
int32_t scaledTurn(TurnAccumulator &rate, const Control &control, uint8_t valueIndex, int steps,
                   bool fine)
{
    const ControlValue &cv = control.getValue(valueIndex);
    const bool encoderMode =
        (control.getType() == Control::Type::List) || (control.getType() == Control::Type::Pad);
    const int32_t perStep = POT_COUNTS_PER_REVOLUTION / (fine ? 512 : 64);
    int32_t counts = steps * perStep;
    int32_t change = 0;
    while (counts != 0) {
        /* the size a knob reports at most (a half turn, as 14 53 cuts it) */
        const int32_t chunk = counts > 4096 ? 4096 : (counts < -4096 ? -4096 : counts);
        change += rate.compute((int16_t)chunk, cv.getPotSteps(), cv.getSensitivity(), encoderMode);
        counts -= chunk;
    }
    return change;
}
} // namespace

/* 14 53's arithmetic (SysexApi::turnSurfaceKnob) on screen. In the
 * background, the knob's value: with knobSteps scaled as on screen
 * (scaledTurn; a Custom control's turn to its knob callback, as
 * ANTON_POT_TURN), else stepped once a step (a fine step per 8), as 14 55's
 * steps */
bool hostSurfaceTurnPot(int slot, int pot, int steps, bool fine, bool withTouch,
                        bool knobSteps)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context || pot < 0 || pot > 11 || steps < -8192 || steps > 8191) {
        return (false);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    if (MiniLayout::isSwitchOnly(context->preset, (uint8_t)pot)) {
        return (true); /* a Mini's context button: a switch only */
    }
    if (!onScreen(*context)) {
        const Control *target = nullptr;
        uint8_t valueIndex = 0;
        if (!backgroundKnobTarget(*context, (uint8_t)pot, target, valueIndex)) {
            return (true); /* a knob with nothing on it, as on screen */
        }
        if (knobSteps) {
            if (target->getType() == Control::Type::Custom) {
                /* CustomControl: the turn and the touches are its script's
                 * (nothing without a knob callback, as on screen) */
                const uint16_t id = target->getId();
                if (withTouch) {
                    hostWidgetPot(slot, id, pot, 1, 0);
                }
                hostWidgetPot(slot, id, pot, fine ? 5 : 4, steps);
                if (withTouch) {
                    hostWidgetPot(slot, id, pot, 3, 0);
                }
                return (true);
            }
            const int32_t change =
                scaledTurn(turnAccumulators[turnKey(slot, pot, target->getId())], *target,
                           valueIndex, steps, fine);
            if (change != 0) {
                applySurfaceValueChange(*context->map, *target, valueIndex,
                                        target->translateValueId(valueIndex),
                                        MainDelegate::SurfaceValueChange::step, change);
            }
            if (withTouch) {
                forgetTurns(slot, pot);
            }
            return (true);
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

/* a touch is the window's (the knob's listeners, events.onPotTouch); in the
 * background it means nothing but that its end forgets the knob steps
 * banked towards the next value (ANTON_POT_KNOB_STEPS), as the unit's touch
 * end does */
bool hostSurfaceTouchPot(int slot, int pot, bool on)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context || pot < 0 || pot > 11) {
        return (false);
    }
    if (MiniLayout::isSwitchOnly(context->preset, (uint8_t)pot)) {
        return (true); /* a Mini's context button: a switch only */
    }
    if (!onScreen(*context)) {
        if (!on) {
            forgetTurns(slot, pot);
        }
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

/* the knob's control as a turn finds it (on screen the window's knobTarget,
 * in the background the model's), to its setSwitchCallback */
bool hostSurfaceSwitchPot(int slot, int pot, bool down)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context || pot < 0 || pot > 11) {
        return (false);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    if (onScreen(*context)) {
        context->delegate->switchSurfaceKnob((uint8_t)pot, down);
        return (true);
    }
    const Control *target = nullptr;
    uint8_t valueIndex = 0;
    if (backgroundKnobTarget(*context, (uint8_t)pot, target, valueIndex)
        && hasSwitchCallback(*target)) {
        runSwitchCallback(*target, (uint8_t)pot, down);
    }
    return (true);
}

bool hostKnobSwitch(int knob, bool down)
{
    const int slot = hostForegroundSlot();
    PresetContext *context = contextWithPreset(slot);
    if (!context || knob < 0 || knob > 11) {
        return (false);
    }
    const int pot = context->preset->isMini() ? MiniLayout::potOfKnob((uint8_t)knob) : knob;
    if (pot < 0) {
        return (false);
    }
    return (hostSurfaceSwitchPot(slot, pot, down));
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
        hash.number(entry.second.isDetail());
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

bool hostViewState(int slot,
                   uint32_t structure,
                   uint32_t *viewHash,
                   int *page,
                   uint32_t looks[hostViewPages],
                   uint32_t actives[hostViewPages])
{
    PresetContext *context = contextWithPreset(slot);
    if (!context) {
        return (false);
    }
    Hash hash;
    hash.number((int32_t)structure);
    const uint8_t current = context->delegate->getCurrentPageId();
    hash.number(current);
    hash.number(context->delegate->getCurrentControlSetId());
    hash.number(context->preset->getDetailPageId());
    /* what else the page views show, values aside: the current page's in
     * the one hash, every page's in its own (one pass over the controls) */
    const bool background = !onScreen(*context);
    const std::map<uint16_t, uint8_t> *active = background ? &activeValuesOf(*context) : nullptr;
    Hash look[hostViewPages];
    Hash activeOf[hostViewPages];
    for (const Control &control : context->preset->controls) {
        const int32_t colour = (int32_t)control.getColour();
        const int32_t variant = (int32_t)control.getVariant();
        const int32_t index = active ? activeIndexIn(*active, control) : -1;
        const uint8_t pageId = control.getPageId();
        if (pageId == current) {
            hash.number(colour);
            hash.number(variant);
            if (active) {
                hash.number(index);
            }
        }
        if (pageId >= 1 && pageId < hostViewPages) {
            look[pageId].number(control.getId());
            look[pageId].number(colour);
            look[pageId].number(variant);
            if (active) {
                activeOf[pageId].number(control.getId());
                activeOf[pageId].number(index);
            }
        }
    }
    for (int i = 0; i < hostViewPages; i++) {
        looks[i] = look[i].h;
        actives[i] = activeOf[i].h;
    }
    *viewHash = hash.h;
    *page = current;
    return (true);
}

int hostDetailPage(int slot)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context) {
        return (-1);
    }
    return (context->preset->getDetailPageId());
}

int hostDetailClose(int slot)
{
    PresetContext *context = contextWithPreset(slot);
    if (!context) {
        return (-1);
    }
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    return (context->delegate->closeDetailPage() ? 1 : 0);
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
