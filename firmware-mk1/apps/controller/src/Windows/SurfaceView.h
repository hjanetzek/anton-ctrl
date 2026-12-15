#pragma once

/**
 * @file SurfaceView.h
 *
 * @brief The generic provider's page view (01 52) and value change (14 55)
 *        for any preset context (docs/surface-link.md 6c): the window's
 *        (MainWindow::sendPageView, changeSurfaceValue) and a background
 *        preset's (the host's libanton, host/bsp/hostsurface.cpp),
 *        from one implementation (MainWindowSurface.cpp).
 */

#include "Delegates/MainDelegate.h"

#include <functional>
#include <stdint.h>

class Control;
class Preset;
class ParameterMap;

/** What a page view is made of: a preset, its map, and the view state that
 *  is the window's for the preset on screen. */
struct SurfaceViewSource {
    const Preset *preset = nullptr;
    ParameterMap *map = nullptr;
    uint8_t currentPageId = 1;
    /* 0-based */
    uint8_t currentControlSetId = 0;
    uint8_t row = 1;
    uint16_t selectedControlId = 0;
    /** The detail page shown over the current page (an Anton extension), 0
     *  none: the page view's "overlay"; the knobs are its controls'. */
    uint8_t detailPageId = 0;
    /** The value a control's knob turns (its handle). */
    std::function<uint8_t(const Control &)> activeValueIndex;
    /** The control and value knob @p potId (0-based) turns now (on the
     *  current page, or on the detail page shown over it); null: no knob
     *  names a control. */
    std::function<bool(uint8_t potId, const Control *&target, uint8_t &valueIndex)> knobTarget;
};

/** 01 52 and its JSON document to @p port (the host captures it,
 *  ReplyWriter), of page @p pageId, 0 for the current one. */
void writeSurfaceView(uint8_t port, uint8_t pageId, const SurfaceViewSource &source);

/** 14 55 applied to a value of @p control in @p map (valueId nullptr: the
 *  value at @p activeIndex): false when it means nothing to it. */
bool applySurfaceValueChange(ParameterMap &map,
                             const Control &control,
                             uint8_t activeIndex,
                             const char *valueId,
                             MainDelegate::SurfaceValueChange change,
                             int32_t amount);
