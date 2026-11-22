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

#include <atomic>

extern MainDelegate *luaDelegate;

static std::atomic<int> currentControlSet{ -1 };
static std::atomic<int> currentPage{ -1 };

void hostControlSetPoll(void)
{
    if (!luaDelegate) {
        return;
    }
    currentControlSet = luaDelegate->getCurrentControlSetId();
    currentPage = luaDelegate->getCurrentPageId();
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
