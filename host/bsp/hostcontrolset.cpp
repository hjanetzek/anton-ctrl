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
#include "Model/ParameterMap.h"
#include "luaPipe.h"
#include "luaModulation.h"
#include "luaMidi.h"
#include "luaTransport.h"
#include "MidiInterface.h"

#include <map>
#include <string>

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

/* --- the state restore and save (control.cpp "state") --- */

/* slot (0-based) -> the map file its next load recalls */
static std::map<uint8_t, std::string> mapRestores;

bool hostSaveMap(int slot, const char *file)
{
    if ((slot < 1) || (slot > 72)) {
        return (false);
    }
    PresetContext *context =
        presetContexts().find((uint8_t)((slot - 1) / 12), (uint8_t)((slot - 1) % 12));
    if (!context || !context->map || !context->preset || !context->preset->isValid()) {
        return (false);
    }
    context->map->save(file);
    return (true);
}

void hostRequestMapRestore(int slot, const char *file)
{
    if ((slot < 1) || (slot > 72)) {
        return;
    }
    if (!file || !file[0]) {
        mapRestores.erase((uint8_t)(slot - 1));
    } else {
        mapRestores[(uint8_t)(slot - 1)] = file;
    }
}

bool hostApplyMap(int slot, const char *file)
{
    if ((slot < 1) || (slot > 72)) {
        return (false);
    }
    PresetContext *context =
        presetContexts().find((uint8_t)((slot - 1) / 12), (uint8_t)((slot - 1) % 12));
    if (!context || !context->map || !context->preset || !context->preset->isValid()) {
        return (false);
    }
    return (context->map->load(file));
}

/* the loads of each slot so far (hostPresetLoads): the firmware asks for a
 * restore at every load of a preset */
static unsigned presetLoads[72];

unsigned hostPresetLoads(int slot)
{
    return ((slot >= 1) && (slot <= 72)) ? presetLoads[slot - 1] : 0;
}

bool hostTakeMapRestore(uint8_t presetId, char *file, size_t size)
{
    if (presetId < 72) {
        presetLoads[presetId]++;
    }
    auto found = mapRestores.find(presetId);
    if (found == mapRestores.end()) {
        return (false);
    }
    snprintf(file, size, "%s", found->second.c_str());
    mapRestores.erase(found);
    return (true);
}

void hostSlotReplaced(int slot)
{
    PresetContexts &contexts = presetContexts();
    if ((slot >= 1) && (slot <= 72) && contexts.replaced) {
        contexts.replaced((uint8_t)(slot - 1));
    }
}

bool hostPresetsSettled(int *foreground)
{
    PresetContexts &contexts = presetContexts();
    const PresetContext &shown = contexts.foreground();
    bool settled = true;

    *foreground = 0;
    if (shown.preset && shown.preset->isValid()) {
        *foreground = shown.bank * 12 + shown.slot + 1;
    }
    for (const PresetContext *context : contexts.all()) {
        if (context->map && !context->suspended && context->map->isReadyPending()) {
            settled = false;
        }
    }
    /* a restore is consumed by the load; one for a slot only suspended or
     * on the card waits for its load and holds nothing up */
    for (const auto &restore : mapRestores) {
        const PresetContext *context =
            contexts.find(restore.first / 12, restore.first % 12);
        if ((restore.first == (uint8_t)(*foreground - 1)) || (context && context->pinned)) {
            settled = false;
        }
    }
    return (settled);
}

bool hostSlotRunning(int slot)
{
    if ((slot < 1) || (slot > 72)) {
        return (false);
    }
    const PresetContext *context =
        presetContexts().find((uint8_t)((slot - 1) / 12), (uint8_t)((slot - 1) % 12));
    return (context && context->preset && context->preset->isValid() && context->map
            && !context->suspended && !context->map->isReadyPending()
            && (mapRestores.find((uint8_t)(slot - 1)) == mapRestores.end()));
}

std::string hostDescribeLanes(void)
{
    static char text[8192];
    pipe_describeAll(text, sizeof text);
    return (text);
}

std::string hostModulationJson(void)
{
    char text[2048];
    modulation_describe(text, sizeof text);
    return (text);
}

std::string hostMidiAtJson(void)
{
    char text[256];
    midi_describeHeld(text, sizeof text);
    return ("{" + std::string(text) + ",\"horizonOption\":" + std::to_string(hostMidiHorizonOption())
            + "}");
}

void hostSetTransportClock(float bpm, int port)
{
    /* the board's ports: 0-2 the USB device's cables, 3-4 the DIN ports */
    MidiInterface::Type interface =
        (port >= 3) ? MidiInterface::Type::MidiIo : MidiInterface::Type::MidiUsbDev;
    uint8_t number = (uint8_t)((port >= 3) ? port - 3 : port);
    transport_setHostClock(bpm, (uint8_t)interface, number);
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
                hostLogf("host: --pin %d: not pinned (an empty slot, or too many)", slot);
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
