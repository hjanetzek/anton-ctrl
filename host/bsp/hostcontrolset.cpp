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
#include "luaExtensionBase.h"
#include "Model/PresetContexts.h"
#include "Model/Preset.h"

#include <algorithm>
#include <mutex>
#include <vector>

#include <atomic>


static std::atomic<int> currentControlSet{ -1 };
static std::atomic<int> currentPage{ -1 };
static std::atomic<int> currentRow{ -1 };
static std::atomic<int> currentSelection{ 0 };
static std::atomic<int> requestedRow{ 0 };

/* --pin's slots, pinned at the first poll once the application can */
static std::mutex pinLock;
static std::vector<int> requestedPins;

void hostRequestPin(int slot)
{
    std::lock_guard<std::mutex> guard(pinLock);
    requestedPins.push_back(slot);
}

void hostSetMaxSuspended(int count)
{
    presetContexts().maxSuspended = (uint8_t)count;
}

bool hostPin(int slot)
{
    PresetContexts &contexts = presetContexts();
    return ((slot >= 1) && (slot <= 72) && contexts.pin && contexts.pin((uint8_t)(slot - 1)));
}

bool hostUnpin(int slot)
{
    PresetContexts &contexts = presetContexts();
    return ((slot >= 1) && (slot <= 72) && contexts.unpin
            && contexts.unpin((uint8_t)(slot - 1)));
}

bool hostRunLua(int slot, const char *text)
{
    if ((slot < 1) || (slot > 72)) {
        return (false);
    }
    PresetContext *context = presetContexts().find((uint8_t)((slot - 1) / 12), (uint8_t)((slot - 1) % 12));
    if (!context || !context->L) {
        return (false);
    }
    runLuaString(context->L, text);
    return (true);
}

bool hostTogglePerformance(void)
{
    MainDelegate *delegate = foregroundContext().delegate;
    return (delegate && delegate->togglePerformance());
}

std::string hostDescribeContexts(void)
{
    PresetContexts &contexts = presetContexts();
    const PresetContext *shown = &contexts.foreground();
    std::string text;

    /* in slot order */
    std::vector<const PresetContext *> sorted(contexts.all().begin(), contexts.all().end());
    std::sort(sorted.begin(), sorted.end(), [](const PresetContext *a, const PresetContext *b) {
        return ((a->bank * 12 + a->slot) < (b->bank * 12 + b->slot));
    });
    for (const PresetContext *context : sorted) {
        char line[96];
        snprintf(line,
                 sizeof line,
                 "%scontext %u %u%s%s%s %s",
                 text.empty() ? "" : "\n",
                 context->bank + 1,
                 context->slot + 1,
                 (context == shown) ? " foreground" : "",
                 context->pinned ? " pinned" : "",
                 context->suspended ? " suspended" : "",
                 context->preset ? context->preset->getName() : "");
        text += line;
    }
    return (text);
}

void hostControlSetPoll(void)
{
    /* --pin, once the application has made its hook (after the boot's
     * preset is loaded) */
    if (presetContexts().pin) {
        std::vector<int> pins;
        {
            std::lock_guard<std::mutex> guard(pinLock);
            pins.swap(requestedPins);
        }
        for (int slot : pins) {
            if (!hostPin(slot)) {
                fprintf(stderr, "host: --pin %d: not pinned (an empty slot, or too many)\n", slot);
            }
        }
    }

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
