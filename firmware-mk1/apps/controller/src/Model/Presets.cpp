#include "Presets.h"
#include "PresetContexts.h"
#include "ContextState.h"
#include "ValueEvents.h"
#include "luaMk2.h"
#include "luaPipe.h"
#include "luaModulation.h"
#include "luaMidi.h"
#include "luaTransport.h"
#include "Profile.h"
#include "luaCallbacks.h"
#include "MidiOutput.h"
#include "MidiCallbacks.h"
#include "luaExtension.h"

#ifdef ANTON_HOST
/* the host's state restore (host/bsp/hostcontrolset.cpp): the map file to
 * load into the slot's (0-based presetId) map once, or false */
bool hostTakeMapRestore(uint8_t presetId, char *file, size_t size);
#endif

Presets::Presets(const char *newAppSandbox,
                 const bool &shouldKeepPresetState,
                 const bool &shouldLoadPresetStateOnStartup)
    : appSandbox(newAppSandbox),
      currentSlot(0),
      currentBankNumber(0),
      pendingSlot(0),
      pendingBankNumber(0),
      presetChangePending(false),
      readyForPresetSwitch(true),
      keepPresetState(shouldKeepPresetState),
      loadPresetStateOnStartup(shouldLoadPresetStateOnStartup),
      context(&foregroundContext()),
      preset(context->preset)
{
}

void Presets::assignPresetNames(void)
{
    for (uint16_t i = 0; i < NumSlots; i++) {
        char filename[MAX_FILENAME_LENGTH + 1];
        snprintf(filename, MAX_FILENAME_LENGTH, "%s/p%03d.epr", appSandbox, i);

        if (File file = Hardware::sdcard.createInputStream(filename)) {
            char presetName[Preset::MaxNameLength + 1];
            Preset::getPresetName(file, presetName, Preset::MaxNameLength);
            presetSlot[i].setPresetName(presetName);

            char projectId[Preset::MaxProjectIdLength + 1];
            Preset::getPresetProjectId(
                file, projectId, Preset::MaxProjectIdLength);
            presetSlot[i].setProjectId(projectId);
            System::logger.write(LOG_ERROR,
                                 "setting a preset name: %s, id=%d",
                                 presetSlot[i].getPresetName(),
                                 i);
            file.close();
        }
    }
}

void Presets::sendList(uint8_t port)
{
    bool firstRecord = true;
    char buf[256]; // TODO: fix buffer overflow issue

    buf[0] = 0xf0;
    buf[1] = 0x00;
    buf[2] = 0x21;
    buf[3] = 0x45;
    buf[4] = 0x01;
    buf[5] = (char)ElectraCommand::Object::PresetList;

    sprintf(buf + 6,
            "{\"version\":1,\"current\":{\"bankNumber\":%d,\"slot\":%d},\"presets\":[",
            currentBankNumber,
            currentSlot);

    MidiOutput::sendSysExPartial(MidiInterface::Type::MidiUsbDev,
                                 port,
                                 (uint8_t *)buf,
                                 strlen(buf + 6) + 6,
                                 false);

    for (uint8_t i = 0; i < 72; i++) {
        if (strlen(presetSlot[i].getPresetName()) > 0) {
            char luaFilename[MAX_FILENAME_LENGTH];
            System::context.formatLuaFilename(luaFilename, MAX_FILENAME_LENGTH, i);
            snprintf(buf,
                     sizeof(buf),
                     "%s{\"slot\":%d,\"bankNumber\":%d,\"name\":\"%s\",\"projectId\":\"%s\","
                     "\"hasLua\":%s,\"isPinned\":%s}",
                     (firstRecord) ? "" : ",",
                     i % 12,
                     i / 12,
                     presetSlot[i].getPresetName(),
                     presetSlot[i].getProjectId(),
                     Hardware::sdcard.exists(luaFilename) ? "true" : "false",
                     isPresetPinned(i) ? "true" : "false");
            firstRecord = false;
            MidiOutput::sendSysExPartial(MidiInterface::Type::MidiUsbDev,
                                         port,
                                         (uint8_t *)buf,
                                         strlen(buf),
                                         false);
        }
    }
    sprintf(buf, "]}");
    buf[2] = 0xf7;

    MidiOutput::sendSysExPartial(
        MidiInterface::Type::MidiUsbDev, port, (uint8_t *)buf, 3, false);

    System::sysExBusy = false;
}

/** Load preset.
 *  Read preset file and initialize all data structures to display and run the preset.
 */
bool Presets::loadPreset(LocalFile file)
{
    // Free current preset
    reset();
    /* and its context: the preset is loaded into a new one */
    renewContext();

    return (parseInto(*context,
                      file.getFilepath(),
                      (currentBankNumber * NumPresetsInBank) + currentSlot));
}

/* The preset file into a context's (empty) preset and map: the parse, the
 * initial values, the map's state. Any context, the foreground's or one
 * loaded in the background (pin). */
bool Presets::parseInto(PresetContext &c, const char *presetFile, uint8_t presetId)
{
    PROFILE_BEGIN(PresetLoad);
    Preset *preset = c.preset;
    PresetContext *context = &c;

    if (Hardware::sdcard.exists(presetFile)) {
        if (preset->load(presetFile) == true) {
            System::logger.write(
                LOG_INFO, "Default preset loaded: filename=%s", presetFile);
        }

        // Display the preset if valid.
        if (preset->isValid()) {
            /* its performance, if the slot has one */
            loadPerformance(c, presetId);
            // Initialise the parameterMap
            for (auto &control : preset->controls) {
                for (auto &value : control.values) {
                    control.setDefaultValue(value, false);
                }
            }
            context->map->compact();

            /* The mk1's memory holds one preset: the check is for that. With
             * other presets in memory (pinned, an mk2 feature) the model
             * has no figure to check against, and the load goes ahead. */
            if ((presetContexts().all().size() > 1)
                || (Hardware::ram.adj_free() > 62000)) {
                context->map->setProjectId(preset->getProjectId());
                /* The slot's name in the preset list is the file's, read at
                 * start-up and after an upload. A file written behind the
                 * firmware's back (a card edited elsewhere, the host's
                 * load) would keep the old name there: the preset just
                 * read says what the slot holds now. */
                presetSlot[presetId].setPresetName(preset->getName());
                presetSlot[presetId].setProjectId(preset->getProjectId());

                if (!loadPresetStateOnStartup
                    && !presetSlot[presetId].hasBeenAlreadyLoaded()) {
                    context->map->forget();
                }
                if (keepPresetState) {
                    context->map->recall();
                }
#ifdef ANTON_HOST
                /* the host's state restore (the control port's "state
                 * set"): the values it saved, as a kept state is recalled */
                {
                    char restoreFile[MAX_FILENAME_LENGTH + 1];
                    if (hostTakeMapRestore(presetId, restoreFile, sizeof(restoreFile))) {
                        context->map->load(restoreFile);
                    }
                }
#endif

                                // mark reset as loaded in this session
                presetSlot[presetId].setAlreadyLoaded(true);
                PROFILE_END(PresetLoad);
            } else {
                System::logger.write(
                    LOG_ERROR,
                    "Presets::loadPreset: Preset is too large: file=%s",
                    presetFile);
                /* The map chains the values preset->reset() frees, and the
                 * reset() that follows a failed load walks the chains: it
                 * goes first, as in reset() (B6). */
                context->map->clear();
                preset->reset();
                return (false);
            }
        } else {
            System::logger.write(LOG_ERROR,
                                 "Presets::loadPreset: Invalid preset: file=%s",
                                 presetFile);
            context->map->clear();
            preset->reset();
            return (false);
        }
    }

    return (true);
}

/** Mark preset slot
 *  Mark given preset slot as unused.
 */
void Presets::sendSlotInfo(uint8_t port, uint8_t bankNumber, uint8_t slot)
{
    char buf[256];

    const uint16_t slotId = (bankNumber * NumPresetsInBank) + slot;

    if (slotId >= NumSlots) {
        System::logger.write(
            LOG_ERROR,
            "sendSlotInfo: slot out of range: bank=%d, slot=%d",
            bankNumber,
            slot);
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    char luaFilename[MAX_FILENAME_LENGTH];
    System::context.formatLuaFilename(luaFilename, MAX_FILENAME_LENGTH, slotId);

    buf[0] = 0xf0;
    buf[1] = 0x00;
    buf[2] = 0x21;
    buf[3] = 0x45;
    buf[4] = 0x01;
    /* The slot's own object byte, not the list's. A host matches a reply to the
     * request it answers by that byte, so a reply carrying PresetList was
     * thrown away as somebody else's and the request timed out. */
    buf[5] = (char)ElectraCommand::Object::PresetSlot;

    snprintf(buf + 6,
             sizeof(buf) - 6,
             "{\"version\":1,\"bankNumber\":%d,\"slot\":%d,"
             "\"name\":\"%s\",\"projectId\":\"%s\",\"hasLua\":%s,"
             "\"isPinned\":%s}",
             bankNumber,
             slot,
             presetSlot[slotId].getPresetName(),
             presetSlot[slotId].getProjectId(),
             Hardware::sdcard.exists(luaFilename) ? "true" : "false",
             isPresetPinned(slotId) ? "true" : "false");

    MidiOutput::sendSysExPartial(MidiInterface::Type::MidiUsbDev,
                                 port,
                                 (uint8_t *)buf,
                                 strlen(buf + 6) + 6,
                                 false);

    const uint8_t stop = 0xf7;

    MidiOutput::sendSysExPartial(
        MidiInterface::Type::MidiUsbDev, port, &stop, 1, false);

    System::sysExBusy = false;
}

void Presets::removePreset(uint16_t slotId)
{
    /* Bounded. The slot number comes off the wire, and an out of range one
     * cleared whatever followed the array. */
    if (slotId >= NumSlots) {
        System::logger.write(
            LOG_ERROR, "removePreset: slot out of range: slotId=%d", slotId);
        return;
    }

    presetSlot[slotId].clear();
}

/** Reset preset.
 *  Re-initialize preset so that it is completely empty and ready for loading a new preset.
 */
void Presets::reset(void)
{
    teardown(*context, true);
}

/* A context's preset and script ended: onLeave (when @p leave, and only
 * if it was entered) and onExit, then everything it set up, its Lua state,
 * map and preset. The context itself stays (renewContext or destroy free
 * it). */
void Presets::teardown(PresetContext &c, bool leave)
{
    PresetContext *context = &c;
    Preset *preset = c.preset;

    // Nothing of the preset going away is due as a value-change event
    valueEvents.clear(c);

    // Disable the ParameterMap sync
    context->map->disable();
    if (keepPresetState) {
        context->map->keep();
    }

    /* The preset is left and destroyed in one step: this model keeps no
     * preset in memory to come back to. Both while it is still whole. */
    if (context->L) {
        if (leave) {
            preset_onLeave(*context);
        }
        preset_onExit(*context);
    }

    // The preset's timer ends with it
    timer_reset(*context);

    // its MIDI callbacks
    resetMidiCallbacks(*context);

    /* The Lua objects and callbacks the controls were given. lua_close frees
     * the registry itself; what has to go is the map of references into it,
     * or the next preset's control number one inherits this one's. */
    clearControlCallbacks(*context);

    /* What schedule.after(), every() and whenNotes() are holding, in the
     * registry of the state that is about to close. */
    schedule_reset(*context);
    modulation_reset(*context);
    pipe_reset(*context);
    if (context->state) {
        pipe_unlisten(&context->state->performance);
        context->state->performance.clear();
    }
    midi_resetPending(*context);
    midi_releaseSounding(*context);
    transport_reset(*context);

    // Reset Lua
    closeLua(*context);

    /* The parameter map first: its entries chain the preset's values
     * (LookupEntry::removeAllDestinations walks and rewrites them), which
     * preset->reset() frees. */
    context->map->clear();

    // Reset preset
    preset->reset();

    /* Everything the preset put in the display's memory dies with it. Without
     * this the stores only ever grow, and after enough preset loads they fill
     * up and new labels are silently lost. */
    if (presetContexts().all().size() <= 1) {
        /* Only when this is the only preset in memory: the stores are
         * shared, and another context's names, labels and bitmaps live in
         * them too (docs/per-preset-contexts.md 4.4). */
        Hardware::memory.stringPool.reset();
        Hardware::memory.bitmapPool.clear();
    }

    System::logger.write(LOG_TRACE,
                         "Controller::reset: preset memory deallocated");
    monitorFreeMemory();
}

/** Load preset identified with a preset Id
 *
 */
bool Presets::loadPresetById(uint8_t presetId)
{
    if (!readyForPresetSwitch) {
        System::logger.write(
            LOG_ERROR,
            "Controller::loadPresetById: still busy with swicthing previous preset");
        return (false);
    } else {
        readyForPresetSwitch = false;
    }

    // clear all entries in the frame buffer
    context->map->disable();
    System::tasks.disableRepaintGraphics();
    System::tasks.clearRepaintGraphics();

    if (presetId > 71) {
        presetId = 0;
    }

    setBankNumberAndSlot(presetId);
    LocalFile file(System::context.getCurrentPresetFile());

    // Remember the preset for the next startup
    System::runtimeInfo.setLastActivePreset(presetId);

    PresetContexts &contexts = presetContexts();
    PresetContext *old = context;
    PresetContext *kept = contexts.find(currentBankNumber, currentSlot);
    resumed = false;

    if (kept && (kept != old)) {
        /* A preset still in memory comes forward - pinned (it kept
         * running) or suspended (resumed) - its Lua state, map and page as
         * they were: onEnter only, no reload (UG p32, LX p6). The one
         * leaving gets onLeave and is kept, pinned or suspended. */
        const bool oldLoaded = old->preset && old->preset->isValid();
        if (oldLoaded) {
            leaveForeground(*old);
        }
        context = kept;
        preset = kept->preset;
        contexts.setForeground(kept);
        kept->lastShown = ++shownCounter;
        if (!oldLoaded || (!old->pinned && !old->suspended)) {
            contexts.destroy(old);
        }
        resume(*kept);
        kept->map->enable();
        preset_onEnter(*kept);
        evictSuspended();
        resumed = true;
        System::tasks.enableRepaintGraphics();
        readyForPresetSwitch = true;
        return (true);
    }

    // Try to load the preset
    bool loaded = false;
    bool status = false;

    if ((kept != old) && old->preset && old->preset->isValid()) {
        /* the one leaving is kept (pinned or suspended), or ends (no
         * suspended ones kept); the new one gets a context of its own */
        leaveForeground(*old);
        evictSuspended();
        context = contexts.create(currentBankNumber, currentSlot);
        preset = context->preset;
        contexts.setForeground(context);
        if (!old->pinned && !old->suspended) {
            contexts.destroy(old);
        }
        loaded = parseInto(*context, file.getFilepath(), presetId);
    } else {
        /* the same slot again (a reload: onExit), or nothing loaded yet */
        loaded = loadPreset(file);
    }
    context->lastShown = ++shownCounter;

    if (loaded) {
        System::logger.write(LOG_INFO,
                             "loadPresetById: preset loaded: name='%s'",
                             preset->getName());

        // Re-set Lua state and execute
        runPresetLuaScript();

        // Enable the ParameterMap sync
        context->map->enable(true);

        /* Where the cost of a preset actually shows. Taken after the Lua
         * script has run too, because that allocates as well. */
        traceMemory("preset-loaded");

        status = true;
    } else {
        reset();
        System::logger.write(LOG_ERROR,
                             "loadPresetById: preset loading failed: id=%d",
                             presetId);
    }

    System::tasks.enableRepaintGraphics();
    readyForPresetSwitch = true;

    return (status);
}

void Presets::runUploadedLuaScript(void)
{
    // clear all entries in the frame buffer
    context->map->disable();
    System::tasks.disableRepaintGraphics();
    System::tasks.clearRepaintGraphics();

    runPresetLuaScript();

    // Enable the ParameterMap sync
    context->map->enable(true);
    System::tasks.enableRepaintGraphics();
}

/** Run lua script
 *
 */
void Presets::runPresetLuaScript(void)
{
    runLuaIn(*context, System::context.getCurrentLuaFile());
}

/* A context's script (re)started: the old state ended (onExit), the file's
 * run, onLoad; onReady and onEnter come from the map's next pass. */
void Presets::runLuaIn(PresetContext &c, const char *luaFile)
{
    PresetContext *context = &c;

    /* A script replaced under a running preset is told it is ending, as the
     * mk2 tells it - onExit, without onLeave, since the preset stays. On a
     * load reset() has already closed the state and there is none here. */
    if (context->L) {
        preset_onExit(*context);
    }

    clearControlCallbacks(*context);
    schedule_reset(*context);
    modulation_reset(*context);
    pipe_reset(*context);
    midi_resetPending(*context);
    midi_releaseSounding(*context);
    transport_reset(*context);
    closeLua(*context);

    if (isLuaValid(luaFile)) {
        lua_State *L = initLua(*context);
        loadLuaLibs(L);
        /* persist()'s file is this script's slot, even when it is called
         * from onExit while the next preset is already being loaded */
        mk2_bindDataFile(L, luaFile);

        executeElectraLua(L, luaFile);

        // Assign Lua callbacks
        assignLuaCallbacks(L);

        // Trigger Lua onLoad function
        preset_onLoad(*context);

        // Mark map entries with Lua for processing
        context->map->scheduleLuaProcessing();
    }
}

/* The foreground going to the background, pinned: told onLeave, and its
 * map processing on again (the page view switched it off when it went). */
void Presets::leaveForeground(PresetContext &c)
{
    /* the screen's events end with it, unless every context has them */
    if ((&c == &foregroundContext()) && !valueEvents.isAllContexts()) {
        valueEvents.clear(c);
    }
    if (!c.pinned && (presetContexts().maxSuspended == 0)) {
        /* nothing kept: the preset ends (onLeave, onExit) */
        teardown(c, true);
        return;
    }
    if (c.L) {
        preset_onLeave(c);
    }
    if (c.pinned) {
        c.map->enable();
    } else {
        suspend(c);
    }
}

void Presets::suspend(PresetContext &c)
{
    c.suspended = true;
    c.suspendedAt = millis();
    c.map->disable();
    /* what it holds with midi.at: the note-offs now, the rest dropped; the
     * notes its script left sounding ended; a running clock stopped -
     * nothing of it would come while it is suspended */
    midi_resetPending(c);
    midi_releaseSounding(c);
    transport_suspend(c);
    System::logger.write(LOG_INFO, "suspend: slot %d suspended: name='%s'",
                         c.bank * NumPresetsInBank + c.slot + 1,
                         c.preset ? c.preset->getName() : "");
}

void Presets::resume(PresetContext &c)
{
    if (!c.suspended) {
        return;
    }
    c.suspended = false;
    /* its waits did not run out while it was suspended */
    if (c.state) {
        c.state->scheduler.shift(millis() - c.suspendedAt);
    }
    transport_resume(c);
    System::logger.write(LOG_INFO, "resume: slot %d resumed: name='%s'",
                         c.bank * NumPresetsInBank + c.slot + 1,
                         c.preset ? c.preset->getName() : "");
}

void Presets::end(PresetContext &c)
{
    System::logger.write(LOG_INFO, "end: slot %d ended: name='%s'",
                         c.bank * NumPresetsInBank + c.slot + 1,
                         c.preset ? c.preset->getName() : "");
    teardown(c, false);
    presetContexts().destroy(&c);
}

void Presets::evictSuspended(void)
{
    PresetContexts &contexts = presetContexts();

    while (true) {
        PresetContext *oldest = nullptr;
        uint8_t suspendedCount = 0;

        for (PresetContext *c : contexts.all()) {
            if (c->suspended) {
                suspendedCount++;
                if (!oldest || (c->lastShown < oldest->lastShown)) {
                    oldest = c;
                }
            }
        }
        if (!oldest
            || ((suspendedCount <= contexts.maxSuspended)
                && (contexts.all().size() < MaxContexts))) {
            return;
        }
        System::logger.write(LOG_INFO, "evict: the least recently shown suspended preset");
        end(*oldest);
    }
}

/* A slot pinned: its preset loaded in a context of its own in the
 * background (when it is not the one on screen), running from now on -
 * main chunk, onLoad, initial values, onReady; onEnter when it comes
 * forward. False when the slot is empty or the contexts are all in use. */
bool Presets::pin(uint8_t presetId)
{
    const uint8_t bank = presetId / NumPresetsInBank;
    const uint8_t slot = presetId % NumPresetsInBank;
    PresetContexts &contexts = presetContexts();

    if (PresetContext *live = contexts.find(bank, slot)) {
        /* on screen, or suspended: pinned, and a suspended one runs again
         * in the background */
        live->pinned = true;
        if (live->suspended) {
            resume(*live);
            live->map->enable();
        }
        System::logger.write(LOG_INFO, "pin: slot %d pinned: name='%s'", presetId + 1,
                             live->preset ? live->preset->getName() : "");
        return (true);
    }
    evictSuspended();
    /* presets in memory; an empty one on screen (the host's library keeps
     * the screen on an empty slot) takes no room */
    size_t loaded = 0;
    for (const PresetContext *other : contexts.all()) {
        loaded += (other->preset && other->preset->isValid()) ? 1 : 0;
    }
    if (loaded >= MaxContexts) {
        System::logger.write(LOG_ERROR, "pin: no room for another preset in memory (%d)",
                             MaxContexts);
        return (false);
    }

    char presetFile[MAX_FILENAME_LENGTH + 1];
    char luaFile[MAX_FILENAME_LENGTH + 1];
    System::context.formatPresetFilename(presetFile, MAX_FILENAME_LENGTH, presetId);
    System::context.formatLuaFilename(luaFile, MAX_FILENAME_LENGTH, presetId);
    if (!Hardware::sdcard.exists(presetFile)) {
        System::logger.write(LOG_ERROR, "pin: no preset in slot %d", presetId + 1);
        return (false);
    }

    PresetContext *c = contexts.create(bank, slot);
    c->pinned = true;

    if (!parseInto(*c, presetFile, presetId)) {
        teardown(*c, false);
        contexts.destroy(c);
        return (false);
    }
    if (isLuaValid(luaFile)) {
        runLuaIn(*c, luaFile);
    }
    c->map->enable(true);
    System::logger.write(LOG_INFO, "pin: slot %d pinned: name='%s'", presetId + 1,
                         c->preset->getName());
    return (true);
}

/* Unpinned: one in the background ends (onExit; it was told onLeave when
 * it went), the one on screen stays until it is switched away. */
void Presets::loadPerformance(PresetContext &c, uint8_t presetId)
{
    if (!c.state) {
        return;
    }
    Performance &performance = c.state->performance;
    char performanceFile[MAX_FILENAME_LENGTH + 1];

    pipe_unlisten(&performance);
    System::context.formatPerformanceFilename(performanceFile, MAX_FILENAME_LENGTH, presetId);
    performance.load(performanceFile);

    /* dataPipe: the file numbers bank and slot from 0 (PERF p7), the pipe
     * registry from 1 (pipe.subscribe). A sample is kept, and applied at
     * once while the preset is the foreground and its macro is up [I]. */
    PresetContext *context = &c;
    for (size_t i = 0; i < performance.references.size(); i++) {
        const PerformanceReference &reference = performance.references[i];
        for (size_t k = 0; k < reference.valueRefs.size(); k++) {
            const PerformanceValueRef &ref = reference.valueRefs[k];
            if (ref.mode != PerformanceValueRef::Mode::dataPipe) {
                continue;
            }
            pipe_listen(ref.pipeBank + 1,
                        ref.pipeSlot + 1,
                        ref.pipeName.c_str(),
                        &performance,
                        [context, i, k](float value) {
                            Performance &p = context->state->performance;
                            if (i >= p.references.size()) {
                                return;
                            }
                            PerformanceReference &r = p.references[i];
                            r.pipeSignal[k] = value;
                            if ((context == &foregroundContext()) && (r.macroValue > 0)
                                && context->delegate) {
                                context->delegate->applyMacroValue(r, k);
                            }
                        });
        }
    }
}

void Presets::reloadPerformance(uint8_t presetId)
{
    PresetContext *c = presetContexts().find(presetId / NumPresetsInBank,
                                             presetId % NumPresetsInBank);

    if (!c || !c->state) {
        return;
    }
    loadPerformance(*c, presetId);
    if ((c == &presetContexts().foreground()) && c->delegate) {
        c->delegate->performanceChanged();
    }
}

void Presets::slotReplaced(uint8_t presetId)
{
    PresetContext *c = presetContexts().find(presetId / NumPresetsInBank,
                                             presetId % NumPresetsInBank);

    if (!c) {
        return;
    }
    if (c->pinned) {
        System::logger.write(LOG_INFO, "pin: slot %d replaced, unpinned", presetId + 1);
        c->pinned = false;
    }
    /* one in the background (pinned or suspended) is the old preset: it
     * ends, and the slot loads the new one when it is shown */
    if (c != &presetContexts().foreground()) {
        end(*c);
    }
}

bool Presets::unpin(uint8_t presetId)
{
    PresetContexts &contexts = presetContexts();
    PresetContext *c = contexts.find(presetId / NumPresetsInBank, presetId % NumPresetsInBank);

    if (!c || !c->pinned) {
        return (false);
    }
    c->pinned = false;
    /* in the background: suspended, as any preset left (no onExit; it
     * ends when evicted) */
    if (c != &contexts.foreground()) {
        if (contexts.maxSuspended == 0) {
            end(*c);
        } else {
            suspend(*c);
            evictSuspended();
        }
    }
    return (true);
}

/* A new context for the slot being loaded, brought forward (the UI rebinds
 * to it), and the old one - torn down by reset() already - freed. */
void Presets::renewContext(void)
{
    PresetContext *old = context;
    PresetContexts &contexts = presetContexts();

    context = contexts.create(currentBankNumber, currentSlot);
    /* a pinned slot reloaded stays pinned */
    context->pinned = old->pinned;
    preset = context->preset;
    contexts.setForeground(context);
    contexts.destroy(old);
}

void Presets::setBankNumberAndSlot(uint8_t presetId)
{
    currentBankNumber = presetId / NumPresetsInBank;
    currentSlot = presetId % NumPresetsInBank;
    presetChangePending = false;
    setDefaultFiles(currentBankNumber, currentSlot);
}

void Presets::setBankNumberAndSlot(uint8_t newBankNumber, uint8_t newSlot)
{
    currentBankNumber = newBankNumber;
    currentSlot = newSlot;
    presetChangePending = false;
    setDefaultFiles(currentBankNumber, currentSlot);
}

void Presets::setPendingBankNumberAndSlot(uint8_t newBankNumber,
                                          uint8_t newSlot)
{
    pendingBankNumber = newBankNumber;
    pendingSlot = newSlot;
    presetChangePending = true;
}

uint8_t Presets::getPresetId(void) const
{
    return (currentBankNumber * NumPresetsInBank + currentSlot);
}

void Presets::setCurrentSlot(uint8_t newSlot)
{
    currentSlot = newSlot;
    presetChangePending = false;
    setDefaultFiles(currentBankNumber, currentSlot);
}

uint8_t Presets::getCurrentSlot(void) const
{
    return (currentSlot);
}

void Presets::setCurrentBankNumber(uint8_t newBankNumber)
{
    currentBankNumber = newBankNumber;
    presetChangePending = false;
    setDefaultFiles(currentBankNumber, currentSlot);
}

uint8_t Presets::getCurrentBankNumber(void) const
{
    return (currentBankNumber);
}

uint8_t Presets::getPendingSlot(void) const
{
    return (pendingSlot);
}

uint8_t Presets::getPendingBankNumber(void) const
{
    return (pendingBankNumber);
}

bool Presets::isPresetChangePending(void) const
{
    return (presetChangePending);
}

void Presets::setDefaultFiles(uint8_t newBankNumber, uint8_t newSlot)
{
    System::context.setCurrentFile(newBankNumber * NumPresetsInBank + newSlot);
}

const char *Presets::getPresetName(uint8_t slotId) const
{
    return presetSlot[slotId].getPresetName();
}

bool Presets::updateSlot(uint8_t presetId, const char *newPresetPath)
{
    bool success = false;

    char slotPresetFilename[MAX_FILENAME_LENGTH];
    char slotLuaFilename[MAX_FILENAME_LENGTH];

    // Format preset and Lua filenames based on the presetId
    System::context.formatPresetFilename(
        slotPresetFilename, MAX_FILENAME_LENGTH, presetId);
    System::context.formatLuaFilename(
        slotLuaFilename, MAX_FILENAME_LENGTH, presetId);

    // Delete existing preset and Lua files if they exist
    if (Hardware::sdcard.exists(slotPresetFilename)) {
        Hardware::sdcard.deleteFile(slotPresetFilename);
    }

    if (Hardware::sdcard.exists(slotLuaFilename)) {
        Hardware::sdcard.deleteFile(slotLuaFilename);
    }

    if (newPresetPath) {
        char tmpFilename[MAX_FILENAME_LENGTH];

        // Copy preset file
        System::context.formatPreloadedFilename(
            tmpFilename, MAX_FILENAME_LENGTH, newPresetPath, "epr");
        if (Hardware::sdcard.exists(tmpFilename)) {
            success =
                Hardware::sdcard.copyFile(tmpFilename, slotPresetFilename);
        }

        // Copy Lua file
        System::context.formatPreloadedFilename(
            tmpFilename, MAX_FILENAME_LENGTH, newPresetPath, "lua");
        if (success && Hardware::sdcard.exists(tmpFilename)) {
            success = Hardware::sdcard.copyFile(tmpFilename, slotLuaFilename);
        }
    }

    // Force preset reload, when the slot is used next time
    presetSlot[presetId].setAlreadyLoaded(false);

    return (success);
}

uint8_t Presets::convertToPresetId(uint8_t bankNumber, uint8_t slot)
{
    return (bankNumber * NumPresetsInBank) + slot;
}