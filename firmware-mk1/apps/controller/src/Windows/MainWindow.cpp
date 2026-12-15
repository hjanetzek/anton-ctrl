#include "MainWindow.h"
#include <cmath>
#include "ContextState.h"
#include "SurfaceOrigin.h"
#include "luaSurface.h"
#include "luaMk2.h"
#include "Profile.h"
#include "CommandManager.h"
#include "ListDetailLayout.h"
#include "ControlComponent.h"
#include "GroupControl.h"
#include "MultiValue.h"
#include "luaExtension.h"
#include "System.h"
#include "SubscribedEvents.h"

MainWindow::MainWindow(Model &newModel, Midi &newMidi, Config &newConfig)
    : model(newModel),
      preset(newModel.presets.preset),
      snapshots(newModel.snapshots),
      presets(newModel.presets),
      midi(newMidi),
      setup(newConfig),
      uiApi(*this),
      pageView(nullptr),
      presetSelectionWindow(nullptr),
      pageSelectionWindow(nullptr),
      detailWindow(nullptr),
      snapshotsWindow(nullptr),
      usbHostWindow(nullptr),
      presetFunctionsWindow(nullptr),
      commandManager(nullptr),
      currentPageId(0),
      currentControlSetId(0),
      rowHalf(0),
      selectedControlId(0),
      rowEventDue(false),
      rowEventOrigin(0),
      selectionEventDue(false),
      selectionEventOrigin(0),
      viewEventDue(false),
      lastViewEventMs(0),
      currentSnapshotBank(0),
      inSleepMode(false),
      controlPort(USB_MIDI_PORT_CTRL),
      subscribedEvents(0)
{
    setName("mainWindow");
    setBounds(0, 25, 1024, 575);
}

void MainWindow::resized(void)
{
}

/*
 * What the configuration says first, and what the instrument has always done
 * when it says nothing. A button means a different thing while a finger is on
 * a knob, so the two are assigned separately.
 */
void MainWindow::onButtonDown(uint8_t buttonId)
{
    if (buttonId >= NR_OF_HW_BUTTONS) {
        return;
    }

    const bool knobIsTouched = (getNumActivePotTouch() > 0);
    const ButtonAction &assigned = knobIsTouched
                                       ? setup.hardwareControl.knobTouch[buttonId]
                                       : setup.hardwareControl.button[buttonId];

    if (commandManager && assigned.isAssigned()
        && commandManager->run(assigned.command, assigned.parameter)) {
        return;
    }

    if (knobIsTouched) {
        if (buttonId == 0) {
            showDetailOfActivePotTouch();
        } else if (buttonId == 1) {
            switchToNextHandleOfActivePotTouch();
        } else if (buttonId == 2) {
            switchToPreviousHandleOfActivePotTouch();
        }
    } else {
        if (buttonId <= 2) {
            uiApi.switchControlSet(buttonId);
        } else if (buttonId == 3) {
            requestAllPatches();
        } else if (buttonId == 4) {
            openSnapshots();
        } else if (buttonId == 5) {
            if (inSleepMode == true) {
                reboot();
            } else {
                openPageSelection();
            }
        }
    }
}

void MainWindow::onButtonUp(uint8_t buttonId)
{
}

void MainWindow::switchOff(void)
{
    if (setup.uiFeatures.keepPresetState
        || setup.uiFeatures.loadPresetStateOnStartup) {
        foregroundMap().keep();
    }
    for (int i = 0; i < 16000; i += 128) {
        Hardware::screen.setBacklightbrightness(i);
        delay(10);
    }
    Hardware::screen.setBacklightbrightness(65535);
    System::tasks.enableSleepMode();
    usb_stop();
    usbHost.stop();
    inSleepMode = true;
}

void MainWindow::reboot(void)
{
    Hardware::reset();
}

bool MainWindow::switchPage(uint8_t pageId)
{
    if (preset->getPage(pageId).isToBeDisplayed()) {
        return (switchPage(pageId, getModeControlSet(pageId)));
    }
    return (false);
}

/* Which control set the configured mode opens a page on. */
uint8_t MainWindow::getModeControlSet(uint8_t pageId) const
{
    const Page &page = preset->getPage(pageId);

    switch (setup.uiFeatures.activeControlSetMode) {
        case ActiveControlSetMode::local:
            return (page.getCurrentControlSetId());
        case ActiveControlSetMode::custom:
            return (page.getDefaultControlSetId());
        default:
            return (currentControlSetId);
    }
}

/* What a preset opens on: what the mode says, if the page can use it. */
uint8_t MainWindow::getEntryControlSet(uint8_t pageId) const
{
    return (preset->getUsableControlSetId(pageId, getModeControlSet(pageId)));
}

/* The set the page is showing or, for a page that is not on the screen, the
 * one it would open on. */
uint8_t MainWindow::getControlSetForPage(uint8_t pageId)
{
    const Page &page = preset->getPage(pageId);

    if (page.isControlSetLocked()) {
        return (page.getLockedControlSetId());
    }

    return ((pageId == currentPageId) ? currentControlSetId
                                      : getModeControlSet(pageId));
}

bool MainWindow::switchPage(uint8_t pageId, uint8_t controlSetId)
{
    /* Whoever asked: a page holding a control set is entered on that set. */
    Page &page = preset->getPage(pageId);

    if (page.isControlSetLocked()) {
        controlSetId = page.getLockedControlSetId();
    }

    uint8_t prevCurrentPageId = currentPageId;

    /* a page switch closes the detail page shown over the page */
    if (prevCurrentPageId != pageId) {
        closeDetailPage();
    }
    currentPageId = pageId;
    currentControlSetId = controlSetId;
    /* a page asked for: the performance page is left */
    performanceShown = false;

    /* The surface: the upper row of the set the page opens on, and nothing
     * selected - both reported, with the origin of what switched the page. */
    rowHalf = 0;
    selectedControlId = 0;
    rowChanged();
    selectionChanged();

    if (page.isValid()) {
        page.setCurrentControlSetId(controlSetId);
    }

    System::logger.write(LOG_ERROR,
                         "switchPage: Page switched: page=%d, controlSetId=%d",
                         currentPageId,
                         currentControlSetId);

    displayPage();
    pageViewChanged();

    if (prevCurrentPageId != currentPageId) {
        if (subscribedEvents & SubscribedEvents::pages) {
            if (lua_State *L = lua()) {
                pages_onChange(L, currentPageId, prevCurrentPageId);
                events_onPageChange(L, currentPageId, prevCurrentPageId);
            }
        }
    }
    return (true);
}

bool MainWindow::switchPageNext(void)
{
    for (uint8_t i = (currentPageId + 1); i <= NR_OF_PAGES; i++) {
        if (preset->getPage(i).isToBeDisplayed()) {
            switchPage(i);
            return (true);
        }
    }
    return (false);
}

bool MainWindow::switchPagePrev(void)
{
    for (int8_t i = (currentPageId - 1); i > 0; i--) {
        if (preset->getPage(i).isToBeDisplayed()) {
            switchPage(i);
            return (true);
        }
    }
    return (false);
}

bool MainWindow::switchControlSet(uint8_t controlSetId)
{
    if (preset->getPage(currentPageId).isControlSetLocked()) {
        return (false);
    }

    if (0 <= controlSetId && controlSetId <= 2) {
        if (pageView) {
            pageView->setControlSet(controlSetId);
        }
        /* a control set is entered on its upper row */
        if ((controlSetId != currentControlSetId) || (rowHalf != 0)) {
            if (controlSetId != currentControlSetId) {
                /* the knobs turn other controls now */
                pageViewChanged();
            }
            rowHalf = 0;
            currentControlSetId = controlSetId;
            rowChanged();
        }
        currentControlSetId = controlSetId;

        Page &page = preset->getPage(currentPageId);

        if (page.isValid()) {
            page.setCurrentControlSetId(controlSetId);
        }
        return (true);
    }
    return (false);
}

/* Through setControlSet() because the highlight is spread over the controls
 * as well as the page, and that already visits all of them. */
void MainWindow::refreshControlSetIndicator(void)
{
    if (pageView) {
        pageView->setControlSet(currentControlSetId);
    }
}

void MainWindow::openDetail(uint16_t controlId)
{
    const Control &control = preset->getControl(controlId);
    if (control.hasDetail()) {
        detailWindow = DetailWindow::createDetailWindow(control, *this);
        detailWindow->setBounds(getDetailBounds(control));
    }
}

/*
 * A detail page (an Anton extension): its panel over the current page, a
 * window of its own, so the knobs and touches are its controls' while it
 * is open (the PotBroadcaster and the touch task serve the active window).
 */
bool MainWindow::showDetailPage(uint8_t pageId)
{
    const Page &page = preset->getPage(pageId);

    if (!page.isValid() || !page.isDetail() || (pageId == currentPageId)) {
        return (false);
    }
    const uint8_t previous = preset->getDetailPageId();

    retireDetailPageWindow();
    preset->setDetailPageId(pageId);
    openDetailPageWindow();
    pageViewChanged();
    System::logger.write(LOG_INFO, "detail page %d shown over page %d", pageId, currentPageId);
    if (lua_State *L = lua()) {
        pages_onDetailChange(L, pageId, previous);
    }
    return (true);
}

bool MainWindow::closeDetailPage(void)
{
    const uint8_t previous = preset->getDetailPageId();
    const bool shown = previous || detailPageWindow;

    preset->setDetailPageId(0);
    retireDetailPageWindow();
    if (shown) {
        pageViewChanged();
    }
    if (previous) {
        if (lua_State *L = lua()) {
            pages_onDetailChange(L, 0, previous);
        }
    }
    return (shown);
}

void MainWindow::openDetailPageWindow(void)
{
    /* the control's detail and the page selection give way */
    closeDetail();
    closePageSelection();
    detailPageWindow = new DetailPageWindow(*preset, preset->getDetailPageId(), *this);
}

/* out of the window manager now (the knobs and touches go back to the page),
 * deleted later (flushSurfaceEvents) */
void MainWindow::retireDetailPageWindow(void)
{
    if (!detailPageWindow) {
        return;
    }
    detailPageWindow->retire();
    retiredDetailPages.push_back(detailPageWindow);
    detailPageWindow = nullptr;
}

/* the retired detail windows deleted (false: there were none); never from
 * inside one of their own controls' callbacks */
bool MainWindow::deleteRetiredDetailPages(void)
{
    if (retiredDetailPages.empty()) {
        return (false);
    }
    std::vector<DetailPageWindow *> retired;
    retired.swap(retiredDetailPages);
    for (DetailPageWindow *window : retired) {
        System::logger.write(LOG_INFO, "detail page %d: its window deleted",
                             window->getPageId());
        Window::close(window);
    }
    return (true);
}

void MainWindow::lockDetail(void)
{
    if (detailWindow) {
        detailWindow->setLocked();
    }
}

void MainWindow::closeDetail(void)
{
    Window::close(detailWindow);
    detailWindow = nullptr;
}

void MainWindow::openPresetSelection(void)
{
    presetSelectionWindow = PresetSelectionWindow::createPresetSelectionWindow(
        presets, setup.presetBanks, uiApi);
}

void MainWindow::closePresetSelection(void)
{
    Window::close(presetSelectionWindow);
    presetSelectionWindow = nullptr;
}

Performance *MainWindow::foregroundPerformance(void) const
{
    PresetContext *context = preset ? preset->context : nullptr;

    if (!context || !context->state || !context->state->performance.isPresent()) {
        return (nullptr);
    }
    return (&context->state->performance);
}

/*
 * Toggle Performance (UG p70): the preset's performance page in place of the
 * page shown, or back to that page. The control set stays. While it is
 * shown, currentPageId is still the preset page (pages.getActive(), 02 52
 * and the page events speak of it [I]); no 7E 06 is sent for the toggle.
 */
bool MainWindow::togglePerformance(void)
{
    if (!performanceShown && !foregroundPerformance()) {
        return (false);
    }
    closeAllWindows();
    performanceShown = !performanceShown;
    System::logger.write(LOG_INFO,
                         "performance: %s",
                         performanceShown ? "shown" : "left, back to the page");
    displayPage();
    pageViewChanged();
    return (true);
}

/*
 * A macro's value (0-127) applied to its value references (PERF p6-7, UG
 * p69). The arithmetic, as the docs leave it open [I]:
 *  - setValue: the value set to min + macro / 127 * (max - min) of its own
 *    range, as a knob sets it (stored, MIDI, function, 7E 63);
 *  - modulate: sent, not stored (parameterMap.modulate): the stored MIDI
 *    value plus depth / 100 * macro / 127 of the message's MIDI range,
 *    clamped; at macro 0 the stored value goes out again;
 *  - dataPipe: the same with the pipe's last sample as a further factor
 *    (-1..1 for Send LFO's: the offset may be negative), depth 100 unless
 *    the file gives one; nothing is sent at macro 0.
 * A base value changed meanwhile goes out unmodulated until the macro or
 * the pipe next moves.
 */
void MainWindow::applyPerformanceMacro(PerformanceReference &reference)
{
    for (size_t i = 0; i < reference.valueRefs.size(); i++) {
        applyMacroValue(reference, i);
    }
}

void MainWindow::applyMacroValue(PerformanceReference &reference, size_t index)
{
    const PerformanceValueRef &ref = reference.valueRefs[index];
    const Control &control = preset->getControl(ref.controlId);

    if (!control.isValid()) {
        return;
    }
    const ControlValue *cv = nullptr;
    for (uint8_t i = 0; i < control.values.size(); i++) {
        if (strcmp(control.translateValueId(i), ref.valueId.c_str()) == 0) {
            cv = &control.values[i];
            break;
        }
    }
    if (!cv) {
        return;
    }
    const float macro = reference.macroValue / 127.0f;
    const Message &message = cv->message;

    if (ref.mode == PerformanceValueRef::Mode::setValue) {
        const int32_t value =
            cv->getMin() + (int32_t)lroundf(macro * (cv->getMax() - cv->getMin()));
        changeSurfaceValue(ref.controlId, ref.valueId.c_str(), SurfaceValueChange::value, value);
        return;
    }
    if ((ref.mode == PerformanceValueRef::Mode::dataPipe) && (reference.macroValue == 0)) {
        return;
    }
    const float range = (float)(message.getMidiMax() - message.getMidiMin());
    const float signal = (ref.mode == PerformanceValueRef::Mode::dataPipe)
                             ? reference.pipeSignal[index]
                             : 1.0f;
    foregroundMap().modulateValue(message.getDeviceId(),
                                  message.getType(),
                                  message.getParameterNumber(),
                                  macro * signal * range / 100.0f,
                                  (int8_t)ref.depth);
}

/* the performance read again: the page shown follows (left when there is
 * no longer one) */
void MainWindow::performanceChanged(void)
{
    if (!performanceShown) {
        return;
    }
    if (!foregroundPerformance()) {
        performanceShown = false;
    }
    if (pageView) {
        displayPage();
        pageViewChanged();
    }
}

void MainWindow::openMainMenu(void)
{
    if (!commandManager || mainMenuWindow) {
        return;
    }
    mainMenuWindow = MainMenuWindow::createMainMenuWindow(*commandManager, uiApi);
}

void MainWindow::closeMainMenu(void)
{
    if (mainMenuWindow) {
        Window::close(mainMenuWindow);
        mainMenuWindow = nullptr;
        repaintPage();
    }
}

/*
 * The swipes of UG p30, p70, p74: down from the left the preset menu, from
 * the centre the performance page, from the right the main menu - each a
 * toggle: a swipe down with a window open closes it (UG p30: "swipe down
 * again to close it"). Up: the page selection, in place of the mk2's bottom
 * menu of page buttons [I].
 */
void MainWindow::handleSwipe(bool down, uint8_t zone)
{
    const bool windowOpen = detailWindow || detailPageWindow || presetSelectionWindow
                            || pageSelectionWindow
                            || usbHostWindow || snapshotsWindow || presetFunctionsWindow
                            || mainMenuWindow;

    if (!down) {
        if (!windowOpen) {
            openPageSelection();
        }
        return;
    }
    if (windowOpen) {
        closeAllWindows();
        return;
    }
    if (zone == 0) {
        openPresetFunctions();
    } else if (zone == 1) {
        togglePerformance();
    } else {
        openMainMenu();
    }
}

void MainWindow::setDefaultValues(void)
{
    for (auto &control : preset->controls) {
        for (auto &value : control.values) {
            if (value.isDefaultGiven()) {
                control.setDefaultValue(value, true);
            }
        }
    }
}

/*
 * RANDOMIZE (UG p72): a fader or number anywhere in its range, a list one of
 * its items, a pad on or off - each value set as a knob sets it (MIDI, the
 * function, 7E 63). Relative values have no value to set and are left.
 */
void MainWindow::randomizeValues(void)
{
    for (auto &control : preset->controls) {
        for (auto &cv : control.values) {
            const Message &message = cv.message;

            if (cv.isRelative() || (message.getType() == Message::Type::relcc)
                || (message.getType() == Message::Type::none)
                || (control.getType() == Control::Type::Relative)
                || (control.getType() == Control::Type::Custom)
                || (control.getType() == Control::Type::TextBox)) {
                continue;
            }
            int32_t display;
            if (control.getType() == Control::Type::List) {
                const Overlay *overlay = cv.getOverlay();
                if (!overlay || (overlay->getNumItems() == 0)) {
                    continue;
                }
                display = rand() % (overlay->getMaxIndex() + 1);
            } else if (control.getType() == Control::Type::Pad) {
                display = (rand() & 1) ? cv.getMax() : cv.getMin();
            } else {
                display = cv.getMin() + (rand() % (cv.getMax() - cv.getMin() + 1));
            }
            foregroundMap().setValue(message.getDeviceId(),
                                     message.getType(),
                                     message.getParameterNumber(),
                                     cv.translateValue((int16_t)display),
                                     Origin::internal);
        }
    }
}

void MainWindow::presetPinChanged(void)
{
    if (pageSelectionWindow) {
        pageSelectionWindow->repaint();
    }
    if (presetFunctionsWindow) {
        presetFunctionsWindow->repaint();
    }
}

void MainWindow::openPageSelection(void)
{
    pageSelectionWindow = PageSelectionWindow::createPageSelectionWindow(
        preset->pages, currentPageId, uiApi);
}

void MainWindow::closePageSelection(void)
{
    Window::close(pageSelectionWindow);
    pageSelectionWindow = nullptr;
}

void MainWindow::openUsbHostPorts(void)
{
    usbHostWindow = UsbHostWindow::createUsbHostWindow(uiApi);
}

void MainWindow::closeUsbHostPorts(void)
{
    Window::close(usbHostWindow);
    usbHostWindow = nullptr;
}

void MainWindow::openSnapshots(void)
{
    snapshotsWindow = SnapshotsWindow::createSnapshotsWindow(
        uiApi, preset->getProjectId(), currentSnapshotBank);
}

void MainWindow::closeSnapshots(void)
{
    Window::close(snapshotsWindow);
    snapshotsWindow = nullptr;
    repaintPage();
}

void MainWindow::openPresetFunctions(void)
{
    /* Nothing to run them with means nothing to put in the window: every one
     * of its buttons is a command. */
    if (!commandManager) {
        return;
    }

    presetFunctionsWindow = PresetFunctionsWindow::createPresetFunctionsWindow(
        *commandManager, uiApi, preset->getName());
}

void MainWindow::closePresetFunctions(void)
{
    Window::close(presetFunctionsWindow);
    presetFunctionsWindow = nullptr;
    repaintPage();
}

void MainWindow::openDetailOfActivePotTouch(void)
{
    showDetailOfActivePotTouch();
}

void MainWindow::switchHandleNext(void)
{
    switchToNextHandleOfActivePotTouch();
}

void MainWindow::switchHandlePrev(void)
{
    switchToPreviousHandleOfActivePotTouch();
}

void MainWindow::repaintPage(void)
{
    repaint();
}

void MainWindow::refreshControl(const Control &control)
{
    Component *c = control.getComponent();

    if (ControlComponent *cc = dynamic_cast<ControlComponent *>(c)) {
        cc->syncComponentProperties();
        if (pageView) {
            pageView->keepLayout(control);
        }
        cc->repaint();
    }
}

bool MainWindow::loadPreset(LocalFile &file)
{
    /* a new preset in the slot: its pin ends (UG p73), and a pinned one in
     * the background is not resumed in place of the new file */
    presets.slotReplaced(presets.getPresetId());
    System::tasks.enableSpinner();
    switchPreset(presets.getCurrentBankNumber(), presets.getCurrentSlot());
    System::tasks.disableSpinner();

    return (preset->isValid());
}

bool MainWindow::loadLua(LocalFile &file)
{
    if (isLuaValid(System::context.getCurrentLuaFile())) {
        if (preset->isValid()) {
            presets.runUploadedLuaScript();
            closeAllWindows();
            switchPage(1, getEntryControlSet(1));
            return (true);
        }
    }
    return (false);
}

bool MainWindow::loadConfig(LocalFile &file)
{
    return (true);
}

void MainWindow::setControlVisible(uint16_t controlId, bool shouldBeVisible)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        if (control.isVisible() != shouldBeVisible) {
            control.setVisible(shouldBeVisible);
            controlViewChanged(control);
            if (Component *component = control.getComponent()) {
                component->setVisible(shouldBeVisible);

                if (currentControlSetId == control.getControlSetId()) {
                    if (shouldBeVisible) {
                        if (!control.inputs.empty()
                            && !control.values.empty()) {
                            component->assignPot(
                                control.inputs[0].getPotId(),
                                control.values[0].getPotSteps());
                        }
                    } else {
                        component->releasePot();
                    }
                }
                if (pageView) {
                    pageView->keepLayout(control);
                }
            }
        }
    }
}

void MainWindow::setControlName(uint16_t controlId, const char *newName)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        controlViewChanged(control);
        control.setName(newName);
        refreshControl(control);
    }
}

void MainWindow::setControlColour(uint16_t controlId, uint32_t newColour)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        controlViewChanged(control);
        control.setColour(newColour);
        refreshControl(control);
    }
}

/**
 * @brief Gives a control a different shape.
 *
 * Unlike a colour or a name, the variant decides which component is built for
 * the control - a fader, a dial, a checkbox - so the one on screen has to go
 * and a new one be built in its place. That is the same pair of calls a control
 * moved to another page already makes.
 *
 * A control on another page has no component to replace; the variant is stored
 * and the right component is built when that page is next displayed.
 */
void MainWindow::setControlVariant(uint16_t controlId, uint8_t newVariant)
{
    Control &control = preset->getControl(controlId);

    if (!control.isValid()
        || (control.getVariant() == (Control::Variant)newVariant)) {
        return;
    }

    control.setVariant((Control::Variant)newVariant);
    controlViewChanged(control);

    if (pageView && (performanceShown || (control.getPageId() == currentPageId))) {
        pageView->removeControl(control);
        pageView->addControl(control);
        pageView->repaint();
    }
}

void MainWindow::setControlPot(uint16_t controlId,
                               uint8_t newControlSetId,
                               uint8_t newPotId)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        controlViewChanged(control);
        System::logger.write(LOG_ERROR,
                             "set pot: controlSet=%d, pot=%d",
                             newControlSetId,
                             newPotId);
        control.setControlSetId(newControlSetId - 1);
        if (!control.inputs.empty()) {
            control.inputs[0].setPotId(newPotId - 1);
        }

        if (pageView) {
            pageView->reassignComponent(control);
        }
    }
}

void MainWindow::setControlBounds(uint16_t controlId, const Rectangle &bounds)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        controlViewChanged(control);
        control.setBounds(bounds);
        if (Component *component = control.getComponent()) {
            component->setBounds(bounds);
            if (pageView) {
                pageView->keepLayout(control);
            }
            repaintPage();
        }
    }
}

void MainWindow::setControlSlot(uint16_t controlId, uint8_t newSlot)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        controlViewChanged(control);
        uint8_t newPotId = (newSlot - 1) % Preset::MaxNumPots;
        uint8_t newControlSetId = (newSlot - 1) / Preset::MaxNumPots;
        Rectangle bounds = controlSlotToBounds(newSlot);
        // adjust position from parent group slot
        bounds.setX(bounds.getX() + 6);
        bounds.setY(bounds.getY() + 22);
        bounds.setWidth(bounds.getWidth() - 12);

        control.setBounds(bounds);
        control.setVisible(true);
        if (!control.inputs.empty()) {
            control.inputs[0].setPotId(newPotId);
        }
        control.setControlSetId(newControlSetId);

        if (Component *component = control.getComponent()) {
            component->setBounds(bounds);
            component->setVisible(true);

            if (pageView) {
                pageView->reassignComponent(control);
                pageView->keepLayout(control);
            }
        }
    }
}

void MainWindow::setControlSlot(uint16_t controlId,
                                uint8_t newPageId,
                                uint8_t newSlot)
{
    Control &control = preset->getControl(controlId);
    auto originalPageId = control.getPageId();

    if (control.isValid()) {
        preset->moveControlToSlot(controlId, newPageId, newSlot);
        if ((originalPageId == currentPageId) || (newPageId == currentPageId)) {
            pageViewChanged();
        }

        /* no page view yet (Lua's preset->onLoad runs before the first page
         * is built): the model is updated, and the view is made from it */
        if (!pageView) {
            return;
        }
        /* the performance page keeps its references where they are */
        if (performanceShown) {
            pageView->keepLayout(control);
            return;
        }
        if (newPageId != originalPageId) {
            if (newPageId == currentPageId) {
                pageView->addControl(control);
            } else {
                pageView->removeControl(control);
            }
        } else {
            pageView->moveControl(control);
        }
    }
}

void MainWindow::setControlValueLabel(uint16_t controlId,
                                      const char *valueId,
                                      const char *text)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        controlViewChanged(control);
        auto handleId = control.translateValueId(valueId);
        control.getValue(handleId).setLabel(text);
        refreshControl(control);
    }
}

void MainWindow::setControlValueLabel(uint16_t controlId,
                                      uint8_t handleId,
                                      const char *text)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        controlViewChanged(control);
        handleId = Control::constraintValueId(control.getType(), handleId);
        control.getValue(handleId).setLabel(text);
        refreshControl(control);
    }
}

void MainWindow::setControlValueOverlay(uint16_t controlId,
                                        uint8_t handleId,
                                        uint8_t newOverlayId)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        controlViewChanged(control);
        handleId = Control::constraintValueId(control.getType(), handleId);
        auto &controlValue = control.getValue(handleId);
        controlValue.setOverlay(preset->getOverlay(newOverlayId));
        refreshControl(control);
    }
}

void MainWindow::setControlValueMin(uint16_t controlId,
                                    uint8_t handleId,
                                    int16_t newMin)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        controlViewChanged(control);
        handleId = Control::constraintValueId(control.getType(), handleId);
        auto &controlValue = control.getValue(handleId);
        controlValue.setMin(newMin);
        refreshControl(control);
    }
}

void MainWindow::setControlValueMax(uint16_t controlId,
                                    uint8_t handleId,
                                    int16_t newMax)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        controlViewChanged(control);
        handleId = Control::constraintValueId(control.getType(), handleId);
        auto &controlValue = control.getValue(handleId);
        controlValue.setMax(newMax);
        refreshControl(control);
    }
}

void MainWindow::setControlValueRange(uint16_t controlId,
                                      uint8_t handleId,
                                      int16_t newMin,
                                      int16_t newMax,
                                      int16_t newDefault,
                                      bool updateMesage)
{
    Control &control = preset->getControl(controlId);

    if (control.isValid()) {
        controlViewChanged(control);
        auto &controlValue = control.getValue(handleId);
        controlValue.setMin(newMin);
        controlValue.setMax(newMax);
        controlValue.setDefault(newDefault);
        if (updateMesage) {
            controlValue.message.setMidiMin(newMin);
            controlValue.message.setMidiMax(newMax);
        }
        refreshControl(control);
    }
}

/* A group of the current page changed: the page view (01 52) lists the
 * page's groups, so 7E 62 follows (docs/surface-link.md 6c). */
void MainWindow::groupViewChanged(const Group &group)
{
    if (group.getPageId() == currentPageId) {
        pageViewChanged();
    }
}

void MainWindow::setGroupLabel(uint16_t groupId, const char *newLabel)
{
    Group &group = preset->getGroup(groupId);
    if (group.isValid()) {
        group.setLabel(newLabel);
        groupViewChanged(group);

        if (strlen(newLabel) == 0) {
            group.setVisible(false);
            if (Component *component = group.getComponent()) {
                component->setVisible(false);
                repaintPage();
            }
        } else {
            if (Component *component = group.getComponent()) {
                if (GroupControl *gc =
                        dynamic_cast<GroupControl *>(component)) {
                    /* The component keeps its own copy of the label - the
                     * group's lives in the display's memory - so it is told
                     * the new text rather than merely repainted. */
                    gc->setLabel(newLabel);
                }
            }
        }
    }
}

void MainWindow::setGroupColour(uint16_t groupId, uint32_t newColour)
{
    Group &group = preset->getGroup(groupId);
    if (group.isValid()) {
        group.setColour(newColour);
        groupViewChanged(group);
        if (Component *component = group.getComponent()) {
            component->repaint();
        }
    }
}

void MainWindow::setGroupVisible(uint16_t groupId, bool shouldBeVisible)
{
    Group &group = preset->getGroup(groupId);
    if (group.isValid()) {
        if (group.isVisible() != shouldBeVisible) {
            group.setVisible(shouldBeVisible);
            groupViewChanged(group);
            if (Component *component = group.getComponent()) {
                component->setVisible(shouldBeVisible);
                repaintPage();
            }
        }
    }
}

void MainWindow::setGroupBounds(uint16_t groupId, const Rectangle &bounds)
{
    Group &group = preset->getGroup(groupId);
    if (group.isValid()) {
        group.setBounds(bounds);
        groupViewChanged(group);
        if (Component *component = group.getComponent()) {
            component->setBounds(bounds);
            repaintPage();
        }
    }
}

/* The slot arithmetic is helpers.cpp's (groupSlotToBounds and friends),
 * which the background contexts share (BackgroundDelegate). */
void MainWindow::setGroupSlot(uint16_t groupId,
                              uint8_t newSlot,
                              uint8_t newWidth,
                              uint8_t newHeight)
{
    Group &group = preset->getGroup(groupId);
    if (group.isValid()) {
        setGroupBounds(groupId, groupSlotToBounds(newSlot, newWidth, newHeight));
    }
}

void MainWindow::setGroupHorizontalSpan(uint16_t groupId, uint8_t newWidth)
{
    Group &group = preset->getGroup(groupId);
    if (group.isValid()) {
        const Rectangle bounds = group.getBounds();

        setGroupBounds(groupId,
                       groupBoundsWithWidth(
                           bounds, controlBoundsToSlot(bounds), newWidth));
    }
}

void MainWindow::setGroupVerticalSpan(uint16_t groupId, uint8_t newHeight)
{
    Group &group = preset->getGroup(groupId);
    if (group.isValid()) {
        const Rectangle bounds = group.getBounds();

        setGroupBounds(groupId,
                       groupBoundsWithHeight(
                           bounds, controlBoundsToSlot(bounds), newHeight));
    }
}

void MainWindow::setGroupVariant(uint16_t groupId, uint8_t newVariant)
{
    Group &group = preset->getGroup(groupId);
    if (group.isValid()) {
        group.setVariant((Group::Variant)newVariant);
        groupViewChanged(group);

        /* The component reads the variant off the group when it paints, so
         * there is nothing to push into it - and nothing to get wrong: this
         * used to hand a variant number to a setter taking a bool, which made
         * every variant but Default highlighted. */
        if (group.getComponent()) {
            repaintPage();
        }
    }
}

void MainWindow::setPageName(uint8_t pageId, const char *newName)
{
    Page &page = preset->getPage(pageId);
    if (page.isValid()) {
        page.setName(newName);
        /* the page list of 02 52 has every page's name */
        pageViewChanged();

        if ((currentPageId == page.getId()) && pageView) {
            pageView->changePageName(newName);
        }
    }
}

void MainWindow::setInfoText(const char *newText)
{
    model.info.setText(newText);
    if (pageView) {
        pageView->setInfoText(newText);
    }
}

const char *MainWindow::getInfoText(void) const
{
    return (model.info.getText());
}

void MainWindow::setRamPercentage(uint8_t newPercentage)
{
    if (pageView) {
        pageView->setRamPercentage(newPercentage);
    }
}

void MainWindow::sendSnapshotList(uint8_t port, const char *projectId)
{
    System::logger.write(
        LOG_ERROR, "sendSnapshotList: projectId=%s", projectId);
    snapshots.sendList(port, projectId);
}

void MainWindow::sendSnapshot(uint8_t port,
                              const char *projectId,
                              uint8_t bankNumber,
                              uint8_t slot)
{
    System::logger.write(LOG_ERROR,
                         "sendSnapshot: projectId=%s, bankNumber=%d, slot=%d",
                         projectId,
                         bankNumber,
                         slot);
    snapshots.sendSnapshot(port, projectId, bankNumber, slot);
}

void MainWindow::sendPresetList(uint8_t port)
{
    System::logger.write(LOG_ERROR, "sendPresetList");
    presets.sendList(port);
}

void MainWindow::sendPresetSlotInfo(uint8_t port,
                                    uint8_t bankNumber,
                                    uint8_t slot)
{
    presets.sendSlotInfo(port, bankNumber, slot);
}

void MainWindow::reloadPreset(void)
{
    switchPreset(presets.getCurrentBankNumber(), presets.getCurrentSlot());
}

void MainWindow::enableMidiLearn(void)
{
    System::logger.write(LOG_ERROR, "enableMidiLearn");
    System::context.setMidiLearn(true);
}

void MainWindow::disableMidiLearn(void)
{
    System::logger.write(LOG_ERROR, "disableMidiLearn");
    System::context.setMidiLearn(false);
}

void MainWindow::scheduleSwitchPreset(uint8_t bankNumber, uint8_t slot)
{
    presets.setPendingBankNumberAndSlot(bankNumber, slot);
}

void MainWindow::switchPreset(uint8_t bankNumber, uint8_t slot)
{
    System::logger.write(LOG_ERROR,
                         "switchPreset: bankNumber=%d, slot=%d, id=%d",
                         bankNumber,
                         slot,
                         bankNumber * Preset::MaxNumPots + slot);

        /* Everything on screen holds references into the preset - a detail
     * window keeps the Control it shows - so it all goes before the preset
     * does, not after. A detail page shown is the preset's state: a pinned
     * preset going to the background keeps it (a load starts without): its
     * window goes, the state stays, and its script is not told. */
    retireDetailPageWindow();
    const uint8_t keptDetailPageId = preset->getDetailPageId();
    preset->setDetailPageId(0);
    closeAllWindows();
    preset->setDetailPageId(keptDetailPageId);
    /* and the retired detail windows deleted now, not at the next
     * flushSurfaceEvents: their components hold the preset's controls (a
     * momentary pad's destructor sends its off value through the preset's
     * map), and the preset leaving the screen may end before that (a
     * source reloaded or unloaded while on screen: the library's next pass
     * ends the old context, at times before the 1 ms task has run; on
     * musl the pad's destructor then crashed in the freed map) */
    deleteRetiredDetailPages();

    // Free the memory used by the active page
    if (pageView) {
        delete pageView;
        pageView = nullptr;
    }

    if (!presets.loadPresetById(bankNumber * Preset::MaxNumPots + slot)) {
        /* Whatever went wrong - a version this firmware does not read, a
         * file that is not there, a document that will not parse - this is
         * the one thing the user is told, so it had better not name a cause
         * it does not know. It said "out of memory!" and sent at least one
         * person looking for a memory problem that was not there. */
        setInfoText("preset could not be loaded");
    } else {
        setInfoText("");
        if (!snapshots.initialise(preset->getProjectId())) {
            System::logger.write(
                LOG_ERROR,
                                "MainWindow::switchPreset: cannot initialize snapshot storage");
        }
    }
    if (presets.wasResumed() && preset->context && preset->context->state) {
        /* a pinned preset back on screen: the page, control set and info
         * text it had, or set from its script meanwhile */
        const BackgroundDelegate &kept = preset->context->state->background;
        const uint8_t detailPageId = preset->getDetailPageId();
        setInfoText(kept.getInfoText());
        preset->setDetailPageId(0);
        switchPage(kept.getCurrentPageId(), kept.getCurrentControlSetId());
        /* and the detail page it showed (nothing changed for its script) */
        if (detailPageId) {
            preset->setDetailPageId(detailPageId);
            openDetailPageWindow();
            pageViewChanged();
        }
        return;
    }
    switchPage(1, getEntryControlSet(1));
}

void MainWindow::switchPresetNext(void)
{
    auto presetId = presets.getPresetId();

    if (presetId < 71) {
        presetId++;
        switchPreset(presetId / 12, presetId % 12);
    }
}

void MainWindow::switchPresetPrev(void)
{
    auto presetId = presets.getPresetId();

    if (presetId > 0) {
        presetId--;
        switchPreset(presetId / 12, presetId % 12);
    }
}

void MainWindow::switchPresetBank(uint8_t bankNumber)
{
    System::logger.write(
        LOG_ERROR, "switchPresetBank: bankNumber=%d", bankNumber);
    presets.setCurrentBankNumber(bankNumber);
}

void MainWindow::setSnapshotSlot(const char *projectId,
                                 uint8_t bankNumber,
                                 uint8_t slot)
{
    System::logger.write(
        LOG_ERROR,
        "setSnapshotSlot: projectId=%s, bankNumber=%d, slot=%d",
        projectId,
        bankNumber,
        slot);
    snapshots.setDestProjectId(projectId);
    snapshots.setDestBankNumber(bankNumber);
    snapshots.setDestSlot(slot);
}

void MainWindow::setPresetSlot(uint8_t bankNumber, uint8_t slot)
{
    System::logger.write(
        LOG_ERROR, "setPresetSlot: bankNumber=%d, slot=%d", bankNumber, slot);
    presets.setCurrentBankNumber(bankNumber);
    presets.setCurrentSlot(slot);
}

void MainWindow::loadSnapshot(const char *projectId,
                              uint8_t bankNumber,
                              uint8_t slot)
{
    System::logger.write(
        LOG_ERROR,
        "loading snapshot: projectId=%s, bankNumber=%d, slot=%d",
        projectId,
        bankNumber,
        slot);
    snapshots.sendSnapshotMessages(projectId, bankNumber, slot);
    sendAllControls();
    snapshots_onLoad(lua(), bankNumber, slot);
}

void MainWindow::saveSnapshot(const char *projectId,
                              uint8_t bankNumber,
                              uint8_t slot,
                              const char *newName,
                              uint32_t newColour)
{
    System::logger.write(
        LOG_ERROR,
        "saving snapshot: projectId=%s, bankNumber=%d, slot=%d, name=%s, colour=%d",
        projectId,
        bankNumber,
        slot,
        newName,
        newColour);
    snapshots.saveSnapshot(projectId, bankNumber, slot, newName, newColour);

    if (snapshotsWindow && strcmp(projectId, preset->getProjectId()) == 0) {
        snapshotsWindow->snapshotSaved(bankNumber, slot, newName, newColour);
    }
}

void MainWindow::updateSnapshot(const char *projectId,
                                uint8_t bankNumber,
                                uint8_t slot,
                                const char *name,
                                uint32_t colour)
{
    System::logger.write(
        LOG_ERROR,
        "updateSnapshot: projectId=%s, bankNumber=%d, slot=%d, name=%s, colour=%06x",
        projectId,
        bankNumber,
        slot,
        name,
        colour);
    snapshots.updateSnapshot(projectId, bankNumber, slot, name, colour);
    if (snapshotsWindow && strcmp(projectId, preset->getProjectId()) == 0) {
        snapshotsWindow->snapshotSaved(bankNumber, slot, name, colour);
    }
}

bool MainWindow::updatePresetSlot(uint8_t bankNumber,
                                  uint8_t slot,
                                  const char *presetPath)
{
    System::logger.write(
        LOG_ERROR,
        "updatePresetSlot: bankNumber=%d, slot=%d, presetPath=%s",
        bankNumber,
        slot,
        presetPath);

    uint8_t presetId = Presets::convertToPresetId(bankNumber, slot);
    bool success = presets.updateSlot(presetId, presetPath);
    switchPreset(bankNumber, slot);
    return (success);
}

void MainWindow::removeSnapshot(const char *projectId,
                                uint8_t bankNumber,
                                uint8_t slot)
{
    System::logger.write(LOG_ERROR,
                         "removeSnapshot: projectId=%s, bankNumber=%d, slot=%d",
                         projectId,
                         bankNumber,
                         slot);
    snapshots.removeSnapshot(projectId, bankNumber, slot);
    if (snapshotsWindow && strcmp(projectId, preset->getProjectId()) == 0) {
        snapshotsWindow->snapshotRemoved(bankNumber, slot);
    }
}

void MainWindow::swapSnapshots(const char *projectId,
                               uint8_t sourceBankNumber,
                               uint8_t sourceSlot,
                               uint8_t destBankNumber,
                               uint8_t destSlot)
{
    System::logger.write(
        LOG_ERROR,
        "swapSnapshots: projectId=%s, sourceBankNumber=%d, sourceSlot=%d, destBankNumber=%d, destSlot=%d",
        projectId,
        sourceBankNumber,
        sourceSlot,
        destBankNumber,
        destSlot);
    snapshots.swapSnapshot(
        projectId, sourceBankNumber, sourceSlot, destBankNumber, destSlot);
    if (snapshotsWindow && strcmp(projectId, preset->getProjectId()) == 0) {
        snapshotsWindow->snapshotsSwapped(
            sourceBankNumber, sourceSlot, destBankNumber, destSlot);
    }
}

bool MainWindow::importSnapshot(LocalFile &file)
{
    System::logger.write(
        LOG_ERROR, "importSnapshot: file: %s", file.getFilepath());
    auto snapshot = snapshots.importSnapshot(file);
    if (snapshotsWindow
        && strcmp(snapshots.getDestProjectId(), preset->getProjectId()) == 0) {
        snapshotsWindow->snapshotSaved(snapshots.getDestBankNumber(),
                                       snapshots.getDestSlot(),
                                       snapshot.getName(),
                                       snapshot.getColour());
    }
    return (true); // \todo it should not be always true
}

void MainWindow::setCurrentSnapshotBank(uint8_t bankNumber)
{
    System::logger.write(
        LOG_ERROR, "setCurrentSnapshotBank: bankNumber=%d", bankNumber);
    currentSnapshotBank = bankNumber;
    if (snapshotsWindow) {
        snapshotsWindow->snapshotBankSwitched(currentSnapshotBank);
    }
}

void MainWindow::setControlPort(uint8_t newControlPort)
{
    controlPort = newControlPort;
}

uint8_t MainWindow::getControlPort(void) const
{
    return (controlPort);
}

void MainWindow::setSubscribedEvents(uint8_t newSubscribers)
{
    subscribedEvents = newSubscribers;
}

uint8_t MainWindow::getSubscribedEvents(void) const
{
    return (subscribedEvents);
}

void MainWindow::requestAllPatches(void)
{
    midi.requestAllPatches();
}

void MainWindow::assignComponentToControl(uint16_t controlId,
                                          Component *component)
{
#ifdef DEBUG
    if (component) {
        System::logger.write(
            LOG_ERROR,
            "assignComponentToControl: control=%d, component=%s",
            controlId,
            component->getName());
    }
#endif
    preset->getControl(controlId).setComponent(component);
}

void MainWindow::removeComponentFromControl(uint16_t controlId)
{
    assignComponentToControl(controlId, nullptr);
}

void MainWindow::assignComponentToGroup(uint16_t groupId, Component *component)
{
#ifdef DEBUG
    if (component) {
        System::logger.write(LOG_ERROR,
                             "assignComponentToGroup: group=%d, component=%s",
                             groupId,
                             component->getName());
    }
#endif
    preset->getGroup(groupId).setComponent(component);
}

void MainWindow::removeComponentFromGroup(uint16_t groupId)
{
    assignComponentToGroup(groupId, nullptr);
}

void MainWindow::setDefaultValue(uint16_t controlId, uint8_t handle)
{
    Control &control = preset->getControl(controlId);
    if (control.isValid()) {
        ControlValue &value = control.getValue(handle);
        control.setDefaultValue(value, true);
    }
}

/*
 * Every value of every control, the way a double tap does one of them. The
 * control decides what its default means and whether to send it, so this is
 * the same act repeated rather than a second way of doing it.
 */
void MainWindow::setAllDefaultValues(void)
{
    for (auto &control : preset->controls) {
        for (auto &value : control.values) {
            control.setDefaultValue(value, true);
        }
    }
}

void MainWindow::setActiveControlSetType(
    ActiveControlSetType newActiveControlSetType)
{
    setup.uiFeatures.activeControlSetType = newActiveControlSetType;
}

void MainWindow::setActivePotTouch(uint8_t potId, Component *component)
{
    Window::setActivePotTouch(potId, component);
}

void MainWindow::resetActivePotTouch(uint8_t potId)
{
    Window::resetActivePotTouch(potId);
}

void MainWindow::ping(void)
{
    System::logger.write(LOG_ERROR, "delegate ping");
}

uint8_t MainWindow::getCurrentPageId(void) const
{
    return (currentPageId);
}

uint8_t MainWindow::getCurrentControlSetId(void) const
{
    return (currentControlSetId);
}

uint8_t MainWindow::getCurrentPresetBank(void) const
{
    return (presets.getCurrentBankNumber());
}

uint8_t MainWindow::getCurrentSnapshotBank(void) const
{
    return (currentSnapshotBank);
}

const char *MainWindow::getCurrentProjectId(void) const
{
    return (preset->getProjectId());
}

bool MainWindow::isDetailLocked(void) const
{
    if (detailWindow) {
        return detailWindow->isLocked();
    }
    return false;
}

bool MainWindow::isDetailOnTheLeft(void) const
{
    if (detailWindow) {
        return (detailWindow->getX() < 512);
    }
    return false;
}

void MainWindow::displayPage(void)
{
    PROFILE_BEGIN(PageSwitch);
    if (pageView) {
        delete pageView;
    }

    Performance *performance = performanceShown ? foregroundPerformance() : nullptr;

    pageView = new PageView(preset,
                            *this,
                            uiApi,
                            setup.uiFeatures,
                            currentPageId,
                            currentControlSetId,
                            performance);
        replaceOwnedContent(pageView);
    setRamPercentage(getUsedMemory());
    setInfoText(model.info.getText());
    PROFILE_END(PageSwitch);
}

void MainWindow::showDetailOfActivePotTouch(void)
{
    if (Component *c = getActivePotComponent()) {
        if (ControlComponent *cc = dynamic_cast<ControlComponent *>(c)) {
            cc->setActive(false);
            openDetail(c->getId());
        }
    }
}

void MainWindow::switchToNextHandleOfActivePotTouch(void)
{
    for (uint8_t i = 0; i < Preset::MaxNumPots; i++) {
        if (potTouchComponents[i]) {
            switchToNextHandle(potTouchComponents[i]);
        }
    }
}

void MainWindow::switchToPreviousHandleOfActivePotTouch(void)
{
    for (uint8_t i = 0; i < Preset::MaxNumPots; i++) {
        if (potTouchComponents[i]) {
            switchToPreviousHandle(potTouchComponents[i]);
        }
    }
}

void MainWindow::showActiveHandle(Component *component, bool shouldBeShown)
{
    if (MultiValue *en = dynamic_cast<MultiValue *>(component)) {
        en->showActiveSegment(shouldBeShown);
    }
}

void MainWindow::switchToNextHandle(Component *component)
{
    if (MultiValue *en = dynamic_cast<MultiValue *>(component)) {
        const uint8_t before = en->getActiveSegment();

        en->switchToNextActiveHandle();
        if (en->getActiveSegment() != before) {
            pageViewChanged();
        }
    }
}

void MainWindow::switchToPreviousHandle(Component *component)
{
    if (MultiValue *en = dynamic_cast<MultiValue *>(component)) {
        const uint8_t before = en->getActiveSegment();

        en->switchToPreviousActiveHandle();
        if (en->getActiveSegment() != before) {
            pageViewChanged();
        }
    }
}

Rectangle MainWindow::getDetailBounds(const Control &control)
{
    if (control.getType() == Control::Type::Fader) {
        return Rectangle(8, 217, 1008, 330);
    } else if (control.getType() == Control::Type::List) {
        /* A list too long for one column gets the screen instead of a panel
         * beside the control, and pages through itself. Everything between
         * the status bar and the bottom bar: both say things worth keeping
         * while a list is open. */
        if (ListDetailLayout::isPaged(control)) {
            return Rectangle(0, 25, 1024, 543);
        }

        uint16_t xPosition = (control.getBounds().getX() > 510) ? 8 : 577;
        return Rectangle(xPosition, 25, 436, 550);
    } else if (control.getType() == Control::Type::Dx7envelope) {
        return Rectangle(158, 62, 828, 490);
    }
    return Rectangle(158, 110, 828, 380);
}

/*
void MainWindow::closeWindow(Window *window)
{
    if (window) {
        delete window;
    }
}
*/

void MainWindow::closeAllWindows(void)
{
    closeDetail();
    closeDetailPage();
    closePresetSelection();
    closePageSelection();
    closeUsbHostPorts();
    closeSnapshots();
    closePresetFunctions();
    closeMainMenu();
}

void MainWindow::sendAllControls(void)
{
    for (auto &control : preset->controls) {
        for (auto &value : control.values) {
            midi.sendMessage(
                value.message,
                foregroundMap().getValue(value.message.getDeviceId(),
                                      value.message.getType(),
                                      value.message.getParameterNumber()));
        }
    }
}

void MainWindow::sendPotTouchEvent(uint8_t potId,
                                   uint16_t controlId,
                                   bool touched)
{
    if (subscribedEvents & SubscribedEvents::pots) {
        uiApi.sendPotTouchEvent(potId, controlId, touched);
        if (lua_State *L = lua()) {
            events_onPotTouch(L, potId, controlId, touched);
        }
    }
}

void MainWindow::initialiseEmpty(void)
{
    switchPage(1, 0);
    setInfoText("");
    presets.setCurrentBankNumber(0);
}

/* --- the surface contract (docs/surface-link.md 6b) --- */

void MainWindow::rowChanged(void)
{
    rowEventDue = true;
    rowEventOrigin = SurfaceOrigin::current();
}

void MainWindow::selectionChanged(void)
{
    selectionEventDue = true;
    selectionEventOrigin = SurfaceOrigin::current();
}

uint8_t MainWindow::getRow(void) const
{
    return ((uint8_t)(currentControlSetId * 2 + rowHalf + 1));
}

/* Row r: control set (r - 1) / 2, the upper half for odd r. A change of
 * set goes as switching the set does, 7E 07 included, and is refused where
 * the page holds its set. */
bool MainWindow::setRow(uint8_t row)
{
    if ((row < 1) || (row > 6)) {
        return (false);
    }

    const uint8_t controlSetId = (row - 1) / 2;
    const uint8_t half = (row - 1) % 2;

    if (controlSetId != currentControlSetId) {
        if (!switchControlSet(controlSetId)) {
            return (false);
        }
        if (subscribedEvents & SubscribedEvents::controlSet) {
            MidiOutput::sendControlSetSwitched(
                MidiInterface::Type::MidiUsbDev, getControlPort(), controlSetId);
        }
    }
    if (half != rowHalf) {
        rowHalf = half;
        rowChanged();
    }
    return (true);
}

uint16_t MainWindow::getSelectedControl(void) const
{
    return (selectedControlId);
}

void MainWindow::highlightSelection(uint16_t controlId, bool on)
{
    if (controlId == 0) {
        return;
    }

    const Control &control = preset->getControl(controlId);

    if (control.isValid()) {
        if (auto cc = dynamic_cast<ControlComponent *>(control.getComponent())) {
            cc->setSelected(on);
        }
    }
}

/* A control of the current page, or none (0). A hidden one is selected and
 * shows no highlight while it is hidden: its component is not drawn. */
bool MainWindow::selectControl(uint16_t controlId)
{
    if (controlId != 0) {
        const Control &control = preset->getControl(controlId);

        if (!control.isValid() || (control.getPageId() != currentPageId)) {
            return (false);
        }
    }
    if (controlId != selectedControlId) {
        highlightSelection(selectedControlId, false);
        selectedControlId = controlId;
        highlightSelection(selectedControlId, true);
        selectionChanged();
    }
    return (true);
}

/* After the 7E 07 of the change that caused them: run every millisecond
 * (Controller::runScheduled), so the API's own 7E 07 has gone out first. */
void MainWindow::flushSurfaceEvents(void)
{
    if (deleteRetiredDetailPages()) {
        /* a window's end clears the repaint queue: the page asks again */
        if (System::windowManager.getActiveWindow() == this) {
            repaint();
        }
    }
    if (rowEventDue) {
        rowEventDue = false;
        if (subscribedEvents & SubscribedEvents::controlSet) {
            MidiOutput::sendSurfaceRow(MidiInterface::Type::MidiUsbDev,
                                       getControlPort(),
                                       getRow(),
                                       rowEventOrigin);
        }
        if (lua_State *L = lua()) {
            surface_onRowChange(L, getRow(), rowEventOrigin);
        }
    }
    if (selectionEventDue) {
        selectionEventDue = false;
        if (subscribedEvents & SubscribedEvents::controlSet) {
            MidiOutput::sendSurfaceSelection(MidiInterface::Type::MidiUsbDev,
                                             getControlPort(),
                                             selectedControlId,
                                             selectionEventOrigin);
        }
        if (lua_State *L = lua()) {
            surface_onSelect(L, selectedControlId, selectionEventOrigin);
        }
    }
    /* 7E 62: at most one per viewEventMs, and the last of a burst always */
    if (viewEventDue && ((millis() - lastViewEventMs) >= viewEventMs)) {
        viewEventDue = false;
        lastViewEventMs = millis();
        if (subscribedEvents & SubscribedEvents::controlSet) {
            MidiOutput::sendSurfaceViewChanged(MidiInterface::Type::MidiUsbDev,
                                               getControlPort(),
                                               currentPageId);
        }
    }
}
