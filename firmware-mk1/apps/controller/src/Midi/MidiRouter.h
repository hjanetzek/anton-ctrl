#pragma once

#include "MidiInterface.h"
#include "MidiMessage.h"
#include "Config/Router.h"
#include "InstanceCallback.h"
#ifdef ANTON_HOST
#include "MidiOwner.h"
#include "luaContext.h"
#endif

typedef bool (*router_callback_t)(MidiInput &midiInput,
                                  MidiMessage &midiMessage);

typedef void (*router_sysex_callback_t)(MidiInput &midiInput,
                                        const uint8_t *sysExData,
                                        uint16_t sysExSize,
                                        bool complete);

class MidiRouter
{
public:
    explicit MidiRouter(const Router &newRouterConfig)
        : routerConfig(newRouterConfig)
    {
        InstanceCallback<bool(MidiInput & midiInput,
                              MidiMessage & midiMessage)>::callbackFunction =
            std::bind(&MidiRouter::routeMessage,
                      this,
                      std::placeholders::_1,
                      std::placeholders::_2);
        router_callback_t midiRouterCallback = static_cast<router_callback_t>(
            InstanceCallback<bool(MidiInput & midiInput,
                                  MidiMessage & midiMessage)>::callback);

        InstanceCallback<void(MidiInput & midiInput,
                              const uint8_t *sysExData,
                              uint16_t sysExSize,
                              bool complete)>::callbackFunction =
            std::bind(&MidiRouter::routePartialSysex,
                      this,
                      std::placeholders::_1,
                      std::placeholders::_2,
                      std::placeholders::_3,
                      std::placeholders::_4);
        router_sysex_callback_t midiRouterSysexCallback =
            static_cast<router_sysex_callback_t>(
                InstanceCallback<void(MidiInput & midiInput,
                                      const uint8_t *sysExData,
                                      uint16_t sysExSize,
                                      bool complete)>::callback);

        MidiInputCallback::routeMessageCallback = midiRouterCallback;
        MidiInputCallback::routePartialSysexCallback = midiRouterSysexCallback;
    }

    virtual ~MidiRouter() = default;

    /** Messages the router could not forward to a DIN port because the
     *  port's buffer was full. See forwardToMidiIo(). */
    static uint32_t droppedToMidiIo;
    /** The host's: channel messages not forwarded for a context that
     *  turned the thru off (midi.thru(false)). */
    static uint32_t thruStopped;

    /* A message forwarded. On the host it is the same note as the one that
     * came in (docs/note-ids-plan.md "The thru"): a note on, its note off
     * and its poly pressure carry the input message's id (midiInNoteId: the
     * router's when it came from zynthian's ring, else the input stage's
     * stand-in), so the host's output knows it again past the port's buffer
     * (midiNoteSentHook) and gives it no id of its own and no parent. */
    static void forward(MidiInterface::Type interface,
                        uint8_t port,
                        MidiMessage &midiMessage)
    {
#ifdef ANTON_HOST
        const MidiMessage::Type type = midiMessage.getType();
        const bool note = (type == MidiMessage::Type::NoteOn)
                          || (type == MidiMessage::Type::NoteOff)
                          || (type == MidiMessage::Type::AfterTouchPoly);
        const uint32_t id = note ? midiInNoteId : 0;
        MidiSendNoteScope scope(id, 0, 0);
        if ((id != 0) && midiNoteSentHook) {
            midiNoteSentHook(midiOwnerTag,
                             (uint8_t)interface,
                             port,
                             (uint8_t)type,
                             midiMessage.getChannel(),
                             midiMessage.getData1());
        }
#endif
        MidiOutput::send(interface,
                         port,
                         midiMessage.getType(),
                         midiMessage.getChannel(),
                         midiMessage.getData1(),
                         midiMessage.getData2());
    }

    /* This runs on the timer interrupt, and a DIN port is a 31250 baud line
     * behind a small buffer. Writing to it when the buffer is full waits a
     * millisecond a message, inside the interrupt, which starves the main
     * loop and overflows the queue the application reads - a burst of six
     * hundred messages from the host arrived at the application as two
     * hundred. A router cannot make a slow line faster; what it can do is
     * not take the rest of the instrument down with it. A message the line
     * has no room for is dropped and counted. */
    void forwardToMidiIo(uint8_t port, MidiMessage &midiMessage)
    {
        if (MidiOutput::canSend(MidiInterface::Type::MidiIo, port, 3)) {
            forward(MidiInterface::Type::MidiIo, port, midiMessage);
        } else {
            droppedToMidiIo++;
        }
    }

    bool routeMessage(MidiInput &midiInput, MidiMessage &midiMessage)
    {
        // Do not forward/process the CTRL messages. It is done on purpose for now.
        if (midiInput.getPort() == MIDI_CTRL_PORT) {
            System::logger.write(LOG_ERROR,
                                 "External MIDI control command arrived");
            return (true);
        }

#ifdef ANTON_HOST
        /* midi.thru(false) (LUA-API.md "Anton extensions"): the context the
         * message is meant for plays the notes itself; its channel
         * messages are not forwarded (system messages are: the clock,
         * the transport) */
        const uint8_t status = (uint8_t)midiMessage.getType();
        if ((status >= 0x80) && (status < 0xF0) && !midiThruFor(midiOwnerTag)) {
            thruStopped++;
            return (true);
        }
#endif

        if (midiInput.getInterfaceType() == MidiInterface::Type::MidiUsbDev) {
            if (routerConfig.usbDevToMidiIo) {
                forwardToMidiIo(midiInput.getPort(), midiMessage);
            }
            if (routerConfig.usbDevToUsbHost) {
                forward(MidiInterface::Type::MidiUsbHost, midiInput.getPort(), midiMessage);
            }
        }

        if (midiInput.getInterfaceType() == MidiInterface::Type::MidiIo) {
            if (routerConfig.midiIoToUsbDev) {
                forward(MidiInterface::Type::MidiUsbDev, midiInput.getPort(), midiMessage);
            }
            if (routerConfig.midiIoToUsbHost) {
                forward(MidiInterface::Type::MidiUsbHost, midiInput.getPort(), midiMessage);
            }
        }

        if (midiInput.getInterfaceType() == MidiInterface::Type::MidiUsbHost) {
            if (routerConfig.usbHostToMidiIo) {
                forwardToMidiIo(midiInput.getPort(), midiMessage);
            }
            if (routerConfig.usbHostToUsbDev) {
                forward(MidiInterface::Type::MidiUsbDev, midiInput.getPort(), midiMessage);
            }
        }

        return (true);
    }

    void routePartialSysex(MidiInput &midiInput,
                           const uint8_t *sysExData,
                           uint16_t sysExSize,
                           bool complete)
    {
        if (midiInput.getInterfaceType() == MidiInterface::Type::MidiUsbDev) {
            if (routerConfig.usbDevToMidiIo) {
                MidiOutput::sendSysExPartial(MidiInterface::Type::MidiIo,
                                             midiInput.getPort(),
                                             sysExData,
                                             sysExSize,
                                             complete);
            }
            if (routerConfig.usbDevToUsbHost) {
                MidiOutput::sendSysExPartial(MidiInterface::Type::MidiUsbHost,
                                             midiInput.getPort(),
                                             sysExData,
                                             sysExSize,
                                             complete);
            }
        }

        if (midiInput.getInterfaceType() == MidiInterface::Type::MidiIo) {
            if (routerConfig.midiIoToUsbDev) {
                MidiOutput::sendSysExPartial(MidiInterface::Type::MidiUsbDev,
                                             midiInput.getPort(),
                                             sysExData,
                                             sysExSize,
                                             complete);
            }
            if (routerConfig.usbDevToUsbHost) {
                MidiOutput::sendSysExPartial(MidiInterface::Type::MidiUsbHost,
                                             midiInput.getPort(),
                                             sysExData,
                                             sysExSize,
                                             complete);
            }
        }

        if (midiInput.getInterfaceType() == MidiInterface::Type::MidiUsbHost) {
            if (routerConfig.usbHostToMidiIo) {
                MidiOutput::sendSysExPartial(MidiInterface::Type::MidiIo,
                                             midiInput.getPort(),
                                             sysExData,
                                             sysExSize,
                                             complete);
            }
            if (routerConfig.usbHostToUsbDev) {
                MidiOutput::sendSysExPartial(MidiInterface::Type::MidiUsbDev,
                                             midiInput.getPort(),
                                             sysExData,
                                             sysExSize,
                                             complete);
            }
        }
    }

private:
    const Router &routerConfig;
};
