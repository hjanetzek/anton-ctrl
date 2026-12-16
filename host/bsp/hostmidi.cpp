/*
 * hostmidi.cpp - the MIDI ports of the board on the host (PLAN.md 3.5).
 *
 * Five ports, as byte streams to and from the host's MIDI layer (the ALSA
 * client, the control port's virtual cables):
 *
 *   0, 1, 2  the USB device cables (Port 1, Port 2, CTRL): bytes in are made
 *            into USB MIDI event packets (cable number, code index) and
 *            queued for the firmware's own bsp/usb/usb_midi.c
 *            (usb_host_receive); the packets it sends are taken apart again.
 *            A long SysEx arriving in fragments goes in as ordered packets,
 *            as the USB stack would deliver it.
 *   3, 4     the DIN ports (Serial1, Serial2): the Uart rings.
 *   5, 6     the USB host sockets: the firmware's midiDevice1 and
 *            midiDevice2 (USBHost_t36 MIDIDevice, host/usbhost). A device is
 *            attached with a name and USB ids; its cables are the ports of
 *            the ALSA client or virtual device behind it.
 *   7, 8     out only: the USB HOST interface's PORT_1 and PORT_2 as such
 *            (hostMidiHostOut1): what the firmware sends there whether a
 *            device is plugged in or not, through a device of its own that
 *            MidiUsbHost::forEachDeviceOn adds (hostUsbHostPortDevice);
 *            the library's JACK ports usbhost1 and usbhost2.
 *
 * hostMidiIn() may be called from any thread; hostMidiPoll() runs on the
 * firmware thread and hands complete outgoing messages to the sink.
 */
#include "Arduino.h"
#include "Uart.h"
#include "usb/usb_host.h"
#include "USBHost_t36.h"
#include "hostapi.h"
#include "MidiOwner.h"

#include <string>

#include <mutex>
#include <vector>

/* --- bytes to USB MIDI event packets, per cable --- */

struct Packetizer {
    uint8_t runningStatus = 0;
    uint8_t data[2];
    uint8_t have = 0;
    uint8_t need = 0;
    bool inSysex = false;
    uint8_t sysex[3];
    uint8_t sysexHave = 0;
};

static inline uint32_t packet(uint8_t cable, uint8_t cin, uint8_t b1, uint8_t b2 = 0, uint8_t b3 = 0)
{
    return (uint32_t)((cable << 4) | cin) | ((uint32_t)b1 << 8) | ((uint32_t)b2 << 16)
           | ((uint32_t)b3 << 24);
}

static void packetize(Packetizer &p, uint8_t cable, uint8_t b, std::vector<uint32_t> &out)
{
    if (b >= 0xF8) {
        out.push_back(packet(cable, 0xF, b)); /* real time, anywhere */
        return;
    }
    if (p.inSysex) {
        if (b == 0xF7) {
            p.sysex[p.sysexHave++] = b;
            uint8_t cin = p.sysexHave == 1 ? 0x5 : p.sysexHave == 2 ? 0x6 : 0x7;
            out.push_back(packet(cable, cin, p.sysex[0], p.sysexHave > 1 ? p.sysex[1] : 0,
                                 p.sysexHave > 2 ? p.sysex[2] : 0));
            p.inSysex = false;
            p.sysexHave = 0;
            return;
        }
        if (b < 0x80) {
            p.sysex[p.sysexHave++] = b;
            if (p.sysexHave == 3) {
                out.push_back(packet(cable, 0x4, p.sysex[0], p.sysex[1], p.sysex[2]));
                p.sysexHave = 0;
            }
            return;
        }
        /* a status byte ends an unterminated SysEx: it is dropped */
        p.inSysex = false;
        p.sysexHave = 0;
    }
    if (b == 0xF0) {
        p.inSysex = true;
        p.sysex[0] = b;
        p.sysexHave = 1;
        p.runningStatus = 0;
        return;
    }
    if (b >= 0x80) {
        p.have = 0;
        if (b < 0xF0) {
            p.runningStatus = b;
            p.need = ((b & 0xF0) == 0xC0 || (b & 0xF0) == 0xD0) ? 1 : 2;
        } else {
            p.runningStatus = 0; /* system common clears running status */
            if (b == 0xF1 || b == 0xF3) {
                p.runningStatus = b;
                p.need = 1;
            } else if (b == 0xF2) {
                p.runningStatus = b;
                p.need = 2;
            } else if (b == 0xF6) {
                out.push_back(packet(cable, 0x5, b));
            }
        }
        return;
    }
    if (!p.runningStatus) {
        return; /* a data byte without a status */
    }
    p.data[p.have++] = b;
    if (p.have < p.need) {
        return;
    }
    uint8_t s = p.runningStatus;
    uint8_t cin = s < 0xF0 ? (s >> 4) : (p.need == 1 ? 0x2 : 0x3);
    out.push_back(packet(cable, cin, s, p.data[0], p.need > 1 ? p.data[1] : 0));
    p.have = 0;
    if (s >= 0xF0) {
        p.runningStatus = 0;
    }
}

/* --- complete messages out of a byte stream --- */

struct Assembler {
    std::vector<uint8_t> message;
    uint8_t runningStatus = 0;
    uint8_t need = 0;
    bool inSysex = false;
    /* the tag of the message's first byte (MidiOwner.h) */
    uint8_t owner = 0;
};

/* the tag of the message being handed to the sink (hostMidiOutputOwner) */
static int sinkOwner = 0;
/* and its time, if stamped (hostMidiOutputTime), and its beat on the host's
 * transport (hostMidiOutputBeat) */
static uint64_t sinkTime = 0;
static double sinkBeats = -1;
static uint32_t sinkGen = 0;
/* the sink the output is polled to (the timed messages go straight to it) */
static HostMidiSink outputSink = nullptr;

bool (*hostMidiTimedCheck)(int tag) = nullptr;
uint32_t (*hostMidiTimedPeriodUs)(int tag) = nullptr;

uint64_t hostMidiOutputTime(void)
{
    return sinkTime;
}

uint32_t hostMidiOutputBeat(double *beats)
{
    if (beats) {
        *beats = sinkBeats;
    }
    return sinkGen;
}

extern "C" uint8_t hostMidiOwnerTag(void)
{
    return midiOwnerTag;
}

int hostMidiOutputOwner(void)
{
    return sinkOwner;
}

static void assemble(Assembler &a, uint8_t b, int port, HostMidiSink sink, int cable = 0,
                     uint8_t owner = 0)
{
    auto emit = [&](const std::vector<uint8_t> &m, uint8_t tag) {
        if (sink && !m.empty()) {
            sinkOwner = tag;
            sink(port, cable, m.data(), m.size());
            sinkOwner = 0;
        }
    };
    if (b >= 0xF8) {
        emit({ b }, owner);
        return;
    }
    if (a.inSysex) {
        a.message.push_back(b);
        if (b == 0xF7) {
            emit(a.message, a.owner);
            a.message.clear();
            a.inSysex = false;
        }
        return;
    }
    if (b == 0xF0) {
        a.inSysex = true;
        a.message.assign(1, b);
        a.owner = owner;
        return;
    }
    if (b >= 0x80) {
        a.message.assign(1, b);
        a.owner = owner;
        if (b < 0xF0) {
            a.runningStatus = b;
            a.need = ((b & 0xF0) == 0xC0 || (b & 0xF0) == 0xD0) ? 1 : 2;
        } else {
            a.runningStatus = 0;
            a.need = (b == 0xF1 || b == 0xF3) ? 1 : (b == 0xF2) ? 2 : 0;
            if (a.need == 0) {
                emit(a.message, a.owner);
                a.message.clear();
            }
        }
        return;
    }
    if (a.message.empty()) {
        if (!a.runningStatus) {
            return;
        }
        a.message.assign(1, a.runningStatus);
        a.owner = owner;
    }
    a.message.push_back(b);
    if (a.message.size() == (size_t)a.need + 1) {
        emit(a.message, a.owner);
        a.message.clear();
    }
}

/* --- the ports --- */

static std::mutex inLock;
static Packetizer packetizers[3];
static Assembler assemblers[5];

/* the USB host sockets */
extern MIDIDevice midiDevice1;
extern MIDIDevice midiDevice2;
static MIDIDevice *const hostDevices[2] = { &midiDevice1, &midiDevice2 };
static Packetizer hostPacketizers[2][16];
static Assembler hostAssemblers[2][16];

/* the USB HOST ports as such (7, 8): always attached, never read */
static MIDIDevice portDevice1((USBHost *)nullptr);
static MIDIDevice portDevice2((USBHost *)nullptr);
static MIDIDevice *portDevices[2] = { nullptr, nullptr }; /* once attached */
static Assembler portAssemblers[2];

MIDIDevice *hostUsbHostPortDevice(uint8_t port)
{
    if (port > 1) {
        return nullptr;
    }
    if (!portDevices[port]) {
        MIDIDevice *device = port ? &portDevice2 : &portDevice1;
        device->hostSetConnected(true, "", port ? "USB HOST 2" : "USB HOST 1");
        portDevices[port] = device;
    }
    return portDevices[port];
}

struct Attachment {
    int slot;
    bool attach;
    std::string manufacturer, product, serial;
    uint16_t vid, pid;
};
static std::vector<Attachment> attachments; /* under inLock, applied by the poll */

void hostUsbHostAttach(int slot, const char *manufacturer, const char *product,
                       const char *serial, uint16_t vid, uint16_t pid)
{
    if (slot < 0 || slot > 1) {
        return;
    }
    std::lock_guard<std::mutex> guard(inLock);
    attachments.push_back({ slot, true, manufacturer ? manufacturer : "",
                            product ? product : "", serial ? serial : "", vid, pid });
}

void hostUsbHostDetach(int slot)
{
    if (slot < 0 || slot > 1) {
        return;
    }
    std::lock_guard<std::mutex> guard(inLock);
    attachments.push_back({ slot, false, "", "", "", 0, 0 });
}

void hostUsbHostIn(int slot, int cable, const uint8_t *bytes, size_t length)
{
    if (slot < 0 || slot > 1 || cable < 0 || cable > 15) {
        return;
    }
    std::vector<uint32_t> packets;
    std::lock_guard<std::mutex> guard(inLock);
    for (size_t i = 0; i < length; i++) {
        packetize(hostPacketizers[slot][cable], (uint8_t)cable, bytes[i], packets);
    }
    for (uint32_t p : packets) {
        if (!hostDevices[slot]->hostReceive(p)) {
            break; /* the device's queue is full: dropped */
        }
    }
}

void hostMidiStart(void)
{
    /* the computer reads the USB device's MIDI from the start */
    usb_host_set_consumer(1);
}

void hostMidiIn(int port, const uint8_t *bytes, size_t length)
{
    if (port >= 0 && port < 3) {
        std::vector<uint32_t> packets;
        std::lock_guard<std::mutex> guard(inLock);
        for (size_t i = 0; i < length; i++) {
            packetize(packetizers[port], (uint8_t)port, bytes[i], packets);
        }
        if (!packets.empty()) {
            usb_host_receive(packets.data(), packets.size());
        }
    } else if (port == 3) {
        Serial1.hostReceive(bytes, length);
    } else if (port == 4) {
        Serial2.hostReceive(bytes, length);
    }
}

static int countOf(uint8_t cin)
{
    switch (cin) {
        case 0x2:
        case 0xC:
        case 0xD:
        case 0x6:
            return 2;
        case 0x5:
        case 0xF:
            return 1;
        case 0x3:
        case 0x4:
        case 0x7:
        case 0x8:
        case 0x9:
        case 0xA:
        case 0xB:
        case 0xE:
            return 3;
        default:
            return 0;
    }
}

void hostMidiPoll(HostMidiSink sink)
{
    /* devices plugged in and out: on the firmware thread, which reads
     * their state (scanUSBHost) */
    {
        std::lock_guard<std::mutex> guard(inLock);
        for (const Attachment &a : attachments) {
            hostDevices[a.slot]->hostSetConnected(a.attach, a.manufacturer.c_str(),
                                                  a.product.c_str(), a.serial.c_str(), a.vid,
                                                  a.pid);
        }
        attachments.clear();
    }
    hostMidiPollOutput(sink);
}

void hostMidiPollOutput(HostMidiSink sink)
{
    outputSink = sink;
    for (int slot = 0; slot < 2; slot++) {
        uint32_t packets[256];
        size_t n;
        while ((n = hostDevices[slot]->hostTakeTransmitted(packets, 256)) > 0) {
            for (size_t i = 0; i < n; i++) {
                uint32_t p = packets[i];
                uint8_t cable = (p >> 4) & 0x0F;
                uint8_t b[3] = { (uint8_t)(p >> 8), (uint8_t)(p >> 16), (uint8_t)(p >> 24) };
                int count = countOf(p & 0x0F);
                for (int j = 0; j < count; j++) {
                    assemble(hostAssemblers[slot][cable], b[j], 5 + slot, sink, cable);
                }
            }
        }
    }
    for (int port = 0; port < 2; port++) {
        if (!portDevices[port]) {
            continue;
        }
        uint32_t packets[256];
        uint8_t owners[256];
        size_t n;
        while ((n = portDevices[port]->hostTakeTransmitted(packets, 256, owners)) > 0) {
            for (size_t i = 0; i < n; i++) {
                uint32_t p = packets[i];
                uint8_t b[3] = { (uint8_t)(p >> 8), (uint8_t)(p >> 16), (uint8_t)(p >> 24) };
                int count = countOf(p & 0x0F);
                for (int j = 0; j < count; j++) {
                    assemble(portAssemblers[port], b[j], hostMidiHostOut1 + port, sink, 0,
                             owners[i]);
                }
            }
        }
    }

    /* the USB start of frame: the Teensy's USB interrupt sends a partly
     * filled MIDI packet every millisecond (usb_dev.c) */
    static uint32_t lastFrame = 0;
    if (micros() - lastFrame >= 1000) {
        lastFrame = micros();
        usb_midi_flush_output();
    }

    uint32_t packets[256];
    uint8_t owners[256];
    size_t n;
    while ((n = usb_host_take_transmitted(packets, owners, 256)) > 0) {
        for (size_t i = 0; i < n; i++) {
            uint32_t p = packets[i];
            uint8_t cable = (p >> 4) & 0x0F;
            uint8_t cin = p & 0x0F;
            uint8_t b[3] = { (uint8_t)(p >> 8), (uint8_t)(p >> 16), (uint8_t)(p >> 24) };
            int count = countOf(cin);
            if (cable < 3) {
                for (int j = 0; j < count; j++) {
                    assemble(assemblers[cable], b[j], cable, sink, 0, owners[i]);
                }
            }
        }
    }
    uint8_t bytes[256];
    Uart *uarts[2] = { &Serial1, &Serial2 };
    for (int u = 0; u < 2; u++) {
        while ((n = uarts[u]->hostTakeTransmitted(bytes, sizeof bytes, owners)) > 0) {
            for (size_t i = 0; i < n; i++) {
                assemble(assemblers[3 + u], bytes[i], 3 + u, sink, 0, owners[i]);
            }
        }
    }
}

const char *hostMidiPortName(int port)
{
    static const char *const names[] = { "port1", "port2", "ctrl",     "din1",    "din2",
                                         "host1", "host2", "usbhost1", "usbhost2" };
    return port >= 0 && port < 9 ? names[port] : "?";
}

/* --- the modulation engine's timed notes (luaPattern.h) --- */

#include "luaPattern.h"

namespace
{

bool timedOutput(uint8_t tag)
{
    bool (*check)(int) = hostMidiTimedCheck;
    return outputSink && check && check(tag);
}

/* a whole message, stamped, straight to the sink (not through the USB and
 * UART buffers, which would lose its time): as the firmware's interface and
 * port would have it go out (the sink's port numbers, its owner's tag) */
bool sendAt(uint8_t tag, MidiInterface::Type interface, uint8_t port, const uint8_t *bytes,
            uint8_t length, uint64_t micros64, double beats, uint32_t gen)
{
    if (!outputSink || port > 2) {
        return false;
    }
    int sinkPort;
    switch (interface) {
        case MidiInterface::Type::MidiUsbDev:
            sinkPort = port;
            break;
        case MidiInterface::Type::MidiIo:
            if (port > 1) {
                return false;
            }
            sinkPort = 3 + port;
            break;
        case MidiInterface::Type::MidiUsbHost:
            if (port > 1) {
                return false;
            }
            sinkPort = hostMidiHostOut1 + port;
            break;
        default:
            return false;
    }
    sinkOwner = tag;
    sinkTime = hostMonotonicFromMicros(micros64);
    sinkBeats = gen ? beats : -1;
    sinkGen = gen;
    outputSink(sinkPort, 0, bytes, length);
    sinkTime = 0;
    sinkBeats = -1;
    sinkGen = 0;
    sinkOwner = 0;
    return true;
}

uint32_t timedPeriod(uint8_t tag)
{
    uint32_t (*period)(int) = hostMidiTimedPeriodUs;
    return period ? period(tag) : 0;
}

struct TimedHooks {
    TimedHooks()
    {
        patternTimedOutput = timedOutput;
        patternSendAt = sendAt;
        patternOutputPeriodUs = timedPeriod;
    }
} timedHooks;

} // namespace
