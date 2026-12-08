/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*
* This product includes software developed by the
* Electra One Project (http://electra.one/).
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.
*/

/**
 * @file MidiIo.h
 *
 * @brief A MIDI Host interface class.
 */

#pragma once

#include "MidiBase.h"
#include "USBDevice.h"
#include "usb/usb_midi.h"
#include "settings.h"

// \todo Move to the class as static members.
extern USBDevice USBDevices[];
extern USBHost usbHost;

#ifdef ANTON_HOST
/* the host build: a device standing for the USB HOST port itself, whatever
 * is plugged in (host/bsp/hostmidi.cpp; the library's JACK ports usbhost1
 * and usbhost2), nullptr for none */
MIDIDevice *hostUsbHostPortDevice(uint8_t port);
#endif

class MidiUsbHost : public MidiBase
{
public:
    /** The cable the Electra's messages go out on: a device's first. */
    static constexpr uint8_t deviceCable = 0;

    /**
     * @brief Calls f for each device assigned to the Electra port.
     *
     * The output for a port goes to every USB host socket whose device is
     * assigned to that port (USBDevice::midiBus, the configuration's
     * usbHostAssigments; port 1 by default). USBDevices is indexed by socket,
     * not by port: indexing it by the port sent port 1's output to socket 1
     * whatever was in it, and nothing to a device in socket 2.
     */
    template <typename F>
    static void forEachDeviceOn(uint8_t port, F f)
    {
        for (uint8_t i = 0; i < NR_OF_MIDI_INTERFACES; i++) {
            if ((USBDevices[i].midiDevice != NULL)
                && (USBDevices[i].midiBus == port)) {
                f(USBDevices[i].midiDevice);
            }
        }
#ifdef ANTON_HOST
        /* and to the port as such (the host's JACK port of USB HOST port
         * N), plugged in or not */
        if (MIDIDevice *device = hostUsbHostPortDevice(port)) {
            f(device);
        }
#endif
    }

    MidiUsbHost() : activePort(0)
    {
    }

    ~MidiUsbHost() = default;

    void send(uint8_t port,
              MidiMessage::Type type,
              uint8_t channel,
              uint8_t data1,
              uint8_t data2) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->send(
                static_cast<uint8_t>(type), data1, data2, channel, deviceCable);
        });
    }

    void send(uint8_t port, MidiMessage &message) override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->send(static_cast<uint8_t>(message.getType()),
                         message.getData1(),
                         message.getData2(),
                         message.getChannel(),
                         deviceCable);
        });
    }

    void send(uint8_t port, SysexBlock &sysexBlock) override
    {
        sendSysEx(port, sysexBlock);
    }

    void sendControlChange(uint8_t port,
                           uint8_t parameterNumber,
                           uint8_t value,
                           uint8_t channel) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendControlChange(
                parameterNumber, value, channel, deviceCable);
        });
    }

    void sendNoteOn(uint8_t port,
                    uint8_t channel,
                    uint8_t noteNumber,
                    uint8_t velocity) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendNoteOn(noteNumber, velocity, channel, deviceCable);
        });
    }

    void sendNoteOff(uint8_t port,
                     uint8_t channel,
                     uint8_t noteNumber,
                     uint8_t velocity) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendNoteOff(noteNumber, velocity, channel, deviceCable);
        });
    }

    void sendStart(uint8_t port) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendRealTime(usbMIDI.Start, deviceCable);
        });
    }

    void sendStop(uint8_t port) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendRealTime(usbMIDI.Stop, deviceCable);
        });
    }

    void sendTuneRequest(uint8_t port) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendTuneRequest(deviceCable);
        });
    }

    void sendProgramChange(uint8_t port,
                           uint8_t channel,
                           uint8_t programNumber) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendProgramChange(programNumber, channel, deviceCable);
        });
    }

    void sendSysEx(uint8_t port, SysexBlock &sysexBlock) override
    {
        size_t sysexBlockLength = sysexBlock.getLength();
        size_t readBytes = 0;
        size_t totalReadBytes = 0;
        // Divisible by three, as USB system exclusive packets need.
        uint8_t buffer[MemoryBlock::streamChunkSize];

        sysexBlock.seek(0);
        while ((readBytes = sysexBlock.readBytes(buffer, sizeof(buffer)))
               != 0) {
            totalReadBytes += readBytes;
            sendSysExPartial(
                port, buffer, readBytes, totalReadBytes == sysexBlockLength);
        }
    }

    void sendSysEx(uint8_t port,
                   uint8_t *sysexData,
                   uint16_t sysexDataLength) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendSysEx(sysexDataLength, sysexData, false, deviceCable);
        });
    }

    void sendSysExPartial(uint8_t port,
                          const uint8_t *sysexData,
                          uint16_t sysexDataLength,
                          bool complete) const
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendSysExPartial(
                sysexDataLength, sysexData, complete, deviceCable);
        });
    }

    void sendPitchBend(uint8_t port,
                       uint8_t channel,
                       uint16_t value) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendPitchBend(value - 8191, channel, deviceCable);
        });
    }

    void sendAfterTouchPoly(uint8_t port,
                            uint8_t channel,
                            uint8_t noteNumber,
                            uint8_t pressure) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendPolyPressure(
                noteNumber, pressure, channel, deviceCable);
        });
    }

    void sendAfterTouchChannel(uint8_t port,
                               uint8_t channel,
                               uint8_t pressure) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendAfterTouch(pressure, channel, deviceCable);
        });
    }

    void sendClock(uint8_t port) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendRealTime(usbMIDI.Clock, deviceCable);
        });
    }

    void sendContinue(uint8_t port) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendRealTime(usbMIDI.Continue, deviceCable);
        });
    }

    void sendActiveSensing(uint8_t port) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendRealTime(usbMIDI.ActiveSensing, deviceCable);
        });
    }

    void sendSystemReset(uint8_t port) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendRealTime(usbMIDI.SystemReset, deviceCable);
        });
    }

    void sendSongSelect(uint8_t port, uint8_t song) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendSongSelect(song, deviceCable);
        });
    }

    void sendSongPosition(uint8_t port, uint16_t beats) const override
    {
        forEachDeviceOn(port, [&](MIDIDevice *device) {
            device->sendSongPosition(beats, deviceCable);
        });
    }

    void readNoAction(uint8_t port) const override
    {
        if (USBDevices[port].midiDevice != NULL) {
            USBDevices[port].midiDevice->readNoAction();
        }
    }

    bool read(uint8_t port) override
    {
        activePort = port;
        if (USBDevices[port].midiDevice != NULL) {
            return (USBDevices[port].midiDevice->read());
        }
        return (false);
    }

    uint8_t getChannel(uint8_t port) const override
    {
        if (USBDevices[port].midiDevice != NULL) {
            return (USBDevices[port].midiDevice->getChannel());
        }
        return (0);
    }

    uint8_t getType(uint8_t port) const override
    {
        if (USBDevices[port].midiDevice != NULL) {
            return (USBDevices[port].midiDevice->getType());
        }
        return (0);
    }

    uint8_t getData1(uint8_t port) const override
    {
        if (USBDevices[port].midiDevice != NULL) {
            return (USBDevices[port].midiDevice->getData1());
        }
        return (0);
    }

    uint8_t getData2(uint8_t port) const override
    {
        if (USBDevices[port].midiDevice != NULL) {
            return (USBDevices[port].midiDevice->getData2());
        }
        return (0);
    }

    uint8_t getActivePort(void) const override
    {
        return (activePort);
    }

    void initialise(void) const override
    {
        delay(10);
        usbHost.begin();

        // \todo No partial SysEx callback handler available.
    }

    void enableThru(uint8_t port, bool shouldBeEnabled) override
    {
    }

private:
    uint8_t activePort;
};
