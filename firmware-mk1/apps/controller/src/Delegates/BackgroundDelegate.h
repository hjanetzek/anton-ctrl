/**
 * @file BackgroundDelegate.h
 *
 * @brief What the bindings of a preset context in the background ask of the
 *        application (docs/per-preset-contexts.md 4.3).
 *
 * A pinned preset off the screen has no window: the model half of what
 * MainWindow does (a control renamed, moved, hidden; a value's range or text;
 * the page and control set it would show; the info text, its event
 * subscription) is done on its own preset, and shows when the preset comes
 * forward; everything that is the screen's (windows, the detail, preset and
 * page switches, snapshots, the surface) does nothing.
 */
#pragma once

#include "MainDelegate.h"

#include <string>

class Preset;

class BackgroundDelegate : public MainDelegate
{
public:
    explicit BackgroundDelegate(Preset &newPreset) : preset(newPreset)
    {
    }

    /** What the window had when the preset went to the background. */
    void adopt(uint8_t pageId, uint8_t controlSetId, const char *infoText,
               uint8_t controlPort, uint8_t subscribedEvents);

    bool switchPage(uint8_t pageId) override;
    bool switchPage(uint8_t pageId, uint8_t controlSetId) override;
    bool switchControlSet(uint8_t controlSetId) override;
    void setControlVisible(uint16_t controlId, bool shouldBeVisible) override;
    void setControlName(uint16_t controlId, const char *newName) override;
    void setControlColour(uint16_t controlId, uint32_t newColour) override;
    void setControlVariant(uint16_t controlId, uint8_t newVariant) override;
    void setControlPot(uint16_t controlId, uint8_t newControlSetId, uint8_t newPotId) override;
    void setControlBounds(uint16_t controlId, const Rectangle &bounds) override;
    void setControlSlot(uint16_t controlId, uint8_t newSlot) override;
    void setControlSlot(uint16_t controlId, uint8_t newPageId, uint8_t newSlot) override;
    void setControlValueLabel(uint16_t controlId, const char *valueId, const char *text) override;
    void setControlValueLabel(uint16_t controlId, uint8_t handleId, const char *text) override;
    void setControlValueOverlay(uint16_t controlId, uint8_t handleId, uint8_t newOverlayId) override;
    void setControlValueMin(uint16_t controlId, uint8_t handleId, int16_t newMin) override;
    void setControlValueMax(uint16_t controlId, uint8_t handleId, int16_t newMax) override;
    void setControlValueRange(uint16_t controlId, uint8_t handleId, int16_t newMin, int16_t newMax, int16_t newDefault, bool updateMesage) override;
    void setPageName(uint8_t pageId, const char *newName) override;
    void setInfoText(const char *newText) override;
    const char * getInfoText(void) const override;
    void setGroupLabel(uint16_t groupId, const char *newLabel) override;
    void setGroupColour(uint16_t groupId, uint32_t newColour) override;
    void setGroupVisible(uint16_t groupId, bool shouldBeVisible) override;
    void setGroupBounds(uint16_t groupId, const Rectangle &bounds) override;
    void setGroupVariant(uint16_t groupId, uint8_t newVariant) override;
    void setGroupSlot(uint16_t groupId, uint8_t newSlot, uint8_t newWidth, uint8_t newHeight) override;
    void setGroupHorizontalSpan(uint16_t groupId, uint8_t newWidth) override;
    void setGroupVerticalSpan(uint16_t groupId, uint8_t newHeight) override;
    void setControlPort(uint8_t newControlPort) override;
    uint8_t getControlPort(void) const override;
    void setSubscribedEvents(uint8_t newSubscribers) override;
    uint8_t getSubscribedEvents(void) const override;
    void setDefaultValue(uint16_t controlId, uint8_t handle) override;
    void setAllDefaultValues(void) override;
    uint8_t getCurrentPageId(void) const override;
    uint8_t getCurrentControlSetId(void) const override;
    uint8_t getControlSetForPage(uint8_t pageId) override;
    uint8_t getCurrentPresetBank(void) const override;
    uint8_t getCurrentSnapshotBank(void) const override;
    const char * getCurrentProjectId(void) const override;

    /* the screen's: nothing in the background */
    void switchOff(void) override
    {
    }
    void reboot(void) override
    {
    }
    /* the page it would show next (as MainWindow's: a shown page) */
    bool switchPageNext(void) override;
    bool switchPagePrev(void) override;
    void openDetail(uint16_t controlId) override
    {
    }
    void lockDetail(void) override
    {
    }
    void closeDetail(void) override
    {
    }
    /* the detail page: the preset's state only, drawn when it comes forward */
    bool showDetailPage(uint8_t pageId) override;
    bool closeDetailPage(void) override;
    void openPresetSelection(void) override
    {
    }
    void closePresetSelection(void) override
    {
    }
    void openPageSelection(void) override
    {
    }
    void closePageSelection(void) override
    {
    }
    void openUsbHostPorts(void) override
    {
    }
    void closeUsbHostPorts(void) override
    {
    }
    void openSnapshots(void) override
    {
    }
    void closeSnapshots(void) override
    {
    }
    void openPresetFunctions(void) override
    {
    }
    void closePresetFunctions(void) override
    {
    }
    void openDetailOfActivePotTouch(void) override
    {
    }
    void switchHandleNext(void) override
    {
    }
    void switchHandlePrev(void) override
    {
    }
    void repaintPage(void) override
    {
    }
    void displayPage(void) override
    {
    }
    void setRamPercentage(uint8_t newPercentage) override
    {
    }
    void sendSnapshotList(uint8_t port, const char *projectId) override
    {
    }
    void sendSnapshot(uint8_t port, const char *projectId, uint8_t bankNumber, uint8_t slot) override
    {
    }
    void sendPresetList(uint8_t port) override
    {
    }
    void sendPresetSlotInfo(uint8_t port, uint8_t bankNumber, uint8_t slot) override
    {
    }
    void reloadPreset(void) override
    {
    }
    void enableMidiLearn(void) override
    {
    }
    void disableMidiLearn(void) override
    {
    }
    void scheduleSwitchPreset(uint8_t bankNumber, uint8_t slot) override
    {
    }
    void switchPreset(uint8_t bankNumber, uint8_t slot) override
    {
    }
    void switchPresetNext(void) override
    {
    }
    void switchPresetPrev(void) override
    {
    }
    void switchPresetBank(uint8_t bankNumber) override
    {
    }
    void setSnapshotSlot(const char *projectId, uint8_t bankNumber, uint8_t slot) override
    {
    }
    void setPresetSlot(uint8_t bankNumber, uint8_t slot) override
    {
    }
    bool updatePresetSlot(uint8_t bankNumber, uint8_t slot, const char *presetPath) override
    {
        return (false);
    }
    void loadSnapshot(const char *projectId, uint8_t bankNumber, uint8_t slot) override
    {
    }
    void saveSnapshot(const char *projectId, uint8_t bankNumber, uint8_t slot, const char *newName, uint32_t newColour) override
    {
    }
    void updateSnapshot(const char *projectId, uint8_t bankNumber, uint8_t slot, const char *name, uint32_t colour) override
    {
    }
    void removeSnapshot(const char *projectId, uint8_t bankNumber, uint8_t slot) override
    {
    }
    void swapSnapshots(const char *projectId, uint8_t sourceBankNumber, uint8_t sourceSlot, uint8_t destBankNumber, uint8_t destSlot) override
    {
    }
    bool loadPreset(LocalFile &file) override
    {
        return (false);
    }
    bool loadLua(LocalFile &file) override
    {
        return (false);
    }
    bool loadConfig(LocalFile &file) override
    {
        return (false);
    }
    bool importSnapshot(LocalFile &file) override
    {
        return (false);
    }
    void setCurrentSnapshotBank(uint8_t bankNumber) override
    {
    }
    void sendPotTouchEvent(uint8_t potId, uint16_t controlId, bool touched) override
    {
    }
    void sendAllControls(void) override
    {
    }
    void requestAllPatches(void) override
    {
    }
    void assignComponentToControl(uint16_t controlId, Component *component) override
    {
    }
    void removeComponentFromControl(uint16_t controlId) override
    {
    }
    void assignComponentToGroup(uint16_t groupId, Component *component) override
    {
    }
    void removeComponentFromGroup(uint16_t groupId) override
    {
    }
    void setActivePotTouch(uint8_t potId, Component *component) override
    {
    }
    void resetActivePotTouch(uint8_t potId) override
    {
    }
    void closeAllWindows(void) override
    {
    }
    void setActiveControlSetType(ActiveControlSetType activeControlSetType) override
    {
    }
    void ping(void) override
    {
    }
    void refreshControlSetIndicator(void) override
    {
    }
    bool isDetailLocked(void) const override
    {
        return (false);
    }
    bool isDetailOnTheLeft(void) const override
    {
        return (false);
    }
    void initialiseEmpty(void) override
    {
    }

private:
    void detailChanged(uint8_t pageId, uint8_t previous);

    Preset &preset;
    uint8_t currentPageId = 1;
    uint8_t currentControlSetId = 0;
    std::string infoText;
    uint8_t controlPort = 2;
    uint8_t subscribedEvents = 0;
};
