#include "PageSelection.h"
#include "Window.h"
#include "Model/PresetContexts.h"
#include "Model/ContextState.h"

PageSelection::PageSelection(PageSelectionWindowDelegate &newDelegate,
                             Pages newPages,
                             uint8_t newActivePage,
                             UiApi &newUiApi,
                             uint32_t newColour,
                             uint32_t newActiveColour)
    : Selection(newActivePage - 1, newColour, newActiveColour),
      delegate(newDelegate),
      pages(newPages),
      uiApi(newUiApi),
      pinButton(new PinButton()),
      performanceButton(nullptr)
{
    setName("PageSelection");

    if (pinButton) {
        pinButton->setId(200);
        pinButton->onClick = [this]() {
            togglePinPreset();
            pinButton->repaint();
        };
        addAndMakeVisible(pinButton);
    }

    const PresetContext &shown = foregroundContext();
    if (shown.state && shown.state->performance.isPresent()) {
        performanceButton = new ActionButton();
        if (performanceButton) {
            performanceButton->setId(201);
            performanceButton->setName("PERFORMANCE");
            performanceButton->setLabel("PERFORMANCE");
            performanceButton->setColours(0x8C4A0E, 0xA65A14);
            performanceButton->onClick = []() {
                if (MainDelegate *window = foregroundContext().delegate) {
                    window->togglePerformance();
                }
            };
            addAndMakeVisible(performanceButton);
        }
    }

    for (uint8_t i = 0; i < 12; i++) {
        uint8_t pageId = i + 1;

        if (button[i]) {
            if (pages[pageId].isToBeDisplayed()) {
                button[i]->setLabel(pages[pageId].getName());
                button[i]->onClick = [this, i]() {
                    setActivePage(i);
                    return (true);
                };
            } else {
                button[i]->releasePot();
            }
        }
    }
}

void PageSelection::resized(void)
{
    Selection::resized();

    if (pinButton) {
        /* in the column of the last page button, the row above the two */
        pinButton->setBounds(button[5]->getX(),
                             button[5]->getY() - actionGap - actionHeight,
                             button[5]->getWidth(),
                             actionHeight);
    }
    if (performanceButton) {
        performanceButton->setBounds(button[4]->getX(),
                                     button[4]->getY() - actionGap - actionHeight,
                                     button[4]->getWidth(),
                                     actionHeight);
    }
}

void PageSelection::setActivePage(uint8_t newActivePage)
{
    uint8_t previousActivePage = active;
    active = newActivePage;
    uiApi.switchPage(active + 1);

    delegate.userBrowsedPages();

    if (!Hardware::buttons[BUTTON_RIGHT_BOTTOM]->isPressed()) {
        uiApi.pageSelection_close();
    } else {
        button[previousActivePage]->setSelected(false);
        button[active]->setSelected(true);
        getWindow()->repaint();
    }
}
