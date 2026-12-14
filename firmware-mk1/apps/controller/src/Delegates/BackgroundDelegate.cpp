/**
 * @file BackgroundDelegate.cpp
 *
 * @brief See BackgroundDelegate.h. The model halves of MainWindow's
 *        methods, on the context's own preset.
 */

#include "BackgroundDelegate.h"
#include "Preset.h"
#include "helpers.h"
#include "SubscribedEvents.h"
#include "luaContext.h"
#include "luaEvents.h"
#include "luaPage.h"

void BackgroundDelegate::adopt(uint8_t pageId,
                               uint8_t controlSetId,
                               const char *text,
                               uint8_t port,
                               uint8_t events)
{
    currentPageId = pageId ? pageId : 1;
    currentControlSetId = controlSetId;
    infoText = text ? text : "";
    controlPort = port;
    subscribedEvents = events;
}

void BackgroundDelegate::setControlVisible(uint16_t controlId, bool shouldBeVisible)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        control.setVisible(shouldBeVisible);
    }
}

void BackgroundDelegate::setControlName(uint16_t controlId, const char *newName)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        control.setName(newName);
    }
}

void BackgroundDelegate::setControlColour(uint16_t controlId, uint32_t newColour)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        control.setColour(newColour);
    }
}

void BackgroundDelegate::setControlVariant(uint16_t controlId, uint8_t newVariant)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        control.setVariant((Control::Variant)newVariant);
    }
}

void BackgroundDelegate::setControlPot(uint16_t controlId,
                                       uint8_t newControlSetId,
                                       uint8_t newPotId)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid() && !control.inputs.empty()) {
        control.setControlSetId(newControlSetId - 1);
        control.inputs[0].setPotId(newPotId - 1);
    }
}

void BackgroundDelegate::setControlBounds(uint16_t controlId, const Rectangle &bounds)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        control.setBounds(bounds);
    }
}

void BackgroundDelegate::setControlSlot(uint16_t controlId, uint8_t newSlot)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        /* as MainWindow::setControlSlot */
        Rectangle bounds = controlSlotToBounds(newSlot);
        bounds.setX(bounds.getX() + 6);
        bounds.setY(bounds.getY() + 22);
        bounds.setWidth(bounds.getWidth() - 12);
        control.setBounds(bounds);
        control.setVisible(true);
        if (!control.inputs.empty()) {
            control.inputs[0].setPotId((newSlot - 1) % Preset::MaxNumPots);
        }
        control.setControlSetId((newSlot - 1) / Preset::MaxNumPots);
    }
}

void BackgroundDelegate::setControlSlot(uint16_t controlId,
                                        uint8_t newPageId,
                                        uint8_t newSlot)
{
    if (preset.getControl(controlId).isValid()) {
        preset.moveControlToSlot(controlId, newPageId, newSlot);
    }
}

void BackgroundDelegate::setControlValueLabel(uint16_t controlId,
                                              const char *valueId,
                                              const char *text)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        control.getValue(control.translateValueId(valueId)).setLabel(text);
    }
}

void BackgroundDelegate::setControlValueLabel(uint16_t controlId,
                                              uint8_t handleId,
                                              const char *text)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        handleId = Control::constraintValueId(control.getType(), handleId);
        control.getValue(handleId).setLabel(text);
    }
}

void BackgroundDelegate::setControlValueOverlay(uint16_t controlId,
                                                uint8_t handleId,
                                                uint8_t newOverlayId)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        handleId = Control::constraintValueId(control.getType(), handleId);
        control.getValue(handleId).setOverlay(preset.getOverlay(newOverlayId));
    }
}

void BackgroundDelegate::setControlValueMin(uint16_t controlId,
                                            uint8_t handleId,
                                            int16_t newMin)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        handleId = Control::constraintValueId(control.getType(), handleId);
        control.getValue(handleId).setMin(newMin);
    }
}

void BackgroundDelegate::setControlValueMax(uint16_t controlId,
                                            uint8_t handleId,
                                            int16_t newMax)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        handleId = Control::constraintValueId(control.getType(), handleId);
        control.getValue(handleId).setMax(newMax);
    }
}

void BackgroundDelegate::setControlValueRange(uint16_t controlId,
                                              uint8_t handleId,
                                              int16_t newMin,
                                              int16_t newMax,
                                              int16_t newDefault,
                                              bool updateMesage)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        auto &controlValue = control.getValue(handleId);
        controlValue.setMin(newMin);
        controlValue.setMax(newMax);
        controlValue.setDefault(newDefault);
        if (updateMesage) {
            controlValue.message.setMidiMin(newMin);
            controlValue.message.setMidiMax(newMax);
        }
    }
}

void BackgroundDelegate::setPageName(uint8_t pageId, const char *newName)
{
    Page &page = preset.getPage(pageId);
    if (page.isValid()) {
        page.setName(newName);
    }
}

void BackgroundDelegate::setInfoText(const char *newText)
{
    infoText = newText ? newText : "";
}

const char *BackgroundDelegate::getInfoText(void) const
{
    return (infoText.c_str());
}

void BackgroundDelegate::setGroupLabel(uint16_t groupId, const char *newLabel)
{
    Group &group = preset.getGroup(groupId);
    if (group.isValid()) {
        group.setLabel(newLabel);
        if (strlen(newLabel) == 0) {
            group.setVisible(false);
        }
    }
}

void BackgroundDelegate::setGroupColour(uint16_t groupId, uint32_t newColour)
{
    Group &group = preset.getGroup(groupId);
    if (group.isValid()) {
        group.setColour(newColour);
    }
}

void BackgroundDelegate::setGroupVisible(uint16_t groupId, bool shouldBeVisible)
{
    Group &group = preset.getGroup(groupId);
    if (group.isValid()) {
        group.setVisible(shouldBeVisible);
    }
}

void BackgroundDelegate::setGroupBounds(uint16_t groupId, const Rectangle &bounds)
{
    Group &group = preset.getGroup(groupId);
    if (group.isValid()) {
        group.setBounds(bounds);
    }
}

void BackgroundDelegate::setGroupVariant(uint16_t groupId, uint8_t newVariant)
{
    Group &group = preset.getGroup(groupId);
    if (group.isValid()) {
        group.setVariant((Group::Variant)newVariant);
    }
}

/* as MainWindow's: libanton's page view lists the groups */
void BackgroundDelegate::setGroupSlot(uint16_t groupId,
                                      uint8_t newSlot,
                                      uint8_t newWidth,
                                      uint8_t newHeight)
{
    Group &group = preset.getGroup(groupId);
    if (group.isValid()) {
        group.setBounds(groupSlotToBounds(newSlot, newWidth, newHeight));
    }
}

void BackgroundDelegate::setGroupHorizontalSpan(uint16_t groupId, uint8_t newWidth)
{
    Group &group = preset.getGroup(groupId);
    if (group.isValid()) {
        const Rectangle bounds = group.getBounds();
        group.setBounds(groupBoundsWithWidth(bounds, controlBoundsToSlot(bounds), newWidth));
    }
}

void BackgroundDelegate::setGroupVerticalSpan(uint16_t groupId, uint8_t newHeight)
{
    Group &group = preset.getGroup(groupId);
    if (group.isValid()) {
        const Rectangle bounds = group.getBounds();
        group.setBounds(groupBoundsWithHeight(bounds, controlBoundsToSlot(bounds), newHeight));
    }
}

/* the page and control set it will show when it comes forward */
bool BackgroundDelegate::switchPage(uint8_t pageId)
{
    if (!preset.getPage(pageId).isValid()) {
        return (false);
    }
    const uint8_t previous = currentPageId;
    currentPageId = pageId;
    /* a page switch closes the detail shown over the page */
    if (previous != pageId) {
        closeDetailPage();
    }
    /* as on screen (MainWindow::switchPage): a preset subscribed to PAGES
     * is told, pages.onChange then events.onPageChange (a sequencer
     * repaints its page from them), only when the page changed */
    PresetContext *context = preset.context;
    if ((previous != pageId) && (subscribedEvents & SubscribedEvents::pages) && context
        && context->L && !context->suspended) {
        pages_onChange(context->L, pageId, previous);
        events_onPageChange(context->L, pageId, previous);
    }
    return (true);
}

bool BackgroundDelegate::showDetailPage(uint8_t pageId)
{
    const Page &page = preset.getPage(pageId);
    if (!page.isValid() || !page.isDetail() || (pageId == currentPageId)) {
        return (false);
    }
    const uint8_t previous = preset.getDetailPageId();
    preset.setDetailPageId(pageId);
    detailChanged(pageId, previous);
    return (true);
}

bool BackgroundDelegate::closeDetailPage(void)
{
    const uint8_t previous = preset.getDetailPageId();
    if (!previous) {
        return (false);
    }
    preset.setDetailPageId(0);
    detailChanged(0, previous);
    return (true);
}

/* the script told (pages.onDetailChange), as on screen */
void BackgroundDelegate::detailChanged(uint8_t pageId, uint8_t previous)
{
    PresetContext *context = preset.context;
    if (context && context->L && !context->suspended) {
        pages_onDetailChange(context->L, pageId, previous);
    }
}

bool BackgroundDelegate::switchPage(uint8_t pageId, uint8_t controlSetId)
{
    if (!switchPage(pageId)) {
        return (false);
    }
    currentControlSetId = controlSetId;
    return (true);
}

bool BackgroundDelegate::switchPageNext(void)
{
    for (int i = currentPageId + 1; i <= NR_OF_PAGES; i++) {
        if (preset.getPage((uint8_t)i).isToBeDisplayed()) {
            return (switchPage((uint8_t)i));
        }
    }
    return (false);
}

bool BackgroundDelegate::switchPagePrev(void)
{
    for (int i = currentPageId - 1; i > 0; i--) {
        if (preset.getPage((uint8_t)i).isToBeDisplayed()) {
            return (switchPage((uint8_t)i));
        }
    }
    return (false);
}

bool BackgroundDelegate::switchControlSet(uint8_t controlSetId)
{
    if (controlSetId > 2) {
        return (false);
    }
    currentControlSetId = controlSetId;
    return (true);
}

uint8_t BackgroundDelegate::getCurrentPageId(void) const
{
    return (currentPageId);
}

uint8_t BackgroundDelegate::getCurrentControlSetId(void) const
{
    return (currentControlSetId);
}

uint8_t BackgroundDelegate::getControlSetForPage(uint8_t pageId)
{
    const Page &page = preset.getPage(pageId);
    return (page.isValid() ? page.getDefaultControlSetId() : 0);
}

const char *BackgroundDelegate::getCurrentProjectId(void) const
{
    return (preset.getProjectId());
}

uint8_t BackgroundDelegate::getCurrentPresetBank(void) const
{
    return (0);
}

uint8_t BackgroundDelegate::getCurrentSnapshotBank(void) const
{
    return (0);
}

void BackgroundDelegate::setControlPort(uint8_t newControlPort)
{
    controlPort = newControlPort;
}

uint8_t BackgroundDelegate::getControlPort(void) const
{
    return (controlPort);
}

void BackgroundDelegate::setSubscribedEvents(uint8_t newSubscribers)
{
    subscribedEvents = newSubscribers;
}

uint8_t BackgroundDelegate::getSubscribedEvents(void) const
{
    return (subscribedEvents);
}

void BackgroundDelegate::setDefaultValue(uint16_t controlId, uint8_t handle)
{
    Control &control = preset.getControl(controlId);
    if (control.isValid()) {
        control.setDefaultValue(control.getValue(handle), true);
    }
}

void BackgroundDelegate::setAllDefaultValues(void)
{
    for (auto &control : preset.controls) {
        for (auto &value : control.values) {
            control.setDefaultValue(value, true);
        }
    }
}
