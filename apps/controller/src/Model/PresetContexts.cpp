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

PresetContext *PresetContexts::create(uint8_t bank, uint8_t slot)
{
    PresetContext *context = new PresetContext;

    context->bank = bank;
    context->slot = slot;
    context->preset = new Preset;
    context->preset->context = context;
    context->map = new ParameterMap;
    context->map->context = context;
    context->state = new ContextState;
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
    transport_reset(*context);

    /* the map first: its entries chain the preset's values */
    delete context->map;
    delete context->preset;
    delete context->state;
    delete context;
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
    foregroundContext = context;
    if (onForeground) {
        onForeground(*context);
    }
}
