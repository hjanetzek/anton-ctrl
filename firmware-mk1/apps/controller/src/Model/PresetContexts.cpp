/**
 * @file PresetContexts.cpp
 *
 * @brief See PresetContexts.h.
 */

#include "PresetContexts.h"
#include "Preset.h"
#include "ParameterMap.h"
#include "luaTimer.h"
#include "luaTransport.h"
#include "luaModulation.h"

#include <algorithm>

PresetContexts &presetContexts(void)
{
    static PresetContexts contexts;
    return (contexts);
}

PresetContext &foregroundContext(void)
{
    return (presetContexts().foreground());
}

bool midiThruFor(uint8_t tag)
{
    const PresetContexts &contexts = presetContexts();
    const PresetContext *context = nullptr;
    if ((tag == 0) || (tag == midiTagTransport)) {
        /* every context's: the screen's (the firmware's own output goes to
         * the screen's source) */
        context = contexts.foregroundIfAny();
    } else if (tag <= 72) {
        context = contexts.find((uint8_t)((tag - 1) / 12), (uint8_t)((tag - 1) % 12));
    }
    /* a suspended context plays nothing: the thru as by default */
    return (!context || context->suspended || context->midiThru);
}

bool isPresetPinned(uint8_t presetId)
{
    const PresetContext *context = presetContexts().find(presetId / 12, presetId % 12);
    return (context && context->pinned);
}

bool togglePinPreset(void)
{
    PresetContexts &contexts = presetContexts();
    const PresetContext &shown = contexts.foreground();
    const uint8_t presetId = (shown.bank * 12) + shown.slot;

    if (shown.pinned) {
        return (contexts.unpin && contexts.unpin(presetId));
    }
    return (contexts.pin && contexts.pin(presetId));
}

void forEachContext(void (*call)(PresetContext &context))
{
    for (PresetContext *context : presetContexts().all()) {
        call(*context);
    }
}

PresetContext *PresetContexts::create(uint8_t bank, uint8_t slot)
{
    PresetContext *context = new PresetContext;

    context->bank = bank;
    context->slot = slot;
    context->preset = new Preset;
    context->preset->context = context;
    context->map = new ParameterMap;
    context->map->context = context;
    context->state = new ContextState(*context->preset);
    /* the background's until it is brought forward */
    context->delegate = &context->state->background;
    contexts.push_back(context);

    if (onCreate) {
        onCreate(*context);
    }
    return (context);
}

void PresetContexts::destroy(PresetContext *context)
{
    if (!context || (context == foregroundContext)) {
        return;
    }
    contexts.erase(std::remove(contexts.begin(), contexts.end(), context), contexts.end());

    /* what the core still holds of it (Presets::reset has stopped them; a
     * second time does nothing) */
    timer_reset(*context);
    modulation_reset(*context);
    transport_reset(*context);

    /* the map first: its entries chain the preset's values */
    delete context->map;
    delete context->preset;
    delete context->state;
    delete context;
}

PresetContext *PresetContexts::find(uint8_t bank, uint8_t slot) const
{
    for (PresetContext *context : contexts) {
        if ((context->bank == bank) && (context->slot == slot)) {
            return (context);
        }
    }
    return (nullptr);
}

PresetContext &PresetContexts::foreground(void)
{
    if (!foregroundContext) {
        foregroundContext = create(0, 0);
    }
    return (*foregroundContext);
}

void PresetContexts::setForeground(PresetContext *context)
{
    if (!context || (context == foregroundContext)) {
        return;
    }
    if (PresetContext *old = foregroundContext) {
        /* what the window had of it, kept for when it comes back */
        if (foregroundDelegate) {
            old->state->background.adopt(foregroundDelegate->getCurrentPageId(),
                                         foregroundDelegate->getCurrentControlSetId(),
                                         foregroundDelegate->getInfoText(),
                                         foregroundDelegate->getControlPort(),
                                         foregroundDelegate->getSubscribedEvents());
        }
        old->delegate = &old->state->background;
    }
    foregroundContext = context;
    if (foregroundDelegate) {
        context->delegate = foregroundDelegate;
    }
    if (onForeground) {
        onForeground(*context);
    }
}
