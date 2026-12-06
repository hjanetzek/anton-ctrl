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

#include "SysexCallbacks.h"
#include "SysexHandler.h"
#include "SysexHandlerCtrl.h"
#include "System.h"
#include "LinkInbox.h"

#include <string.h>

/* The handlers fill and copy SysEx buffers from the MIDI interrupt, so they
 * are kept below the SRAM bank boundary at 0x20000000, where an access
 * spanning SRAM_L and SRAM_U hard faults. See the linker script's
 * .bss.lowram. */
#define LOWRAM __attribute__((section(".bss.lowram")))

static LOWRAM SysexHandler handlerMidiIo1(MidiInterface::Type::MidiIo, 0);
static LOWRAM SysexHandler handlerMidiIo2(MidiInterface::Type::MidiIo, 1);
static LOWRAM SysexHandler handlerMidiUsbDev1(MidiInterface::Type::MidiUsbDev, 0);
static LOWRAM SysexHandler handlerMidiUsbDev2(MidiInterface::Type::MidiUsbDev, 1);
static LOWRAM SysexHandler handlerMidiUsbHost1(MidiInterface::Type::MidiUsbHost, 0);
static LOWRAM SysexHandler handlerMidiUsbHost2(MidiInterface::Type::MidiUsbHost, 1);
/*
 * One Electra command handler per USB device cable, not one for all three.
 * An Electra message arriving on Port 1 or Port 2 used to be handed to the
 * CTRL cable's handler, with one flag saying "an Electra message is in
 * progress" - which assumed that two of them never interleave. They do: a
 * primary drives the Electra Link on the CTRL cable in messages of several
 * packets, and a request bridged in on Port 1 that landed between two of
 * those packets was appended to the link message and lost, and the link
 * message with it. Each cable now keeps its own message and its own flag.
 */
static LOWRAM SysexHandlerCtrl handlerMidiUsbDevCtrl0(MidiInterface::Type::MidiUsbDev,
                                               0);
static LOWRAM SysexHandlerCtrl handlerMidiUsbDevCtrl1(MidiInterface::Type::MidiUsbDev,
                                               1);
static LOWRAM SysexHandlerCtrl handlerMidiUsbDevCtrl(MidiInterface::Type::MidiUsbDev,
                                              2);
static LOWRAM SysexHandlerCtrl handlerMidiUsbHostCtrl(MidiInterface::Type::MidiUsbHost,
                                               2);

static void deliverMidiIoSysExPort0(const uint8_t *sysExData,
                                    uint16_t sysExSize,
                                    bool complete)
{
    if (MidiInputCallback::routePartialSysexCallback) {
        MidiInput midiInput(MidiInterface::Type::MidiIo, 0);
        MidiInputCallback::routePartialSysexCallback(
            midiInput, sysExData, sysExSize, complete);
    }
    handlerMidiIo1.process(sysExData, sysExSize, complete);
}

static void deliverMidiIoSysExPort1(const uint8_t *sysExData,
                                    uint16_t sysExSize,
                                    bool complete)
{
    if (MidiInputCallback::routePartialSysexCallback) {
        MidiInput midiInput(MidiInterface::Type::MidiIo, 1);
        MidiInputCallback::routePartialSysexCallback(
            midiInput, sysExData, sysExSize, complete);
    }
    handlerMidiIo2.process(sysExData, sysExSize, complete);
}

static void deliverMidiUsbDevSysEx(uint8_t cable,
                                   const uint8_t *sysExData,
                                   uint16_t sysExSize,
                                   bool complete)
{
    // \todo accepting Electra SysEx messages on non-CTRL port will be replaced
    // with message routing. This is a quick fix for now, to allow @jhh working
    // on his ableton preset.
    static bool electraCommand[3] = { false, false, false };
    static SysexHandlerCtrl *const ctrlHandler[3] = { &handlerMidiUsbDevCtrl0,
                                                      &handlerMidiUsbDevCtrl1,
                                                      &handlerMidiUsbDevCtrl };

    if (cable > 2) {
        return;
    }

    if (sysExData[0] == 0xF0 && sysExData[1] == 0x00 && sysExData[2] == 0x21
        && sysExData[3] == 0x45) {
        electraCommand[cable] = true;
    }

    if (!electraCommand[cable] && (cable == 0 || cable == 1)) {
        if (MidiInputCallback::routePartialSysexCallback) {
            MidiInput midiInput(MidiInterface::Type::MidiUsbDev, cable);
            MidiInputCallback::routePartialSysexCallback(
                midiInput, sysExData, sysExSize, complete);
        }
    }

    if (electraCommand[cable]) {
        ctrlHandler[cable]->process(sysExData, sysExSize, complete, cable);
    } else if (cable == 0) {
        handlerMidiUsbDev1.process(sysExData, sysExSize, complete);
    } else if (cable == 1) {
        handlerMidiUsbDev2.process(sysExData, sysExSize, complete);
    } else {
        handlerMidiUsbDevCtrl.process(sysExData, sysExSize, complete);
    }

    if (complete) {
        electraCommand[cable] = false;
    }
}

static void deliverMidiUsbHostSysExPort0(uint8_t cable,
                                         const uint8_t *sysExData,
                                         uint16_t sysExSize,
                                         bool complete)
{
    if (cable != 2 && MidiInputCallback::routePartialSysexCallback) {
        MidiInput midiInput(MidiInterface::Type::MidiUsbHost, 0);
        MidiInputCallback::routePartialSysexCallback(
            midiInput, sysExData, sysExSize, complete);
    }
    if (cable == 2) {
        handlerMidiUsbHostCtrl.process(sysExData, sysExSize, complete);
    } else {
        handlerMidiUsbHost1.process(sysExData, sysExSize, complete);
    }
}

static void deliverMidiUsbHostSysExPort1(uint8_t cable,
                                         const uint8_t *sysExData,
                                         uint16_t sysExSize,
                                         bool complete)
{
    if (cable != 2 && MidiInputCallback::routePartialSysexCallback) {
        MidiInput midiInput(MidiInterface::Type::MidiUsbHost, 1);
        MidiInputCallback::routePartialSysexCallback(
            midiInput, sysExData, sysExSize, complete);
    }
    if (cable == 2) {
        handlerMidiUsbHostCtrl.process(sysExData, sysExSize, complete);
    } else {
        handlerMidiUsbHost2.process(sysExData, sysExSize, complete);
    }
}

/*
 * SysEx that arrives while the main loop is part way through drawing
 * (System::displayBusy()) waits here, in main memory, and is handed to the
 * handlers above the next time the interrupt runs with the display free.
 * The handlers write into the SysEx pool, which is in the display's memory,
 * through the display's registers that the drawing has set up for itself;
 * and some do more (start a CTRL upload, write a file). This used to be
 * "no MIDI is read during a repaint" (System::repaintActive), which held
 * back all MIDI - the clock, notes, the router - for as long as a page
 * took to draw.
 *
 * Interrupt context only (readMidi, readCtrlMidi), so not masked. Records
 * of: source, cable, complete, length (two bytes), the bytes. A callback
 * gets at most 128 bytes (a chunk of the USB, USB host and DIN MIDI
 * drivers), and readMidi() reads nothing while less than keepReserve is
 * free, so it does not run out of room.
 */
namespace
{
    enum class Source : uint8_t { MidiIo0, MidiIo1, UsbDev, UsbHost0, UsbHost1 };

    constexpr size_t keepCapacity = 16384;
    constexpr size_t keepReserve = 4096;
    constexpr size_t keepHeader = 5;
    LOWRAM uint8_t kept[keepCapacity];
    size_t keptLength = 0;
    bool handingOver = false;

    void deliver(Source source,
                 uint8_t cable,
                 const uint8_t *data,
                 uint16_t size,
                 bool complete)
    {
        switch (source) {
            case Source::MidiIo0:
                deliverMidiIoSysExPort0(data, size, complete);
                break;
            case Source::MidiIo1:
                deliverMidiIoSysExPort1(data, size, complete);
                break;
            case Source::UsbDev:
                deliverMidiUsbDevSysEx(cable, data, size, complete);
                break;
            case Source::UsbHost0:
                deliverMidiUsbHostSysExPort0(cable, data, size, complete);
                break;
            case Source::UsbHost1:
                deliverMidiUsbHostSysExPort1(cable, data, size, complete);
                break;
        }
    }

    /* true: kept, to be handed over later */
    bool keep(Source source,
              uint8_t cable,
              const uint8_t *data,
              uint16_t size,
              bool complete)
    {
        if (handingOver || ((keptLength == 0) && !System::displayBusy())) {
            return (false);
        }
        if (keptLength + keepHeader + size > keepCapacity) {
            /* cannot happen while readMidi() keeps to keepReserve */
            LinkInbox::countRefused();
            return (true);
        }
        uint8_t *record = kept + keptLength;
        record[0] = (uint8_t)source;
        record[1] = cable;
        record[2] = complete ? 1 : 0;
        record[3] = (uint8_t)(size & 0xFF);
        record[4] = (uint8_t)(size >> 8);
        memcpy(record + keepHeader, data, size);
        keptLength += keepHeader + size;
        return (true);
    }
} // namespace

void handOverKeptSysex(void)
{
    if ((keptLength == 0) || System::displayBusy()) {
        return;
    }
    handingOver = true;
    for (size_t at = 0; at < keptLength;) {
        const uint8_t *record = kept + at;
        uint16_t size = (uint16_t)(record[3] | (record[4] << 8));
        deliver((Source)record[0],
                record[1],
                record + keepHeader,
                size,
                record[2] != 0);
        at += keepHeader + size;
    }
    keptLength = 0;
    handingOver = false;
}

bool keptSysexHasRoom(void)
{
    return ((keepCapacity - keptLength) >= keepReserve);
}

void handleMidiIoSysExPort0(const uint8_t *sysExData,
                            uint16_t sysExSize,
                            bool complete)
{
    if (!keep(Source::MidiIo0, 0, sysExData, sysExSize, complete)) {
        deliverMidiIoSysExPort0(sysExData, sysExSize, complete);
    }
}

void handleMidiIoSysExPort1(const uint8_t *sysExData,
                            uint16_t sysExSize,
                            bool complete)
{
    if (!keep(Source::MidiIo1, 0, sysExData, sysExSize, complete)) {
        deliverMidiIoSysExPort1(sysExData, sysExSize, complete);
    }
}

void handleMidiUsbDevSysEx(uint8_t cable,
                           const uint8_t *sysExData,
                           uint16_t sysExSize,
                           bool complete)
{
    if (!keep(Source::UsbDev, cable, sysExData, sysExSize, complete)) {
        deliverMidiUsbDevSysEx(cable, sysExData, sysExSize, complete);
    }
}

void handleMidiUsbHostSysExPort0(uint8_t cable,
                                 const uint8_t *sysExData,
                                 uint16_t sysExSize,
                                 bool complete)
{
    if (!keep(Source::UsbHost0, cable, sysExData, sysExSize, complete)) {
        deliverMidiUsbHostSysExPort0(cable, sysExData, sysExSize, complete);
    }
}

void handleMidiUsbHostSysExPort1(uint8_t cable,
                                 const uint8_t *sysExData,
                                 uint16_t sysExSize,
                                 bool complete)
{
    if (!keep(Source::UsbHost1, cable, sysExData, sysExSize, complete)) {
        deliverMidiUsbHostSysExPort1(cable, sysExData, sysExSize, complete);
    }
}
