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

#include "PageView.h"

#ifdef ELECTRA_HOST
int hostActiveControlSetType(void);
#endif

/* How the active control set is shown (setup.cfg's activeControlSetType).
 * The host build may impose one: its front end marks the active row itself
 * and turns the dimming off (--rows marker|button). Only the dimming of the
 * controls outside the set; the dimming behind a window (dimAll) stays. */
ActiveControlSetType PageView::controlSetType(void) const
{
#ifdef ELECTRA_HOST
    const int imposed = hostActiveControlSetType();

    if (imposed >= 0) {
        return ((ActiveControlSetType)imposed);
    }
#endif
    return (uiFeatures.activeControlSetType);
}

PageView::PageView(Preset *preset,
                   MainDelegate &newDelegate,
                   UiApi &newUiApi,
                   const UiFeatures &newUiFeatures,
                   uint8_t newPageId,
                   uint8_t activeControlSetId,
                   Performance *newPerformance)
    : model(preset),
      delegate(newDelegate),
      uiApi(newUiApi),
      uiFeatures(newUiFeatures),
      pageId(newPageId),
      controlSetId(activeControlSetId),
      bottomBar(nullptr),
      usedPots{ false, false, false, false, false, false,
                false, false, false, false, false, false },
      performance(newPerformance)
{
    setName("PageView");
    if (performance) {
        addPerformance();
        addBottomBar(model->getName(), "Performance");
        bottomBar->setPerformance(true);
    } else {
        addGroups(model->groups);
        addControls(model->controls);
        addBottomBar(model->getName(), model->getPage(pageId).getName());
    }
    setBounds(0, 0, 1024, 575);
    assignAllPots();
    foregroundMap().enable();
}

PageView::~PageView(void)
{
    if (performance) {
        for (const auto &entry : performanceEntries) {
            delegate.removeComponentFromControl(entry.controlId);
        }
        getWindow()->resetActiveTouch();
        foregroundMap().disable();
        return;
    }
    for (const auto &control : model->controls) {
        if (control.getPageId() == pageId) {
            delegate.removeComponentFromControl(control.getId());
        }
    }
    for (const auto &[id, group] : model->groups) {
        if (group.getPageId() == pageId) {
            delegate.removeComponentFromGroup(group.getId());
        }
    }
    getWindow()->resetActiveTouch();
    foregroundMap().disable();
}

void PageView::setControlSet(uint8_t newControlSetId)
{
    controlSetId = newControlSetId;

    resetUsedPots();

    if (performance) {
        for (const auto &entry : performanceEntries) {
            const Control &control = model->getControl(entry.controlId);
            if (auto cc = dynamic_cast<ControlComponent *>(control.getComponent())) {
                configurePerformanceControl(cc, entry);
            }
        }
        for (const auto &entry : macroEntries) {
            configureMacro(entry);
        }
        repaint();
        return;
    }

    for (const auto &control : model->controls) {
        if (control.getPageId() == pageId) {
            auto cc = dynamic_cast<ControlComponent *>(control.getComponent());

            if (cc) {
                configureControl(cc, control);
            }
        }
    }
    for (const auto &[id, group] : model->groups) {
        if (group.getPageId() == pageId) {
            if (auto g = dynamic_cast<GroupControl *>(group.getComponent())) {
                configureGroup(g, group);
            }
        }
    }
    repaint();
}

void PageView::onTouchDown(const TouchEvent &touchEvent)
{
    if (uiFeatures.touchSwitchControlSets) {
        auto y = touchEvent.getScreenY();

        if (y < 240) {
            delegate.switchControlSet(0);
        } else if (y > 400) {
            delegate.switchControlSet(2);
        } else {
            delegate.switchControlSet(1);
        }
    }
}

void PageView::onPotTouchDown(const PotEvent &potEvent)
{
    if (!usedPots[potEvent.getPotId()]) {
        delegate.sendPotTouchEvent(potEvent.getPotId(), 0, true);
    }
}

void PageView::onPotTouchUp(const PotEvent &potEvent)
{
    if (!usedPots[potEvent.getPotId()]) {
        delegate.sendPotTouchEvent(potEvent.getPotId(), 0, false);
    }
}

void PageView::reassignComponent(const Control &control)
{
    if (performance) {
        keepLayout(control);
        return;
    }
    Component *c = control.getComponent();

    if (c) {
        auto originalPotId = c->getPotId();

        c->releasePot();

        if (control.getControlSetId() != controlSetId) {
            if (controlSetType() == ActiveControlSetType::dim) {
                c->setDimmed(true);
            }
        } else {
            if (controlSetType() == ActiveControlSetType::dim) {
                c->setDimmed(false);
            }
            usedPots[originalPotId] = false;
            assignPots(c, control);
        }
        repaint();
    }
}

void PageView::changePageName(const char *newName)
{
    bottomBar->setPageName(newName);
    bottomBar->repaint();
}

void PageView::setInfoText(const char *newText)
{
    bottomBar->setInfoText(newText);
    bottomBar->repaint();
}

void PageView::setRamPercentage(uint8_t newPercentage)
{
    bottomBar->setRamPercentage(newPercentage);
    bottomBar->repaint();
}

void PageView::addControl(const Control &control)
{
    if (performance) {
        /* only a reference has a component here (a variant changed: rebuilt
         * in its cell) */
        const PerformanceEntry *entry = entryOf(control.getId());
        if (!entry) {
            return;
        }
        ControlComponent *cc = ControlComponent::createControlComponent(control, delegate);
        if (cc) {
            addChildComponent(cc);
            delegate.assignComponentToControl(control.getId(), cc);
            configurePerformanceControl(cc, *entry);
        }
        return;
    }
    ControlComponent *cc =
        ControlComponent::createControlComponent(control, delegate);

    if (cc) {
        configureControl(cc, control);
        addChildComponent(cc);

        delegate.assignComponentToControl(control.getId(), cc);
    }
}

void PageView::moveControl(const Control &control)
{
    if (performance) {
        keepLayout(control);
        return;
    }
    if (Component *component = control.getComponent()) {
        component->clear();
        component->setBounds(control.getBounds());
        component->setVisible(true);
        reassignComponent(control);
    }
}

void PageView::removeControl(const Control &control)
{
    if (performance && !entryOf(control.getId())) {
        return;
    }
    if (Component *component = control.getComponent()) {
        component->clear();
        delegate.removeComponentFromControl(control.getId());
        deleteComponent(component);
    }
}

void PageView::paint(Graphics &g)
{
    g.fillAll(Colours565::black);

    if (!model->isControlSetIndicatorVisible()) {
        return;
    }

    if (controlSetType() == ActiveControlSetType::bars) {
        g.setColour(0x7BCF);
        g.fillRect(4, 12 + controlSetId * 180, 3, 166);
        g.fillRect(1014, 12 + controlSetId * 180, 3, 166);
        g.setColour(Colours565::black);
        g.fillRect(6, 14 + controlSetId * 180, 2, 162);
        g.fillRect(1014, 14 + controlSetId * 180, 1, 162);
    } else if (controlSetType()
               == ActiveControlSetType::background) {
        g.setColour(LookAndFeel::altBackgroundColour);
        g.fillRect(10, 12 + controlSetId * 180, 1003, 168);
        g.setColour(0x0000);
        g.drawPixel(10, 12 + controlSetId * 180);
        g.drawPixel(10, 12 + controlSetId * 180 + 167);
        g.drawPixel(10 + 1002, 12 + controlSetId * 180);
        g.drawPixel(10 + 1002, 12 + controlSetId * 180 + 167);
    }
}

void PageView::resized(void)
{
    bottomBar->setBounds(12, 543, 1000, 22);
}

void PageView::addControls(const Controls &controls)
{
    for (const auto &control : controls) {
        if (control.getPageId() == pageId) {
            addControl(control);
        }
    }
}

void PageView::addGroups(const Groups &groups)
{
    for (const auto &[id, group] : groups) {
        if (group.getPageId() == pageId) {
            GroupControl *g = new GroupControl(group);

            if (g) {
                configureGroup(g, group);
                addChildComponent(g);
                delegate.assignComponentToGroup(group.getId(), g);
            }
        }
    }
}

void PageView::addBottomBar(const char *presetName, const char *pageName)
{
    bottomBar = new BottomBar(presetName, pageName);

    if (bottomBar) {
        addAndMakeVisible(bottomBar);
    }
}

void PageView::configureGroup(GroupControl *g,
                              [[maybe_unused]] const Group &group)
{
    uint16_t topY = controlSetId * 177 + 0;
    uint16_t bottomY = controlSetId * 177 + 177 + 0;
    uint16_t groupBottomY = g->getY() + g->getHeight();

    if (controlSetType() == ActiveControlSetType::dim) {
        if (((topY >= g->getY()) && (topY <= groupBottomY))
            || ((topY <= g->getY()) && (bottomY >= groupBottomY))
            || ((topY <= g->getY()) && (bottomY >= g->getY()))) {
            g->setDimmed(false);
        } else {
            g->setDimmed(true);
        }
    } else if (controlSetType()
               == ActiveControlSetType::background) {
        if (model->isControlSetIndicatorVisible() && (topY < g->getY())
            && (g->getY() < bottomY)) {
            g->setUseAltBackground(true);
        } else {
            g->setUseAltBackground(false);
        }
    }
}

void PageView::configureControl(ControlComponent *cc, const Control &control)
{
    if (control.getControlSetId() == controlSetId) {
        if (controlSetType() == ActiveControlSetType::dim) {
            cc->setDimmed(false);
        } else if (controlSetType()
                   == ActiveControlSetType::background) {
            /* The highlight is the indicator in this mode, and a control
             * paints its own share of it. */
            cc->setUseAltBackground(model->isControlSetIndicatorVisible());
        }
    } else {
        if (controlSetType() == ActiveControlSetType::dim) {
            cc->setDimmed(true);
        } else if (controlSetType()
                   == ActiveControlSetType::background) {
            cc->setUseAltBackground(false);
        }
    }

    if (control.isVisible() && control.getControlSetId() == controlSetId) {
        cc->releasePot();
        assignPots(cc, control);
    } else {
        cc->releasePot();
    }
}

/*
 * The control's first knob is the one its component is assigned, and a Custom
 * control's others reach it through listensToPot(). Every one of them is spoken
 * for: the page reports a touch of a knob nothing owns, and these are owned.
 *
 * A Custom control may declare no inputs or no values, and then no knob is its.
 */
void PageView::assignPots(Component *component, const Control &control)
{
    if (control.inputs.empty() || control.values.empty()) {
        return;
    }

    component->assignPot(control.inputs[0].getPotId(),
                         control.values[0].getPotSteps());

    for (const auto &input : control.inputs) {
        usedPots[input.getPotId()] = true;
    }
}

void PageView::resetUsedPots(void)
{
    for (uint8_t i = 0; i < NR_OF_HW_POTS; i++) {
        usedPots[i] = false;
    }
}

/*--------------------------------------------------------------------------*/
/* The performance page (docs/pinning-performance-plan.md P4): the preset's
 * controls a performance references, each with a component of its own
 * built for this page and put in the reference's cell (control set and
 * pot). The control is the preset's: the value, its function, formatter and
 * MIDI are the one control's, so both pages show the same value and nothing
 * runs twice. A control referenced twice is shown at its first reference. */

const PageView::PerformanceEntry *PageView::entryOf(uint16_t controlId) const
{
    for (const auto &entry : performanceEntries) {
        if (entry.controlId == controlId) {
            return (&entry);
        }
    }
    return (nullptr);
}

void PageView::addPerformance(void)
{
    performanceGroups.reserve(performance->groups.size());
    for (const auto &g : performance->groups) {
        performanceGroups.emplace_back(0,
                                       0,
                                       Rectangle(g.bounds[0], g.bounds[1], g.bounds[2], g.bounds[3]),
                                       g.name.c_str(),
                                       g.colour,
                                       g.highlighted ? Group::Variant::Highlighted
                                                     : Group::Variant::Default);
    }
    for (const auto &group : performanceGroups) {
        if (GroupControl *g = new GroupControl(group)) {
            configureGroup(g, group);
            addAndMakeVisible(g);
        }
    }

    for (auto &reference : performance->references) {
        if (reference.isMulti()) {
            /* a macro (P5): its own component, its values driven by it */
            Rectangle bounds = controlSlotToBounds(reference.slot());
            bounds.setX(bounds.getX() + 6);
            bounds.setY(bounds.getY() + 22);
            bounds.setWidth(bounds.getWidth() - 12);
            PerformanceReference *ref = &reference;
            MacroControl *macro =
                new MacroControl(reference, [this, ref]() { delegate.applyPerformanceMacro(*ref); });
            if (macro) {
                macro->setBounds(bounds);
                addAndMakeVisible(macro);
                macroEntries.push_back({ macro,
                                         (uint8_t)(reference.controlSetId - 1),
                                         (uint8_t)(reference.potId - 1) });
                configureMacro(macroEntries.back());
            }
            continue;
        }
        const Control &control = model->getControl(reference.controlId);
        if (!control.isValid()) {
            System::logger.write(LOG_ERROR,
                                 "performance: no control %d in the preset: skipped",
                                 reference.controlId);
            continue;
        }
        if (entryOf(reference.controlId)) {
            System::logger.write(LOG_ERROR,
                                 "performance: control %d referenced twice: the first kept",
                                 reference.controlId);
            continue;
        }
        /* the cell of the slot, as a control placed by slot */
        Rectangle bounds = controlSlotToBounds(reference.slot());
        bounds.setX(bounds.getX() + 6);
        bounds.setY(bounds.getY() + 22);
        bounds.setWidth(bounds.getWidth() - 12);

        performanceEntries.push_back({ reference.controlId,
                                       (uint8_t)(reference.controlSetId - 1),
                                       (uint8_t)(reference.potId - 1),
                                       bounds });
        addControl(control);
    }
}

void PageView::configurePerformanceControl(ControlComponent *cc, const PerformanceEntry &entry)
{
    const Control &control = cc->getControl();
    const bool active = (entry.controlSetId == controlSetId);

    cc->setBounds(entry.bounds);
    cc->setVisible(true);
    if (controlSetType() == ActiveControlSetType::dim) {
        cc->setDimmed(!active);
    } else if (controlSetType() == ActiveControlSetType::background) {
        cc->setUseAltBackground(active && model->isControlSetIndicatorVisible());
    }
    cc->releasePot();
    if (active && !control.values.empty()) {
        cc->assignPot(entry.potId, control.values[0].getPotSteps());
        usedPots[entry.potId] = true;
    }
}

void PageView::configureMacro(const MacroEntry &entry)
{
    const bool active = (entry.controlSetId == controlSetId);

    if (controlSetType() == ActiveControlSetType::dim) {
        entry.macro->setDimmed(!active);
    }
    entry.macro->releasePot();
    if (active) {
        entry.macro->assignPot(entry.potId, 128);
        usedPots[entry.potId] = true;
    }
}

void PageView::keepLayout(const Control &control)
{
    if (!performance) {
        return;
    }
    const PerformanceEntry *entry = entryOf(control.getId());
    if (!entry) {
        return;
    }
    if (auto cc = dynamic_cast<ControlComponent *>(control.getComponent())) {
        configurePerformanceControl(cc, *entry);
        repaint();
    }
}
