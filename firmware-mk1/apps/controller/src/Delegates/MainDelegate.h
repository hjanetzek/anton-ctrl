#pragma once

#include "Component.h"
#include "Enums.h"
#include "LocalFile.h"

struct PerformanceReference;

class MainDelegate
{
public:
    /*
     * Actions
     */

    virtual void switchOff(void) = 0;
    virtual void reboot(void) = 0;

    // Window state management
    virtual bool switchPage(uint8_t pageId) = 0;
    virtual bool switchPage(uint8_t pageId, uint8_t controlSetId) = 0;
    virtual bool switchPageNext(void) = 0;
    virtual bool switchPagePrev(void) = 0;
    virtual bool switchControlSet(uint8_t controlSetId) = 0;
    virtual void openDetail(uint16_t controlId) = 0;
    virtual void lockDetail(void) = 0;
    virtual void closeDetail(void) = 0;

    /**
     * @brief A detail page (an Anton extension, pages.showDetail) shown
     * as a panel over the current page; the one shown before closes.
     * False when pageId is no detail page of the preset, or is the
     * current page. The state is the preset's (Preset::getDetailPageId);
     * the window draws it, a context in the background keeps it.
     */
    virtual bool showDetailPage([[maybe_unused]] uint8_t pageId)
    {
        return (false);
    }
    /** @brief The detail page closed: false when none was shown. */
    virtual bool closeDetailPage(void)
    {
        return (false);
    }
    virtual void openPresetSelection(void) = 0;
    virtual void closePresetSelection(void) = 0;
    virtual void openPageSelection(void) = 0;
    virtual void closePageSelection(void) = 0;
    virtual void openUsbHostPorts(void) = 0;
    virtual void closeUsbHostPorts(void) = 0;
    virtual void openSnapshots(void) = 0;
    virtual void closeSnapshots(void) = 0;

    /** @brief The window that offers the preset's own functions. */
    virtual void openPresetFunctions(void) = 0;
    virtual void closePresetFunctions(void) = 0;

    /**
     * @brief The detail of whichever control a finger is on a knob of.
     *
     * What a button on the panel means by "open detail": there is no control
     * id to give it, only a hand on a knob.
     */
    virtual void openDetailOfActivePotTouch(void) = 0;

    /** @brief Moves the knob on to the next value of the control it drives. */
    virtual void switchHandleNext(void) = 0;
    virtual void switchHandlePrev(void) = 0;
    virtual void repaintPage(void) = 0;
    virtual void displayPage(void) = 0;

    // Controls
    virtual void setControlVisible(uint16_t controlId,
                                   bool shouldBeVisible) = 0;
    virtual void setControlName(uint16_t controlId, const char *newName) = 0;
    virtual void setControlColour(uint16_t controlId, uint32_t newColour) = 0;
    virtual void setControlVariant(uint16_t controlId, uint8_t newVariant) = 0;
    virtual void setControlPot(uint16_t controlId,
                               uint8_t newControlSetId,
                               uint8_t newPotId) = 0;
    virtual void setControlBounds(uint16_t controlId,
                                  const Rectangle &bounds) = 0;
    virtual void setControlSlot(uint16_t controlId, uint8_t newSlot) = 0;
    virtual void setControlSlot(uint16_t controlId,
                                uint8_t newPageId,
                                uint8_t newSlot) = 0;
    virtual void setControlValueLabel(uint16_t controlId,
                                      const char *valueId,
                                      const char *text) = 0;
    virtual void setControlValueLabel(uint16_t controlId,
                                      uint8_t handleId,
                                      const char *text) = 0;

    // Values
    virtual void setControlValueOverlay(uint16_t controlId,
                                        uint8_t handleId,
                                        uint8_t newOverlayId) = 0;
    virtual void setControlValueMin(uint16_t controlId,
                                    uint8_t handleId,
                                    int16_t newMin) = 0;
    virtual void setControlValueMax(uint16_t controlId,
                                    uint8_t handleId,
                                    int16_t newMax) = 0;
    virtual void setControlValueRange(uint16_t controlId,
                                      uint8_t handleId,
                                      int16_t newMin,
                                      int16_t newMax,
                                      int16_t newDefault,
                                      bool updateMesage) = 0;

    // BottomBar
    virtual void setPageName(uint8_t pageId, const char *newName) = 0;
    virtual void setInfoText(const char *newText) = 0;
    virtual const char *getInfoText(void) const = 0;
    virtual void setRamPercentage(uint8_t newPercentage) = 0;

    // Groups
    virtual void setGroupLabel(uint16_t groupId, const char *newLabel) = 0;
    virtual void setGroupColour(uint16_t groupId, uint32_t newColour) = 0;
    virtual void setGroupVisible(uint16_t groupId, bool shouldBeVisible) = 0;
    virtual void setGroupBounds(uint16_t groupId, const Rectangle &bounds) = 0;
    virtual void setGroupSlot(uint16_t groupId,
                              uint8_t newSlot,
                              uint8_t newWidth,
                              uint8_t newHeight) = 0;
    virtual void setGroupHorizontalSpan(uint16_t groupId, uint8_t newWidth) = 0;
    virtual void setGroupVerticalSpan(uint16_t groupId, uint8_t newHeight) = 0;
    virtual void setGroupVariant(uint16_t groupId, uint8_t newVariant) = 0;

    // Api
    virtual void sendSnapshotList(uint8_t port, const char *projectId) = 0;
    virtual void sendSnapshot(uint8_t port,
                              const char *projectId,
                              uint8_t bankNumber,
                              uint8_t slot) = 0;
    virtual void sendPresetList(uint8_t port) = 0;
    virtual void
        sendPresetSlotInfo(uint8_t port, uint8_t bankNumber, uint8_t slot) = 0;
    virtual void reloadPreset(void) = 0;
    /** The main menu (UG p30-31). */
    virtual void openMainMenu(void)
    {
    }
    virtual void closeMainMenu(void)
    {
    }
    /** A vertical swipe (UG p30, p70, p74): down or up, from the left,
     *  centre or right third. */
    virtual void handleSwipe(bool down, uint8_t zone)
    {
        (void)down;
        (void)zone;
    }
    /** SET DEFAULTS: the values the preset gave a default reset to it. */
    virtual void setDefaultValues(void)
    {
    }
    /** RANDOMIZE: every value of the preset set at random (UG p72). */
    virtual void randomizeValues(void)
    {
    }
    /** The preset's performance was read again: the page follows. */
    virtual void performanceChanged(void)
    {
    }
    /** Toggle Performance: the preset's performance page shown, or the
     *  last preset page again; false when the preset has none. */
    virtual bool togglePerformance(void)
    {
        return (false);
    }
    /** A performance macro (a multi-reference) moved: its values follow
     *  (setValue, modulate, dataPipe). */
    virtual void applyPerformanceMacro(PerformanceReference &reference)
    {
        (void)reference;
    }
    /** One value reference of a macro (a data pipe sample came). */
    virtual void applyMacroValue(PerformanceReference &reference, size_t index)
    {
        (void)reference;
        (void)index;
    }
    /** A preset was pinned or unpinned: what shows it repaints. */
    virtual void presetPinChanged(void)
    {
    }
    virtual void enableMidiLearn(void) = 0;
    virtual void disableMidiLearn(void) = 0;
    virtual void scheduleSwitchPreset(uint8_t bankNumber, uint8_t slot) = 0;
    virtual void switchPreset(uint8_t bankNumber, uint8_t slot) = 0;
    virtual void switchPresetNext(void) = 0;
    virtual void switchPresetPrev(void) = 0;
    virtual void switchPresetBank(uint8_t bankNumber) = 0;
    virtual void setSnapshotSlot(const char *projectId,
                                 uint8_t bankNumber,
                                 uint8_t slot) = 0;
    virtual void setPresetSlot(uint8_t bankNumber, uint8_t slot) = 0;
    virtual bool updatePresetSlot(uint8_t bankNumber,
                                  uint8_t slot,
                                  const char *presetPath) = 0;
    virtual void loadSnapshot(const char *projectId,
                              uint8_t bankNumber,
                              uint8_t slot) = 0;
    virtual void saveSnapshot(const char *projectId,
                              uint8_t bankNumber,
                              uint8_t slot,
                              const char *newName,
                              uint32_t newColour) = 0;
    virtual void updateSnapshot(const char *projectId,
                                uint8_t bankNumber,
                                uint8_t slot,
                                const char *name,
                                uint32_t colour) = 0;
    virtual void removeSnapshot(const char *projectId,
                                uint8_t bankNumber,
                                uint8_t slot) = 0;
    virtual void swapSnapshots(const char *projectId,
                               uint8_t sourceBankNumber,
                               uint8_t sourceSlot,
                               uint8_t destBankNumber,
                               uint8_t destSlot) = 0;
    virtual bool loadPreset(LocalFile &file) = 0;
    virtual bool loadLua(LocalFile &file) = 0;
    virtual bool loadConfig(LocalFile &file) = 0;
    virtual bool importSnapshot(LocalFile &file) = 0;
    virtual void setCurrentSnapshotBank(uint8_t bankNumber) = 0;
    virtual void setControlPort(uint8_t newControlPort) = 0;
    virtual uint8_t getControlPort(void) const = 0;
    virtual void setSubscribedEvents(uint8_t newSubscribers) = 0;
    virtual uint8_t getSubscribedEvents(void) const = 0;
    virtual void
        sendPotTouchEvent(uint8_t potId, uint16_t controlId, bool touched) = 0;

    virtual void sendAllControls(void) = 0;

    // Patch handling
    virtual void requestAllPatches(void) = 0;

    // Component assigments
    virtual void assignComponentToControl(uint16_t controlId,
                                          Component *component) = 0;
    virtual void removeComponentFromControl(uint16_t controlId) = 0;
    virtual void assignComponentToGroup(uint16_t groupId,
                                        Component *component) = 0;
    virtual void removeComponentFromGroup(uint16_t groupId) = 0;

    // Control management actions
    virtual void setActivePotTouch(uint8_t potId, Component *component) = 0;
    virtual void resetActivePotTouch(uint8_t potId) = 0;
    virtual void setDefaultValue(uint16_t controlId, uint8_t handle) = 0;

    /** @brief Every value of every control on the preset, back to its default. */
    virtual void setAllDefaultValues(void) = 0;
    virtual void closeAllWindows(void) = 0;

    // Config
    virtual void
        setActiveControlSetType(ActiveControlSetType activeControlSetType) = 0;

    // Testing
    virtual void ping(void) = 0;

    // Getters
    virtual uint8_t getCurrentPageId(void) const = 0;
    virtual uint8_t getCurrentControlSetId(void) const = 0;
    virtual uint8_t getControlSetForPage(uint8_t pageId) = 0;
    virtual void refreshControlSetIndicator(void) = 0;
    virtual uint8_t getCurrentPresetBank(void) const = 0;
    virtual uint8_t getCurrentSnapshotBank(void) const = 0;
    virtual const char *getCurrentProjectId(void) const = 0;
    virtual bool isDetailLocked(void) const = 0;
    virtual bool isDetailOnTheLeft(void) const = 0;

    virtual void initialiseEmpty(void) = 0;

    /* The surface contract (docs/surface-link.md 6b): the active row - 1 to
     * 6, the control set and its upper or lower half - and the selected
     * control, with their events. The origin of a change is
     * SurfaceOrigin::current(). Defaults for a delegate without them. */
    /** @brief Sets the active row (1-6); false when out of range or the page
     *  holds another control set. */
    virtual bool setRow(uint8_t row)
    {
        return (false);
    }
    virtual uint8_t getRow(void) const
    {
        return (1);
    }
    /** @brief Selects a control of the current page (0: none); false when it
     *  is not one, and the selection is then unchanged. */
    virtual bool selectControl(uint16_t controlId)
    {
        return (false);
    }
    virtual uint16_t getSelectedControl(void) const
    {
        return (0);
    }
    /** @brief The row and selection events due (sent after the 7E 07 of
     *  the change that caused them). */
    virtual void flushSurfaceEvents(void)
    {
    }

    /* The generic provider (docs/surface-link.md 6c). */
    /** @brief The page view: 01 52 and its JSON document, to @p port; of
     *  page @p pageId (1-based), 0 for the current one. */
    virtual void sendPageView(uint8_t port, uint8_t pageId = 0)
    {
    }
    /** @brief Something 01 52 shows has changed: 7E 62 is due. */
    virtual void pageViewChanged(void)
    {
    }
    /** @brief Makes a value of a control of the current page the active one
     *  (the handle the knob turns); false when it is not one, or the control
     *  has no handles to choose from and it is not the one it has. */
    virtual bool setActiveValue(uint16_t controlId, const char *valueId)
    {
        return (false);
    }
    /** @brief The next (1) or previous (-1) handle, as the buttons do it;
     *  false when the control is not a multi-value one on the current page. */
    virtual bool stepActiveValue(uint16_t controlId, int8_t direction)
    {
        return (false);
    }
    /** @brief A knob pushed (@p pressed) or let go: the control it turns
     *  now hears it in its setSwitchCallback; false when none does. */
    virtual bool switchSurfaceKnob(uint8_t potId, bool pressed)
    {
        return (false);
    }
    /** @brief What 14 55 asks of a value: a display value, a number of
     *  steps, or the default. */
    enum class SurfaceValueChange { value, step, reset };
    /** @brief Sets a value of any control as ControlValue:setValue does (the
     *  MIDI goes out, the function and the callbacks run); valueId nullptr
     *  is the control's active value. For a list, @p amount of a value
     *  change is an overlay item's value. False when there is no such
     *  control or value, or the change means nothing to it. */
    virtual bool changeSurfaceValue(uint16_t controlId,
                                    const char *valueId,
                                    SurfaceValueChange change,
                                    int32_t amount)
    {
        return (false);
    }
    /** @brief The id of the value a control's knob turns now, or nullptr. */
    virtual const char *getActiveValueId(uint16_t controlId)
    {
        return (nullptr);
    }
};
