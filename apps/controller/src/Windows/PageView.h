/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*
* This product includes software developed by the
* Electra One Project (http://electra.one/).
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.
*/

/**
 * @file PageViews.h
 *
 * @brief Implements a component to display a Preset page.
 */

#pragma once

#include "ControlComponent.h"
#include "GroupControl.h"
#include "BottomBar.h"
#include "Preset.h"
#include "Controls.h"
#include "MainDelegate.h"
#include "UiApi.h"
#include "UiFeatures.h"
#include "Performance.h"
#include "MacroControl.h"
#include "Model/Group.h"

#include <vector>

class PageView : public Component
{
public:
    PageView(Preset *preset,
             MainDelegate &newDelegate,
             UiApi &uiApi,
             const UiFeatures &newUiFeatures,
             uint8_t newPageId,
             uint8_t activeControlSetId = 0,
             Performance *newPerformance = nullptr);
    virtual ~PageView();

    void setControlSet(uint8_t newControlSetId);
    void onTouchDown(const TouchEvent &touchEvent) override;
    void onPotTouchDown(const PotEvent &potEvent) override;
    void onPotTouchUp(const PotEvent &potEvent) override;
    void reassignComponent(const Control &control);
    void changePageName(const char *newName);
    void setInfoText(const char *newText);
    void setRamPercentage(uint8_t newPercentage);
    void addControl(const Control &control);
    void moveControl(const Control &control);
    void removeControl(const Control &control);
    void paint(Graphics &g) override;
    void resized(void) override;

    /** The performance page (a Performance given): its references keep the
     *  cell the file gives them, whatever the original control's bounds,
     *  visibility or pot become (UG p69, "Fixed layout"). Called after
     *  anything changed a control's component. */
    void keepLayout(const Control &control);
    bool isPerformance(void) const
    {
        return (performance != nullptr);
    }

private:
    /* a simple reference shown on the performance page */
    struct PerformanceEntry {
        uint16_t controlId;
        uint8_t controlSetId; /* 0-based */
        uint8_t potId;        /* 0-based */
        Rectangle bounds;
    };
    const PerformanceEntry *entryOf(uint16_t controlId) const;
    void addPerformance(void);
    void configurePerformanceControl(ControlComponent *cc, const PerformanceEntry &entry);

    /** @brief How the active control set is shown: the setup's, or the host's. */
    ActiveControlSetType controlSetType(void) const;
    void addControls(const Controls &controls);
    void addGroups(const Groups &groups);
    void addBottomBar(const char *presetName, const char *pageName);
    void configureGroup(GroupControl *g, const Group &group);
    void configureControl(ControlComponent *cc, const Control &control);
    void resetUsedPots(void);
    void assignPots(Component *component, const Control &control);

    Preset *model;
    MainDelegate &delegate;
    UiApi &uiApi;
    const UiFeatures &uiFeatures;
    uint8_t pageId;
    uint8_t controlSetId;
    BottomBar *bottomBar;
    bool usedPots[NR_OF_HW_POTS];

    Performance *performance;
    std::vector<PerformanceEntry> performanceEntries;
    /* the multi-references: a macro each, with its control set and pot */
    struct MacroEntry {
        MacroControl *macro;
        uint8_t controlSetId; /* 0-based */
        uint8_t potId;        /* 0-based */
    };
    std::vector<MacroEntry> macroEntries;
    void configureMacro(const MacroEntry &entry);
    /* the performance's groups, as the preset's Groups (no id, no page) */
    std::vector<Group> performanceGroups;
};
