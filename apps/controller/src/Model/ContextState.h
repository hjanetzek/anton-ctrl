/**
 * @file ContextState.h
 *
 * @brief The application's state of one preset context, next to the core's
 *        in PresetContext (docs/per-preset-contexts.md).
 */
#pragma once

#include <stdint.h>

#include "luaCallbacks.h"
#include "ScheduledFunctions.h"
#include "NoteTriggers.h"
#include "BackgroundDelegate.h"

class Preset;

struct ContextState {
    explicit ContextState(Preset &preset) : background(preset)
    {
    }

    /* what its bindings ask of the application while it is not on screen */
    BackgroundDelegate background;
    /* which midi.onX the script has (MidiCallbacks.h, a bit each) */
    uint32_t midiHandlers = 0;
    /* schedule.after/every, and schedule.whenNotes */
    ScheduledFunctions scheduler;
    NoteTriggers noteTriggers;
    /* the Custom controls' callbacks and the Control objects' cache */
    ControlCallbackRegistry callbacks;
};
