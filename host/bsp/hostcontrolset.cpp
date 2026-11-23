/*
 * hostcontrolset.cpp - the firmware's current page and control set, for the
 * host's front ends (hostapi.h): read on the firmware thread from the
 * application's delegate (MainWindow, through the global the Lua
 * extensions use), published in atomics any thread reads. No firmware
 * change: the front end follows set changes the firmware makes itself (a
 * page switch, Lua, control-set events).
 */
#include "hostapi.h"
#include "Delegates/MainDelegate.h"
#include "Model/SurfaceOrigin.h"
#include "luaContext.h"

#include <atomic>


static std::atomic<int> currentControlSet{ -1 };
static std::atomic<int> currentPage{ -1 };
static std::atomic<int> currentRow{ -1 };
static std::atomic<int> currentSelection{ 0 };
static std::atomic<int> requestedRow{ 0 };

void hostControlSetPoll(void)
{
    /* the surface's mirror: the foreground's */
    MainDelegate *delegate = foregroundContext().delegate;

    if (!delegate) {
        return;
    }
    /* a row a front end asked for (a compact panel's row button): the
     * device's own doing, whatever the firmware was in the middle of when
     * this poll came (it runs in delay() too) */
    if (int row = requestedRow.exchange(0)) {
        SurfaceOrigin::Scope origin(SurfaceOrigin::device);
        delegate->setRow((uint8_t)row);
    }
    currentControlSet = delegate->getCurrentControlSetId();
    currentPage = delegate->getCurrentPageId();
    currentRow = delegate->getRow();
    currentSelection = delegate->getSelectedControl();
}

int hostCurrentRow(void)
{
    int pending = requestedRow;
    return pending ? pending : (int)currentRow;
}

int hostSelectedControl(void)
{
    return currentSelection;
}

void hostRequestRow(int row)
{
    if (row >= 1 && row <= 6) {
        requestedRow = row;
    }
}

int hostCurrentControlSet(void)
{
    return currentControlSet;
}

int hostCurrentPage(void)
{
    return currentPage;
}

static int imposedControlSetType = -1;

void hostSetActiveControlSetType(int type)
{
    imposedControlSetType = type;
}

int hostActiveControlSetType(void)
{
    return imposedControlSetType;
}
