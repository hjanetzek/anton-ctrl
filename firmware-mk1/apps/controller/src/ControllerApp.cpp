#include "ControllerApp.h"
#include "PresetContexts.h"
#include "ContextState.h"
#include "MidiCallbacks.h"
#include <algorithm>
#include <vector>
#include "ValueEvents.h"
#include "ControlEvents.h"
#include "luaMidi.h"
#include "luaTransport.h"
#include "luaPipe.h"
#include "luaModulation.h"
#include "TaskRunScheduled.h"
#include "luaExtension.h"
#include "Trace.h"
#include "MiniLayout.h"

uint32_t MidiRouter::droppedToMidiIo = 0;
uint32_t MidiRouter::thruStopped = 0;

void Controller::initialise(void)
{
    // Set application context
    System::context.setAppName("ctrlv2");

    // Set delegates
    controlEventsMidi = &midi;

    /* The window and the command manager each need the other, so neither can
     * be handed the other at construction. */
    mainWindow.setCommandManager(&commandManager);
    luaCommandManager = &commandManager;

    /* The held notes are followed from the start, preset or none, so a
     * script that waits for a chord knows the keys already down. */
    MidiInputCallback::onAnyMessageCallback = &schedule_onMidiMessage;

    /* the modulation engine's samples, from the MIDI clock's interrupt */
    runMidiClockHook = &modulation_tick;

    /* the knobs follow the preset on screen: a Mini preset's are its own
     * (Model/MiniLayout.h) */
    MiniLayout::installKnobLayout();

    // Get info about the last used preset
    uint8_t presetId = System::runtimeInfo.getLastActivePreset();

    // Load Configuration or use defaults
    if (!loadConfig()) {
        appConfig.useDefault();
    }

    // Special boot - do not read the default preset
    if (Hardware::buttons[BUTTON_LEFT_TOP]->read()) {
        System::logger.write(LOG_ERROR,
                             "Special boot mode: do not read preset");
        System::context.setLoadDefaultFiles(false);
    } else if (Hardware::buttons[BUTTON_LEFT_MIDDLE]->read()) {
        Hardware::sdcard.format();
        System::runtimeInfo.setLastActivePreset(0);
    } else if (Hardware::buttons[BUTTON_LEFT_BOTTOM]->read()) {
        System::logger.write(LOG_ERROR, "Special boot: do not use knob touch");
        System::context.setTouchEnabled(false);
        //systemTasks.doNotUsePotTouch();
    }

    // Log free RAM (before the preset is loaded)
    monitorFreeMemory();

    /* Every preset context's map: the sandbox, and the change hook - the
     * value events, the MIDI out, the script's parameterMap.onChange. The
     * one there is now, and every one made from here on
     * (docs/per-preset-contexts.md). */
    PresetContexts &contexts = presetContexts();
    contexts.foregroundDelegate = &delegate;
    contexts.foreground().delegate = &delegate;
    auto configure = [this](PresetContext &context) {
        context.map->setAppSandbox(getApplicationSandbox());
        PresetContext *owner = &context;
        context.map->onChange = [this, owner](LookupEntry *entry, Origin origin) {
            if (!entry) {
                return;
            }
            const bool shown = (owner == &foregroundContext());

            /* the value-change event (7E 63), when a host asked for it:
             * the screen's only, or every context's (the anton
             * library) */
            if (shown || valueEvents.isAllContexts()) {
                valueEvents.note(*owner, entry, origin, millis());
            }

            TRACE_PMAP_CHANGE(origin,
                              entry->getMessage().getDeviceId(),
                              entry->getMessage().getType(),
                              entry->getMessage().getParameterNumber(),
                              entry->getMidiValue());

            if (origin != Origin::midi && origin != Origin::file) {
                // @todo taking the first message destination might not be ok
                // in some situations
                /* with the owner's devices (a background preset's too),
                 * sent for it (MidiOwner.h) */
                MidiOwnerScope sender(contextTag(*owner));
                Midi::PresetScope scope(midi, owner->preset);
                midi.sendMessage(entry->getMessage(), entry->getMidiValue());
            }

            // Execute only if Lua is loaded
            if (origin != Origin::mods) {
                if (owner->L) {
                    parameterMap_onChange(owner->L, entry, origin);
                }
            }
        };
    };
    configure(contexts.foreground());
    /* MIDI in to every context's script */
    installMidiDispatch();
    contexts.onCreate = configure;
    /* what holds the foreground's preset, rebound when another comes */
    contexts.onForeground = [this](PresetContext &context) {
        mainWindow.setPreset(context.preset);
        midi.setPreset(context.preset);
        midiLearn.setPreset(context.preset);
    };

    // Initialise list of presets stored in the controller
    model.presets.assignPresetNames();

    // load the default preset
    if (System::context.getLoadDefaultFiles()) {
        delegate.switchPreset(presetId / 12, presetId % 12);
    } else {
        delegate.initialiseEmpty();
    }

    /* pinning, from now on (the host's --pin and control port) */
    presetContexts().pin = [this](uint8_t presetId) { return (model.presets.pin(presetId)); };
    presetContexts().unpin = [this](uint8_t presetId) { return (model.presets.unpin(presetId)); };
    presetContexts().replaced = [this](uint8_t presetId) {
        model.presets.assignPresetNames();
        model.presets.slotReplaced(presetId);
    };

    // Log free RAM (after the preset is loaded and the default page displayed)
    monitorFreeMemory();

    // Finalise the initialisation
    System::logger.write(LOG_ERROR, "App initialisation completed");

    // Set logger status according to the saved configuration
    //System::logger.setStatus(System::runtimeInfo.getLoggerStatus());
}

/** Incoming MIDI message handler.
 *  handleIncomingMidiMessage () is called when a MIDI message arrives to Electra's
 *  MIDI ports (excluding Control port)
 */
void Controller::handleIncomingMidiMessage(const MidiInput &midiInput,
                                           const MidiMessage &midiMessage)
{
    PresetContexts &contexts = presetContexts();
    /* a message the host meant for one context (MidiOwner.h): the screen's
     * handling only when it is the one */
    const bool toShown = midiInReaches(contexts.foreground());

    if (toShown && (appConfig.router.usbDevToMidiControl == true)
        && (midiInput.getPort() == appConfig.router.midiControlPort)
        && ((appConfig.router.midiControlChannel == 0)
            || (midiMessage.getChannel()
                == appConfig.router.midiControlChannel))) {
        midiApi.process(midiMessage);
        if (appConfig.router.midiControlDrop) {
            return;
        }
    }

    if (System::context.getMidiLearn()) {
        if (toShown) {
            midiLearn.process(midiInput, midiMessage);
        }
    } else {
        if (toShown) {
            midi.process(midiInput, midiMessage);
        }
        /* every other running context's map hears it too, with its own
         * devices (a pinned preset responds to MIDI, UG p73) */
        const std::vector<PresetContext *> others(contexts.all().begin(), contexts.all().end());
        for (PresetContext *other : others) {
            const auto &all = contexts.all();
            if ((std::find(all.begin(), all.end(), other) != all.end())
                && (other != &contexts.foreground()) && !other->suspended && other->preset
                && other->state && midiInReaches(*other)) {
                Midi::PresetScope scope(midi, other->preset);
                midi.process(midiInput, midiMessage);
            }
        }
    }
}

/** Incoming file received handler.
 *  handleCtrlFileReceived () is called whenever file is received using
 *  the Electra upload SysEx command.
 */
bool Controller::handleCtrlFileReceived(uint8_t port,
                                        LocalFile file,
                                        ElectraCommand::Object fileType)
{
    bool status = false;

    if (fileType == ElectraCommand::Object::FileConfig) {
        status = applyChangesToConfig(file);
    } else if (fileType == ElectraCommand::Object::FilePerformance) {
        /* 01 11: checked, then the selected slot's performance (SX p29) */
        const char *reason = "";
        if (!Performance::validateFile(file.getFilepath(), &reason)) {
            System::logger.write(LOG_ERROR,
                                 "performance: the uploaded performance is not valid (%s): "
                                 "refused",
                                 reason);
            Hardware::sdcard.deleteFile(file.getFilepath());
            return (false);
        }
        const uint8_t presetId = model.presets.getPresetId();
        char performanceFile[MAX_FILENAME_LENGTH + 1];
        System::context.formatPerformanceFilename(performanceFile, MAX_FILENAME_LENGTH, presetId);
        if (Hardware::sdcard.exists(performanceFile)) {
            Hardware::sdcard.deleteFile(performanceFile);
        }
        if (!Hardware::sdcard.renameFile(file.getFilepath(), performanceFile)) {
            return (false);
        }
        System::logger.write(LOG_INFO, "performance: stored in slot %d", presetId + 1);
        model.presets.reloadPerformance(presetId);
        status = true;
    } else {
        status = sysexApi.process(port, file, fileType);

        if (fileType == ElectraCommand::Object::FilePreset) {
            model.presets.assignPresetNames();
        }
    }

    return (status);
}

/** A file a staged commit replaced: a preset in memory whose preset or
 *  script file it is loses its pin (UG p73: a new preset uploaded into the
 *  slot) and, in the background, ends. */
void Controller::handleFileReplaced(const char *path)
{
    std::vector<uint8_t> replaced;
    std::vector<uint8_t> performances;

    for (PresetContext *context : presetContexts().all()) {
        const uint8_t presetId = (context->bank * Presets::NumPresetsInBank) + context->slot;
        char presetFile[MAX_FILENAME_LENGTH + 1];
        char luaFile[MAX_FILENAME_LENGTH + 1];
        System::context.formatPresetFilename(presetFile, MAX_FILENAME_LENGTH, presetId);
        System::context.formatLuaFilename(luaFile, MAX_FILENAME_LENGTH, presetId);
        if ((strcmp(path, presetFile) == 0) || (strcmp(path, luaFile) == 0)) {
            replaced.push_back(presetId);
        }
        char performanceFile[MAX_FILENAME_LENGTH + 1];
        System::context.formatPerformanceFilename(performanceFile, MAX_FILENAME_LENGTH, presetId);
        if (strcmp(path, performanceFile) == 0) {
            performances.push_back(presetId);
        }
    }
    for (uint8_t presetId : performances) {
        model.presets.reloadPerformance(presetId);
    }
    for (uint8_t presetId : replaced) {
        model.presets.slotReplaced(presetId);
    }
}

/** A swipe on the touchscreen: what it opens is the window's business. */
void Controller::handleSwipe(bool down, uint8_t zone)
{
    delegate.handleSwipe(down, zone);
}

/** Staged transaction applied.
 *  The files are already on the card; what is left is telling the rest of the
 *  application about them.
 */
void Controller::handleStagedFilesApplied(uint8_t port, bool currentSlotWritten)
{
    /* The names in the preset list come from the preset files, and a commit
     * may have replaced any of them. */
    model.presets.assignPresetNames();
    MidiOutput::sendPresetSlotChanged(MidiInterface::Type::MidiUsbDev, port);

    /* What is on screen is the preset that was read off the card, so a commit
     * that replaced that slot's files has to be read again or the panel goes
     * on showing the preset that is no longer there. */
    if (currentSlotWritten) {
        delegate.switchPreset(model.presets.getCurrentBankNumber(),
                              model.presets.getCurrentSlot());
    }
}

/** File removed handler.
 *  handleCtrlFileRemoved() is called whenever file is removed using
 *  the Electra upload SysEx command.
 */
bool Controller::handleCtrlFileRemoved(uint8_t bankNumber,
                                       uint8_t slot,
                                       ElectraCommand::Object fileType)
{
    /* The config has no slot, and removing it must not touch the preset list.
     * It used to reach here and clear whatever slot the bank and slot bytes of
     * a message that does not carry them happened to name. */
    if (fileType == ElectraCommand::Object::FilePerformance) {
        model.presets.reloadPerformance((bankNumber * Presets::NumPresetsInBank) + slot);
        return (true);
    }
    if ((fileType != ElectraCommand::Object::FilePreset)
        && (fileType != ElectraCommand::Object::PresetSlot)
        && (fileType != ElectraCommand::Object::FileLua)) {
        return (true);
    }

    const uint8_t currentPreset = model.presets.getCurrentSlot();
    const uint8_t currentPresetBank = model.presets.getCurrentBankNumber();

    /* The slot that was removed, not the one that is loaded. Computed from the
     * current slot, removing preset forty while preset one was loaded took
     * preset one's name out of the list and left forty's in it. */
    if (fileType != ElectraCommand::Object::FileLua) {
        model.presets.slotReplaced((bankNumber * Presets::NumPresetsInBank) + slot);
        model.presets.removePreset((bankNumber * Presets::NumPresetsInBank)
                                   + slot);
    }

    // If it is a current preset, reload it
    if ((currentPresetBank == bankNumber) && (currentPreset == slot)) {
        delegate.switchPreset(currentPresetBank, currentPreset);
    }

    return (true);
}

/** Electra SysEx handler
 *
 */
void Controller::handleElectraSysex(uint8_t port, const SysexBlock &sysexBlock)
{
    if (!sysexApi.process(port, sysexBlock)) {
        /* Said "no" rather than said nothing. A host matches a reply to its
         * request and holds the queue until one arrives, so a request the
         * firmware does not implement used to stop the conversation
         * altogether - the editor sat on a message that was never coming and
         * everything behind it waited too. */
        System::logger.write(
            LOG_ERROR,
            "handleElectraSysex: request not implemented, sending NACK");
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
    }
}

/** User configurable task
 * Currently misused for sending Patch request messages.
 */
void Controller::runScheduled(void)
{
    valueEvents.flush(millis());
    /* the row and selection events, after the 7E 07 that went with them */
    delegate.flushSurfaceEvents();
    /* every preset context's: the foreground's first. A copy, as a script
     * may end a context (a preset switch). */
    PresetContexts &contexts = presetContexts();
    std::vector<PresetContext *> order;
    order.push_back(&contexts.foreground());
    for (PresetContext *other : contexts.all()) {
        if (other != order.front()) {
            order.push_back(other);
        }
    }
    for (PresetContext *context : order) {
        const auto &all = contexts.all();
        if ((std::find(all.begin(), all.end(), context) == all.end())
            || context->suspended) {
            continue;
        }
        schedule_run(context->L, millis());
        /* the Lua callbacks the mk2's internal clock owes; its pulses and
         * the midi.at() sends go out from a timer (runMidiClock) */
        transport_run(context->L);
    }
    /* the modulation engine's main-loop half (its samples come from the
     * MIDI clock's interrupt): the parameters' bases, its pipes' samples
     * to the firmware's subscribers, its Lua functions */
    modulation_run();
    /* the data pipes' subscribed functions, for what was sent since */
    pipe_run();
}

void Controller::runUserTask(void)
{
    PatchRequest request;

    if (patchRequests.isEmpty() != true) {
                request = patchRequests.shift();
        const Device &device =
            model.presets.preset->getDevice(request.deviceId);

        if (device.isValid()) {
            midi.sendTemplatedSysex(
                device, 0, request.data.data(), request.data.size());
        }
    }

    if (model.presets.isPresetChangePending() == true) {
        delegate.switchPreset(model.presets.getPendingBankNumber(),
                              model.presets.getPendingSlot());
    }
}

/** Apply configuation change.
 *
 * Loads config from a (temp) file, merges it with existing, and writes
 * the new config file to the standard location
 */
bool Controller::applyChangesToConfig(LocalFile file)
{
    if (appConfig.load(file.getFilepath())) {
        configureApp();
        delegate.displayPage();
        Hardware::sdcard.deleteFile(System::context.getCurrentConfigFile());
        if (!file.rename(System::context.getCurrentConfigFile())) {
            System::logger.write(
                LOG_ERROR,
                "applyChangesToConfig: failed to update config: %s",
                System::context.getCurrentConfigFile());
        }
        return (true);
    }
    return (false);
}

/** Load configuration.
 *
 */
bool Controller::loadConfig(void)
{
    if (appConfig.load()) {
        configureApp();
        return (true);
    }
    return (false);
}

/** Reconfigure Electra at run-time
 *
 */
void Controller::configureApp(void)
{
    delegate.setActiveControlSetType(appConfig.uiFeatures.activeControlSetType);

    MidiOutput::enableThru(
        MidiInterface::Type::MidiIo, 0, appConfig.router.midiIo1Thru);
    MidiOutput::enableThru(
        MidiInterface::Type::MidiIo, 1, appConfig.router.midiIo2Thru);
}

/** USB Host port assigment callback
 * allback to determine assigment of USB device to USB Host ports.
 */
uint8_t Controller::getUsbHostPortAssigment(const char *productName)
{
    return appConfig.getUsbHostAssigment(productName);
}
