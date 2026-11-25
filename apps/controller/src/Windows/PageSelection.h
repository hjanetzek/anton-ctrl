#pragma once

#include "Selection.h"
#include "PageSelectionWindowDelegate.h"
#include "Model/Page.h"
#include "UiApi.h"
#include "PinButton.h"

class PageSelection : public Selection
{
public:
    PageSelection(PageSelectionWindowDelegate &newDelegate,
                  Pages newPages,
                  uint8_t newActivePage,
                  UiApi &newUiApi,
                  uint32_t newColour,
                  uint32_t newActiveColour);
    virtual ~PageSelection() = default;

    void resized(void) override;

    /* the action row above the page buttons: PIN PRESET in its last cell
     * (UG p33; PERFORMANCE, beside it, comes with the performance page) */
    static constexpr uint16_t actionHeight = 40;
    static constexpr uint16_t actionGap = 16;

private:
    void setActivePage(uint8_t newActivePage);

    Pages pages;
    UiApi &uiApi;
    PageSelectionWindowDelegate &delegate;
    PinButton *pinButton;
    /* PERFORMANCE, in the cell before PIN PRESET, when the preset has a
     * performance (UG p33) */
    ActionButton *performanceButton;
};
