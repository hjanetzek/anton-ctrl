#include "SysexApi.h"
#include "System.h"
#include "ArduinoJson.h"
#include "MidiOutput.h"
#include "SubscribedEvents.h"
#include "FileTransfer.h"
#include "ScreenCapture.h"
#include "ParameterMap.h"
#include "ValueEvents.h"
#include "SurfaceOrigin.h"
#include "App.h"
#include "PotListener.h"
#include "settings.h"

SysexApi::SysexApi(MainDelegate &newDelegate,
                   CommandManager &newCommandManager)
    : delegate(newDelegate), commandManager(newCommandManager)
{
}

bool SysexApi::process(uint8_t port, const SysexBlock &sysexBlock)
{
    ElectraCommand cmd = sysexBlock.getElectraSysexCommand();
    MemoryBlock sysexPayload = sysexBlock.getElectraSysexPayload();
    ElectraCommand::Type command = cmd.getType();
    ElectraCommand::Object object = cmd.getObject();

    System::logger.write(
        LOG_INFO,
        "SysexApi::process: sysex received: command=%d, parameter=%d, byte1=%d",
        command,
        object,
        cmd.getByte1());

    /* A request nobody answers is worse than one that is refused: the host
     * cannot tell the difference between a message still in flight and one
     * that will never be answered, so its queue stops. Anything that reaches
     * the end of these chains is said "no" to. */
    bool handled = true;

    /* What a message does - the row and selection resets a page switch
     * causes among it - is of SysEx origin (docs/surface-link.md 6b). */
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);

    if (cmd.isFileRequest()) {
        if (object == ElectraCommand::Object::SnapshotList) {
            sendSnapshotList(port, sysexPayload);
        } else if (object == ElectraCommand::Object::FileSnapshot) {
            sendSnapshot(port, sysexPayload);
        } else if (object == ElectraCommand::Object::PresetList) {
            sendPresetList(port);
        } else if (object == ElectraCommand::Object::Location) {
            sendFileListing(port, sysexPayload);
        } else if (object == ElectraCommand::Object::File) {
            sendFile(port, sysexPayload);
        } else if (object == ElectraCommand::Object::PresetSlot) {
            sendPresetSlotInfo(port, cmd.getByte1(), cmd.getByte2());
        } else if (object == ElectraCommand::Object::UsbHostList) {
            sendUsbHostDevices(port);
        } else if (object == ElectraCommand::Object::SurfaceRow) {
            const uint8_t reply[] = { delegate.getRow() };
            sendSurfaceReply(port, ElectraCommand::Object::SurfaceRow, reply, 1);
        } else if (object == ElectraCommand::Object::SurfaceSelection) {
            const uint16_t id = delegate.getSelectedControl();
            const uint8_t reply[] = { (uint8_t)(id & 0x7F), (uint8_t)((id >> 7) & 0x7F) };
            sendSurfaceReply(port, ElectraCommand::Object::SurfaceSelection, reply, 2);
        } else if (object == ElectraCommand::Object::ParameterMap) {
            System::logger.write(LOG_ERROR, "SysexApi::sendParameterMap");
            foregroundMap().sendMap(port);
        } else if (object == ElectraCommand::Object::SurfaceView) {
            delegate.sendPageView(port);
        } else {
            handled = false;
        }
    } else if (cmd.isMidiLearnSwitch()) {
        if (object == ElectraCommand::Object::MidiLearnOff) {
            disableMidiLearn(port);
        } else {
            enableMidiLearn(port);
        }
    } else if (cmd.isSwitch()) {
        if (object == ElectraCommand::Object::PresetSlot) {
            switchPreset(port, cmd.getByte1(), cmd.getByte2());
        } else if (object == ElectraCommand::Object::Page) {
            switchPage(port, cmd.getByte1());
        } else if (object == ElectraCommand::Object::ControlSet) {
            switchControlSet(port, cmd.getByte1());
        } else if (object == ElectraCommand::Object::SurfaceRow) {
            if (delegate.setRow(cmd.getByte1())) {
                MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
            } else {
                MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
            }
        } else {
            handled = false;
        }
    } else if (cmd.isUpdateRuntime()) {
        if (object == ElectraCommand::Object::Control) {
            uint16_t controlId = cmd.getByte1() | cmd.getByte2() << 7;
            updateControl(port, controlId, sysexPayload);
        } else if (object == ElectraCommand::Object::SnapshotSlot) {
            setSnapshotSlot(port, sysexPayload);
        } else if (object == ElectraCommand::Object::PresetSlot) {
            setPresetSlot(port, cmd.getByte1(), cmd.getByte2());
        } else if (object == ElectraCommand::Object::EventSubscription) {
            subscribeEvents(port, cmd.getByte1(), sysexPayload);
        } else if (object == ElectraCommand::Object::ControlPort) {
            setControlPort(port, cmd.getByte1());
        } else if (object == ElectraCommand::Object::Value) {
            uint16_t controlId = cmd.getByte1() | cmd.getByte2() << 7;
            uint8_t handleId = cmd.getByte3();
            updateControlValueLabel(port, controlId, handleId, sysexPayload);
        } else if (object == ElectraCommand::Object::StatusBar) {
            setBottomBarText(port, sysexPayload);
        } else if (object == ElectraCommand::Object::SurfaceSelection) {
            const uint16_t controlId = cmd.getByte1() | cmd.getByte2() << 7;

            if (delegate.selectControl(controlId)) {
                MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
            } else {
                MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
            }
        } else if (object == ElectraCommand::Object::SurfaceKnob) {
            turnSurfaceKnob(port, sysexPayload);
        } else if (object == ElectraCommand::Object::SurfaceKnobTouch) {
            touchSurfaceKnob(port, sysexPayload);
        } else if (object == ElectraCommand::Object::SurfaceValue) {
            changeSurfaceValue(port, sysexPayload);
        } else if (object == ElectraCommand::Object::SurfaceActiveValue) {
            setSurfaceActiveValue(port, sysexPayload);
        } else {
            handled = false;
        }
    } else if (cmd.isUpdate()) {
        if (object == ElectraCommand::Object::SnapshotInfo) {
            updateSnapshot(port, sysexPayload);
        } else if (object == ElectraCommand::Object::PresetSlot) {
            updatePresetSlot(port, sysexPayload);
        } else {
            handled = false;
        }
    } else if (cmd.isRemove()) {
        if (object == ElectraCommand::Object::SnapshotInfo) {
            removeSnapshot(port, sysexPayload);
        } else if (object == ElectraCommand::Object::File) {
            removeFile(port, sysexPayload);
        } else if (object == ElectraCommand::Object::Location) {
            removeFileLocation(port, sysexPayload);
        } else if (object == ElectraCommand::Object::Directory) {
            removeDirectory(port, sysexPayload);
        } else {
            handled = false;
        }
    } else if (cmd.isCreate()) {
        if (object == ElectraCommand::Object::Directory) {
            createDirectory(port, sysexPayload);
        } else {
            handled = false;
        }
    } else if (cmd.isExecute()) {
        if (object == ElectraCommand::Object::PresetSlot) {
            reloadPresetSlot(port, sysexPayload);
        } else if (object == ElectraCommand::Object::Command) {
            runCommand(port, sysexPayload);
        } else {
            handled = false;
        }
    } else if (cmd.isSwap()) {
        if (object == ElectraCommand::Object::SnapshotInfo) {
            swapSnapshots(port, sysexPayload);
        } else {
            handled = false;
        }
    } else if (cmd.isEvent()) {
        if (cmd.getEvent() == ElectraCommand::Event::SnapshotBankSwitch) {
            uint8_t bankNumber = cmd.getByte1();
            System::logger.write(
                LOG_ERROR,
                "SysexApi::process: snapshot bank change event : bankNumber=%d",
                bankNumber);
            setCurrentSnapshotBank(port, bankNumber);
        }
    } else if (cmd.isSystemCall()) {
        if (object == ElectraCommand::Object::Screenshot) {
            takeScreenshot(port);
        } else {
            System::logger.write(LOG_ERROR,
                                 "SysexApi::process: application system call");
            handled = false;
        }
    } else {
        System::logger.write(LOG_ERROR,
                             "SysexApi::process: unknown sysex request");
        handled = false;
    }
    /* \todo This needs to be reviewed. Commands are taking care of ACK/NACK
     * by themselves. That is not in line with the file processing.
     */
    return (handled);
}

bool SysexApi::process(uint8_t port,
                       LocalFile &file,
                       ElectraCommand::Object fileType)
{
    bool status = false;

    if (fileType == ElectraCommand::Object::FilePreset) {
        status = loadPreset(port, file);
        if (status) {
            MidiOutput::sendPresetSlotChanged(MidiInterface::Type::MidiUsbDev,
                                              port);
        }
    } else if (fileType == ElectraCommand::Object::FileLua) {
        status = loadLua(port, file);
    } else if (fileType == ElectraCommand::Object::FileConfig) {
        status = loadConfig(port, file);
    } else if (fileType == ElectraCommand::Object::FileSnapshot) {
        status = importSnapshot(port, file);
    }
    return (status);
}

void SysexApi::sendSnapshotList(uint8_t port, MemoryBlock &sysexPayload)
{
    System::logger.write(LOG_ERROR, "SysexApi::sendSnapshotList");

    const size_t capacity = JSON_OBJECT_SIZE(1) + 500;
    StaticJsonDocument<capacity> doc;

    DeserializationError err = deserializeJson(doc, sysexPayload);

    if (err) {
        System::logger.write(
            LOG_ERROR,
            "sendSnapshotList: snapshot list parsing failed: %s",
            err.c_str());
        return;
    }

    const char *projectId = doc["projectId"].as<char *>();

    if (projectId) {
        delegate.sendSnapshotList(port, projectId);
    }
}

void SysexApi::sendSnapshot(uint8_t port, MemoryBlock &sysexPayload)
{
    System::logger.write(LOG_ERROR, "SysexApi::sendSnapshot");

    const size_t capacity = JSON_OBJECT_SIZE(1) + 500;
    StaticJsonDocument<capacity> doc;

    DeserializationError err = deserializeJson(doc, sysexPayload);

    if (err) {
        System::logger.write(LOG_ERROR,
                             "sendSnapshot: snapshot info parsing failed");
        return;
    }

    const char *projectId = doc["projectId"].as<char *>();
    uint8_t bankNumber = doc["bankNumber"].as<uint8_t>();
    uint8_t slot = doc["slot"].as<uint8_t>();

    delegate.sendSnapshot(port, projectId, bankNumber, slot);
}

void SysexApi::sendPresetList(uint8_t port) // \todo port does not belong here
{
    System::logger.write(LOG_ERROR, "SysexApi::sendPresetList");
    delegate.sendPresetList(port);
}

void SysexApi::enableMidiLearn(uint8_t port)
{
    System::logger.write(LOG_ERROR, "SysexApi::enableMidiLearn");
    delegate.enableMidiLearn();
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::disableMidiLearn(uint8_t port)
{
    System::logger.write(LOG_ERROR, "SysexApi::disableMidiLearn");
    delegate.disableMidiLearn();
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::switchPreset(uint8_t port, uint8_t bankNumber, uint8_t slot)
{
    System::logger.write(LOG_ERROR,
                         "SysexApi::switchPreset: port=%d, bank=%d, slot=%d",
                         port,
                         bankNumber,
                         slot);
    delegate.switchPreset(bankNumber, slot);
    MidiOutput::sendPresetSwitched(
        MidiInterface::Type::MidiUsbDev, port, bankNumber, slot);
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::switchPage(uint8_t port, uint8_t pageNumber)
{
    System::logger.write(LOG_ERROR,
                         "SysexApi::switchPreset: port=%d, page=%d",
                         port,
                         pageNumber);
    if (delegate.switchPage(pageNumber + 1)) {
        if (delegate.getSubscribedEvents() & SubscribedEvents::pages) {
            MidiOutput::sendPageSwitched(
                MidiInterface::Type::MidiUsbDev, port, pageNumber);
        }
        MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
    } else {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
    }
}

void SysexApi::switchControlSet(uint8_t port, uint8_t controlSetId)
{
    System::logger.write(LOG_ERROR,
                         "SysexApi::switchControlSet: port=%d, controlSetId=%d",
                         port,
                         controlSetId);
    if (delegate.switchControlSet(controlSetId)) {
        MidiOutput::sendControlSetSwitched(
            MidiInterface::Type::MidiUsbDev, port, controlSetId);
        MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
    } else {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
    }
}

void SysexApi::updateControl(uint8_t port,
                             uint16_t controlId,
                             MemoryBlock &sysexPayload)
{
    System::logger.write(LOG_ERROR, "SysexApi::updateControl");
    const size_t capacity = JSON_OBJECT_SIZE(1) + 500;
    StaticJsonDocument<capacity> doc;

    // skip first two bytes (after command and object)
    sysexPayload.read();
    sysexPayload.read();

    DeserializationError err = deserializeJson(doc, sysexPayload);

    if (err) {
        System::logger.write(LOG_ERROR,
                             "updateControl: control info parsing failed");
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    if (!doc["name"].isNull()) {
        const char *name = doc["name"].as<char *>();
        delegate.setControlName(controlId, name);
    }

    if (!doc["color"].isNull()) {
        uint32_t colour = Colours565::fromString(doc["color"].as<char *>());
        delegate.setControlColour(controlId, colour);
    }

    if (!doc["visible"].isNull()) {
        bool shouldBeVisible = doc["visible"].as<bool>();
        delegate.setControlVisible(controlId, shouldBeVisible);
    }

    if (!doc["value"].isNull()) {
        const char *valueId = doc["value"]["id"] | "value";
        const char *text = doc["value"]["text"] | "";
        delegate.setControlValueLabel(controlId, valueId, text);
    }

    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::updateControlValueLabel(uint8_t port,
                                       uint16_t controlId,
                                       uint8_t handleId,
                                       MemoryBlock &sysexPayload)
{
    // skip first three bytes (after command and object)
    sysexPayload.read();
    sysexPayload.read();
    sysexPayload.read();

    uint8_t buffer[20];
    auto length = sysexPayload.readBytes(buffer, sizeof(buffer) - 1);
    buffer[length] = '\0';
    delegate.setControlValueLabel(controlId, handleId, (char *)buffer);
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::setSnapshotSlot(uint8_t port, MemoryBlock &sysexPayload)
{
    System::logger.write(LOG_ERROR, "SysexApi::setSnapshotSlot");

    const size_t capacity = JSON_OBJECT_SIZE(1) + 500;
    StaticJsonDocument<capacity> doc;

    DeserializationError err = deserializeJson(doc, sysexPayload);

    if (err) {
        System::logger.write(LOG_ERROR,
                             "setSnapshotSlot: snapshot info parsing failed");
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    const char *projectId = doc["projectId"].as<char *>();
    uint8_t bankNumber = doc["bankNumber"].as<uint8_t>();
    uint8_t slot = doc["slot"].as<uint8_t>();

    delegate.setSnapshotSlot(projectId, bankNumber, slot);
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

bool SysexApi::loadPreset(uint8_t port, LocalFile &file)
{
    return (delegate.loadPreset(file));
}

bool SysexApi::loadLua(uint8_t port, LocalFile &file)
{
    return (delegate.loadLua(file));
}

bool SysexApi::loadConfig(uint8_t port, LocalFile &file)
{
    // this is commented out on purpose. We do not want to load the config here yet.
    //delegate.loadConfig(file);
    //MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);;
    return (true);
}

bool SysexApi::importSnapshot(uint8_t port, LocalFile &file)
{
    return (delegate.importSnapshot(file));
}

void SysexApi::setPresetSlot(uint8_t port, uint8_t bankNumber, uint8_t slot)
{
    System::logger.write(LOG_ERROR, "SysexApi::setPresetSlot");
    delegate.setPresetSlot(bankNumber, slot);
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::updateSnapshot(uint8_t port, MemoryBlock &sysexPayload)
{
    System::logger.write(LOG_ERROR, "SysexApi::updateSnapshot");

    const size_t capacity = JSON_OBJECT_SIZE(1) + 500;
    StaticJsonDocument<capacity> doc;

    DeserializationError err = deserializeJson(doc, sysexPayload);

    if (err) {
        System::logger.write(LOG_ERROR,
                             "updateSnapshot: snapshot info parsing failed");
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    const char *projectId = doc["projectId"].as<char *>();
    uint8_t bankNumber = doc["bankNumber"].as<uint8_t>();
    uint8_t slot = doc["slot"].as<uint8_t>();
    const char *name = doc["name"].as<char *>();
    uint32_t colour = Colours565::fromString(doc["color"].as<char *>());

    delegate.updateSnapshot(projectId, bankNumber, slot, name, colour);
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::updatePresetSlot(uint8_t port, MemoryBlock &sysexPayload)
{
    System::logger.write(LOG_ERROR, "SysexApi::updatePresetSlot");

    const size_t capacity = JSON_OBJECT_SIZE(1) + 500;
    StaticJsonDocument<capacity> doc;

    DeserializationError err = deserializeJson(doc, sysexPayload);

    if (err) {
        System::logger.write(
            LOG_ERROR, "updatePresetSlot: presetSlot info parsing failed");
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    uint8_t bankNumber = doc["bankNumber"].as<uint8_t>();
    uint8_t slot = doc["slot"].as<uint8_t>();
    const char *preset = doc["preset"].as<char *>();

    if (delegate.updatePresetSlot(bankNumber, slot, preset)) {
        MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
    } else {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
    }
}

void SysexApi::removeSnapshot(uint8_t port, MemoryBlock &sysexPayload)
{
    System::logger.write(LOG_ERROR, "SysexApi::removeSnapshot");

    const size_t capacity = JSON_OBJECT_SIZE(1) + 500;
    StaticJsonDocument<capacity> doc;

    DeserializationError err = deserializeJson(doc, sysexPayload);

    if (err) {
        System::logger.write(LOG_ERROR,
                             "removeSnapshot: snapshot info parsing failed");
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    const char *projectId = doc["projectId"].as<char *>();
    uint8_t bankNumber = doc["bankNumber"].as<uint8_t>();
    uint8_t slot = doc["slot"].as<uint8_t>();

    delegate.removeSnapshot(projectId, bankNumber, slot);
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::swapSnapshots(uint8_t port, MemoryBlock &sysexPayload)
{
    const size_t capacity = JSON_OBJECT_SIZE(1) + 500;
    StaticJsonDocument<capacity> doc;

    DeserializationError err = deserializeJson(doc, sysexPayload);

    if (err) {
        System::logger.write(LOG_ERROR,
                             "swapSnapshots: snapshot info parsing failed");
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    const char *projectId = doc["projectId"].as<char *>();
    uint8_t sourceBankNumber = doc["fromBankNumber"].as<uint8_t>();
    uint8_t sourceSlot = doc["fromSlot"].as<uint8_t>();
    uint8_t destBankNumber = doc["toBankNumber"].as<uint8_t>();
    uint8_t destSlot = doc["toSlot"].as<uint8_t>();

    delegate.swapSnapshots(
        projectId, sourceBankNumber, sourceSlot, destBankNumber, destSlot);
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::setCurrentSnapshotBank(uint8_t port, uint8_t bankNumber)
{
    if ((0 <= bankNumber) && (bankNumber <= 11)) {
        System::logger.write(
            LOG_ERROR, "setCurrentSnapshotBank: new bankNumber=%d", bankNumber);
        delegate.setCurrentSnapshotBank(bankNumber);
        MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
    } else {
        System::logger.write(LOG_ERROR,
                             "setCurrentSnapshotBank: invalid bankNumber=%d",
                             bankNumber);
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
    }
}

void SysexApi::setControlPort(uint8_t port, uint8_t newControlPort)
{
    if ((0 <= newControlPort) && (newControlPort <= 2)) {
        System::logger.write(
            LOG_ERROR, "setControlPort: new controlPort=%d", newControlPort);
        delegate.setControlPort(newControlPort);
        valueEvents.setPort(newControlPort);
        MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
    } else {
        System::logger.write(
            LOG_ERROR,
            "setControlPort: invalid port specified controlPort=%d",
            newControlPort);
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
    }
}

uint8_t SysexApi::getControlPort(void)
{
    return (delegate.getControlPort());
}

/*
 * 14 79 [flags] [flags2]: the first byte's seven events as the mk2 has them;
 * an optional second byte, bit 0: the value-change event (7E 0D, this
 * firmware's). A message with the first byte only - what a host written for
 * the mk2 sends - leaves the second byte's events as they were, so it cannot
 * turn on a flood it does not expect, nor turn off what another host asked
 * for with the second byte.
 */
void SysexApi::subscribeEvents(uint8_t port,
                               uint8_t newEvents,
                               const MemoryBlock &payload)
{
    System::logger.write(
        LOG_ERROR, "subscribeEvents: new events=%02x", newEvents);
    delegate.setSubscribedEvents(newEvents);

    if (payload.getLength() >= 2) {
        uint8_t bytes[2] = {};
        MemoryBlock block = payload;

        block.seek(0);
        block.readBytes(bytes, 2);
        valueEvents.setPort(delegate.getControlPort());
        valueEvents.setEnabled(bytes[1] & 0x01);
        System::logger.write(
            LOG_ERROR, "subscribeEvents: value changes=%d", bytes[1] & 0x01);
    }
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

/** What one preset slot holds. See Presets::sendSlotInfo(). */
void SysexApi::sendPresetSlotInfo(uint8_t port,
                                  uint8_t bankNumber,
                                  uint8_t slot)
{
    System::logger.write(LOG_ERROR,
                         "SysexApi::sendPresetSlotInfo: bank=%d, slot=%d",
                         bankNumber,
                         slot);
    delegate.sendPresetSlotInfo(port, bankNumber, slot);
}

void SysexApi::sendUsbHostDevices(uint8_t port)
{
    System::logger.write(LOG_ERROR, "SysexApi::sendUsbHostDevices");
    MidiOutput::sendUsbHostDevices(MidiInterface::Type::MidiUsbDev, port);
}

/**
 * @brief The text in the bottom bar, set by the host rather than by a script.
 *
 * The same place info.setText() writes to, so the two cannot disagree about
 * what is showing.
 */
/**
 * @brief Runs one of the instrument's commands.
 *
 * The payload is either the command's name on its own, which is what makes
 * this usable from anything that can send a SysEx message by hand, or a JSON
 * object when the command takes a number:
 *
 *     {"command":"switchPage","parameter":3}
 *
 * A name nothing answers to, or a number the command will not take, is a NACK
 * rather than silence - the host asked for something the instrument cannot do
 * and has to be told so.
 */
void SysexApi::runCommand(uint8_t port, MemoryBlock &sysexPayload)
{
    /* Long enough for the longest name and a small JSON object around it. */
    char payload[128];
    size_t length = sysexPayload.getLength();

    if (length > (sizeof(payload) - 1)) {
        length = sizeof(payload) - 1;
    }

    sysexPayload.seek(0);
    length = sysexPayload.readBytes((uint8_t *)payload, length);
    payload[length] = '\0';

    const char *name = payload;
    int16_t parameter = 0;

    StaticJsonDocument<192> doc;

    if (payload[0] == '{') {
        DeserializationError err = deserializeJson(doc, payload);

        if (err) {
            System::logger.write(LOG_ERROR,
                                 "SysexApi::runCommand: not JSON: %s",
                                 err.c_str());
            MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
            return;
        }

        name = doc["command"] | "";
        parameter = doc["parameter"] | (int16_t)0;
    }

    if (commandManager.run(name, parameter)) {
        MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
    } else {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
    }
}

void SysexApi::setBottomBarText(uint8_t port, MemoryBlock &sysexPayload)
{
    /* Forty is what the API documents, and one more for the terminator. Longer
     * text is cut rather than refused: the host asked for something to be
     * shown, and showing the front of it is closer to that than showing
     * nothing. */
    char text[41];
    size_t length = sysexPayload.getLength();

    if (length > (sizeof(text) - 1)) {
        length = sizeof(text) - 1;
    }

    sysexPayload.seek(0);
    length = sysexPayload.readBytes((uint8_t *)text, length);
    text[length] = '\0';

    delegate.setInfoText(text);
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

/**
 * @brief Loads a slot again, whatever is in it now.
 *
 * What a host does after writing a preset into a slot: the file on the card has
 * changed and the panel has not. A request with no bank and slot reloads the one
 * that is showing, which is how the host tools ask for it most of the time.
 */
void SysexApi::reloadPresetSlot(uint8_t port, MemoryBlock &sysexPayload)
{
    if (sysexPayload.getLength() >= 2) {
        const uint8_t bankNumber = (uint8_t)sysexPayload.peek(0);
        const uint8_t slot = (uint8_t)sysexPayload.peek(1);

        System::logger.write(LOG_ERROR,
                             "SysexApi::reloadPresetSlot: bank=%d, slot=%d",
                             bankNumber,
                             slot);
        delegate.switchPreset(bankNumber, slot);
    } else {
        System::logger.write(LOG_ERROR, "SysexApi::reloadPresetSlot: current");
        delegate.reloadPreset();
    }

    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::sendFileListing(uint8_t port, MemoryBlock &sysexPayload)
{
    if (FileTransfer::namesASlot(sysexPayload)) {
        if (!FileTransfer::sendSlotListing(port, sysexPayload)) {
            MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        }
        return;
    }

    char directory[FileTransfer::maxPathLength];

    if (!FileTransfer::resolveLocation(
            directory, sizeof(directory), sysexPayload)) {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    FileTransfer::sendListing(port, directory);
}

void SysexApi::sendFile(uint8_t port, MemoryBlock &sysexPayload)
{
    char path[FileTransfer::maxPathLength];

    if (!FileTransfer::resolve(path, sizeof(path), sysexPayload)
        || !FileTransfer::sendFile(port, path)) {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    /* The file first and the acknowledgement after it, which is the shape the
     * host tools expect: the ACK is what tells them the transfer ended rather
     * than stopped. */
    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::removeFile(uint8_t port, MemoryBlock &sysexPayload)
{
    char path[FileTransfer::maxPathLength];

    if (!FileTransfer::resolve(path, sizeof(path), sysexPayload)
        || !Hardware::sdcard.deleteFile(path)) {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::removeFileLocation(uint8_t port, MemoryBlock &sysexPayload)
{
    char directory[FileTransfer::maxPathLength];

    if (!FileTransfer::resolveLocation(
            directory, sizeof(directory), sysexPayload)
        || !FileTransfer::removeLocation(directory)) {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::createDirectory(uint8_t port, MemoryBlock &sysexPayload)
{
    char directory[FileTransfer::maxPathLength];

    if (!FileTransfer::resolveLocation(
            directory, sizeof(directory), sysexPayload)
        || !FileTransfer::createDirectory(directory)) {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::removeDirectory(uint8_t port, MemoryBlock &sysexPayload)
{
    char directory[FileTransfer::maxPathLength];

    if (!FileTransfer::resolveLocation(
            directory, sizeof(directory), sysexPayload)
        || !FileTransfer::removeDirectory(directory)) {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

void SysexApi::takeScreenshot(uint8_t port)
{
    char filename[FileTransfer::maxPathLength];

    if (!ScreenCapture::saveNext(filename, sizeof(filename))) {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
        return;
    }

    MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
}

/* 01 50 [row], 01 51 [id lsb] [id msb]: the surface's state (6b) */
void SysexApi::sendSurfaceReply(uint8_t port,
                                ElectraCommand::Object object,
                                const uint8_t *bytes,
                                uint8_t count)
{
    uint8_t data[10] = { 0xF0, 0x00, 0x21, 0x45, FILE_UPLOAD, (uint8_t)object };

    for (uint8_t i = 0; i < count; i++) {
        data[6 + i] = bytes[i];
    }
    data[6 + count] = 0xF7;

    SysexBlock sysexBlock = SysexBlock(App::get()->sysexPool.openMemoryBlock());
    sysexBlock.writeBytes(data, 7 + count);
    sysexBlock.close();
    MidiOutput::sendSysEx(MidiInterface::Type::MidiUsbDev, port, sysexBlock);
}

/* --- the generic provider (docs/surface-link.md 6c) --- */

namespace
{
/* One step of 14 53 is the panel's knob step, a 64th of a turn: what the
 * window's mouse wheel and the control port's "pot N 1" turn a knob by. A
 * fine step is an eighth of it. What a step is worth is the control's
 * business, as for the hardware: a proportional value moves its whole range
 * in POT_SWEEP_DEGREES (about 53 steps), a stepping one (a list, a pad,
 * a short range) one entry per POT_ENCODER_DETENT_DEGREES (8 steps). */
constexpr int32_t surfaceKnobStepCounts = POT_COUNTS_PER_REVOLUTION / 64;
constexpr int32_t surfaceKnobFineCounts = surfaceKnobStepCounts / 8;
/* the most handed to the broadcaster at once: a reading of the knobs never
 * carries more than half a turn */
constexpr int32_t surfaceKnobChunk = POT_COUNTS_PER_REVOLUTION / 2;

void readPayload(MemoryBlock &sysexPayload, char *buffer, size_t size)
{
    size_t length = sysexPayload.getLength();

    if (length > (size - 1)) {
        length = size - 1;
    }
    sysexPayload.seek(0);
    length = sysexPayload.readBytes((uint8_t *)buffer, length);
    buffer[length] = '\0';
}

void reply(uint8_t port, bool ok)
{
    if (ok) {
        MidiOutput::sendAck(MidiInterface::Type::MidiUsbDev, port);
    } else {
        MidiOutput::sendNack(MidiInterface::Type::MidiUsbDev, port);
    }
}
} // namespace

/*
 * 14 53 [pot] [delta lsb] [delta msb] [flags]: knob 1-12 of the current
 * control set turned by a signed 14-bit number of steps (two's complement in
 * 14 bits: 7F 7F is -1). flags bit 0: fine steps; bit 1: a touch begin before
 * the turn and a touch end after it. The turn goes to the PotBroadcaster as a
 * reading of the knob does, so everything a turn on the panel does follows.
 */
void SysexApi::turnSurfaceKnob(uint8_t port, MemoryBlock &sysexPayload)
{
    uint8_t bytes[4] = {};

    sysexPayload.seek(0);

    const size_t length = sysexPayload.readBytes(bytes, sizeof(bytes));

    if ((length < 3) || (bytes[0] < 1) || (bytes[0] > 12)) {
        reply(port, false);
        return;
    }

    const uint8_t potId = bytes[0] - 1;
    const int32_t raw = (bytes[1] & 0x7F) | ((bytes[2] & 0x7F) << 7);
    const int32_t delta = (raw >= 0x2000) ? (raw - 0x4000) : raw;
    const uint8_t flags = (length >= 4) ? bytes[3] : 0;
    const bool fine = (flags & 0x01) != 0;
    const bool withTouch = (flags & 0x02) != 0;
    int32_t counts =
        delta * (fine ? surfaceKnobFineCounts : surfaceKnobStepCounts);

    if (withTouch) {
        PotListener::potBroadcaster.potTouchDown(potId);
    }
    while (counts != 0) {
        const int32_t chunk = (counts > surfaceKnobChunk)    ? surfaceKnobChunk
                              : (counts < -surfaceKnobChunk) ? -surfaceKnobChunk
                                                             : counts;

        PotListener::potBroadcaster.potChange(potId, (int16_t)chunk);
        counts -= chunk;
    }
    if (withTouch) {
        PotListener::potBroadcaster.potTouchUp(potId);
    }
    reply(port, true);
}

/* 14 54 [pot] [0|1]: knob 1-12 touched (1) or let go (0) */
void SysexApi::touchSurfaceKnob(uint8_t port, MemoryBlock &sysexPayload)
{
    uint8_t bytes[2] = {};

    sysexPayload.seek(0);

    const size_t length = sysexPayload.readBytes(bytes, sizeof(bytes));

    if ((length < 2) || (bytes[0] < 1) || (bytes[0] > 12) || (bytes[1] > 1)) {
        reply(port, false);
        return;
    }
    if (bytes[1]) {
        PotListener::potBroadcaster.potTouchDown(bytes[0] - 1);
    } else {
        PotListener::potBroadcaster.potTouchUp(bytes[0] - 1);
    }
    reply(port, true);
}

/*
 * 14 55 <JSON>: {"controlId":N,"valueId":"attack","value":V},
 * {"controlId":N,"valueId":"attack","step":n} or
 * {"controlId":N,"valueId":"attack","default":true}. No valueId: the
 * control's active value.
 */
void SysexApi::changeSurfaceValue(uint8_t port, MemoryBlock &sysexPayload)
{
    char payload[192];

    readPayload(sysexPayload, payload, sizeof(payload));

    StaticJsonDocument<256> doc;

    if (deserializeJson(doc, payload) || !doc.is<JsonObject>()
        || !doc["controlId"].is<int>()) {
        reply(port, false);
        return;
    }

    const int controlId = doc["controlId"].as<int>();
    const char *valueId =
        doc["valueId"].is<const char *>() ? doc["valueId"].as<const char *>()
                                          : nullptr;
    bool ok = false;

    if ((controlId > 0) && (controlId < 0x4000)) {
        if (doc["value"].is<int>()) {
            ok = delegate.changeSurfaceValue(
                controlId,
                valueId,
                MainDelegate::SurfaceValueChange::value,
                doc["value"].as<long>());
        } else if (doc["step"].is<int>()) {
            ok = delegate.changeSurfaceValue(
                controlId,
                valueId,
                MainDelegate::SurfaceValueChange::step,
                doc["step"].as<long>());
        } else if (doc["default"] == true) {
            ok = delegate.changeSurfaceValue(
                controlId, valueId, MainDelegate::SurfaceValueChange::reset, 0);
        }
    }
    reply(port, ok);
}

/*
 * 14 56 <JSON>: {"controlId":N,"valueId":"decay"}, or {"controlId":N,
 * "next":true} / {"controlId":N,"prev":true}: the value the control's knob
 * turns.
 */
void SysexApi::setSurfaceActiveValue(uint8_t port, MemoryBlock &sysexPayload)
{
    char payload[128];

    readPayload(sysexPayload, payload, sizeof(payload));

    StaticJsonDocument<192> doc;

    if (deserializeJson(doc, payload) || !doc.is<JsonObject>()
        || !doc["controlId"].is<int>()) {
        reply(port, false);
        return;
    }

    const int controlId = doc["controlId"].as<int>();
    bool ok = false;

    if ((controlId > 0) && (controlId < 0x4000)) {
        if (doc["valueId"].is<const char *>()) {
            ok = delegate.setActiveValue(controlId,
                                         doc["valueId"].as<const char *>());
        } else if (doc["next"] == true) {
            ok = delegate.stepActiveValue(controlId, 1);
        } else if (doc["prev"] == true) {
            ok = delegate.stepActiveValue(controlId, -1);
        }
    }
    reply(port, ok);
}
