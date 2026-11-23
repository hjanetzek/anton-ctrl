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

struct ContextState {
    /* schedule.after/every, and schedule.whenNotes */
    ScheduledFunctions scheduler;
    NoteTriggers noteTriggers;
    /* the Custom controls' callbacks and the Control objects' cache */
    ControlCallbackRegistry callbacks;
};
