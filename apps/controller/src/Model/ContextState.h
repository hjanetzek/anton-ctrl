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
#include "RpnDetector.h"
#include "Cc14Detector.h"
#include "Performance.h"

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
    /* incoming NRPN/RPN and 14-bit CC, assembled for its own devices
     * (every running context hears the same messages) */
    RpnDetector rpnDetector;
    Cc14Detector cc14Detector;
    /* the slot's performance (performance.json), if it has one */
    Performance performance;
};
