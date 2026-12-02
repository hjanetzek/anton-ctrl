/*
 * midi.cpp - the host side of the MIDI ports (see midi.h).
 */
#include "midi.h"
#include "hostapi.h"
#ifdef HOST_WITH_ALSA
#include "alsamidi.h"
#endif
#ifdef HOST_WITH_JACK
#include "jackmidi.h"
#endif

#include <atomic>
#include <stdio.h>
#include <string.h>
#include <string>
#include <time.h>

bool midiTrace = false;
bool midiAlsa = false;
bool midiJack = false;
bool midiDropClockIn = false;
bool midiTaggedSysexThrough = false;

/* a whole transport message: Clock, Start, Continue, Stop, or Song Position */
static bool isTransportMessage(const uint8_t *bytes, size_t length)
{
    if (length == 1) {
        return bytes[0] == 0xF8 || bytes[0] == 0xFA || bytes[0] == 0xFB || bytes[0] == 0xFC;
    }
    return length == 3 && bytes[0] == 0xF2;
}

static void trace(const char *direction, int port, int cable, const uint8_t *bytes,
                  size_t length, const char *source)
{
    std::string text;
    char hex[4];
    for (size_t i = 0; i < length && i < 48; i++) {
        snprintf(hex, sizeof hex, " %02X", bytes[i]);
        text += hex;
    }
    if (length > 48) {
        text += " ... (" + std::to_string(length) + " bytes)";
    }
    char where[32];
    if (port >= hostMidiHostPort1 && cable > 0) {
        snprintf(where, sizeof where, "%s:%d", hostMidiPortName(port), cable + 1);
    } else {
        snprintf(where, sizeof where, "%s", hostMidiPortName(port));
    }
    hostLogf("midi %s %s%s%s:%s", direction, where, source ? " " : "", source ? source : "",
             text.c_str());
}

void midiFromOutside(int port, const uint8_t *bytes, size_t length, const char *source)
{
    if (midiDropClockIn && isTransportMessage(bytes, length)) {
        return;
    }
    if (midiTrace) {
        trace("in ", port, 0, bytes, length, source);
    }
    hostMidiIn(port, bytes, length);
}

/* --- SysEx for the Electra itself on a source's input (the library) ---
 *
 * On the USB device ports (Port 1, Port 2) the firmware hands every message
 * with Electra's manufacturer id (F0 00 21 45) to its SysEx API
 * (SysexCallbacks.cpp: "accepting Electra SysEx messages on non-CTRL
 * port"), whatever follows; no preset ever sees one there. Every command of
 * that API acts on the whole runtime, not on the source whose input it came
 * in: reboot (7F 78) and update mode (7F 7F) stop the firmware for good
 * (ZE_EDEAD), the logger and its port (7F 7D, 14 7D), window repaints
 * (7F 7A), uploads, removals, swaps and staged commits into the card (01,
 * 04, 05, 06, 07), Lua run in the screen's context (08), preset, page and
 * set switches (09), MIDI learn (03), live control of the screen's preset
 * (14) and the memory markers (14 7E); its requests (02) answer on the
 * screen's port, not the source's. So in the library they
 * are dropped there (and CTRL in, which is the API's own port, is not read
 * at all). Other SysEx - a device's patch dump, a response a preset asked
 * for - goes the board's own way, untagged: every context hears it (midi.
 * onSysex, the devices' response matching, which check the device and the
 * header anyway). The MIDI ports (MIDI 1, MIDI 2) never reach the API: an
 * Electra SysEx there is a preset's like any other and is kept. */

namespace
{
std::atomic<uint64_t> sysexIgnored{ 0 };
std::atomic<uint64_t> sysexIgnoredLogged{ 0 };
std::atomic<uint64_t> sysexLastLogMs{ 0 };
/* the rest of a message being dropped, per tag and port: only that tag's
 * client's delivery thread touches its entries */
bool droppingSysex[73][hostMidiPorts];

uint64_t nowMs(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

const char *electraCommandName(const uint8_t *bytes, size_t length)
{
    if (length < 6) {
        return "a command";
    }
    const uint8_t command = bytes[4], object = bytes[5];
    if (command == 0x7F) {
        switch (object) {
            case 0x78:
                return "reboot";
            case 0x7F:
                return "update mode";
            case 0x7D:
                return "the logger";
            case 0x7A:
                return "window repaints";
            default:
                return "a system call";
        }
    }
    switch (command) {
        case 0x01:
            return "an upload";
        case 0x02:
            return "a request";
        case 0x03:
            return "MIDI learn";
        case 0x04:
            return "an update";
        case 0x05:
            return "a removal";
        case 0x06:
            return "a swap";
        case 0x07:
            return "a creation";
        case 0x08:
            return "Lua to run";
        case 0x09:
            return "a switch";
        case 0x14:
            return "live control";
        default:
            return "a command";
    }
}

/* one line a second at most, with the number ignored meanwhile */
void logIgnoredSysex(int tag, int port, const uint8_t *bytes, size_t length)
{
    const uint64_t count = ++sysexIgnored;
    const uint64_t now = nowMs();
    uint64_t last = sysexLastLogMs.load();
    if (last != 0 && now - last < 1000) {
        return;
    }
    if (!sysexLastLogMs.compare_exchange_strong(last, now)) {
        return;
    }
    const uint64_t before = sysexIgnoredLogged.exchange(count);
    char head[40] = "";
    size_t at = 0;
    for (size_t i = 0; i < length && i < 8 && at + 4 < sizeof head; i++) {
        at += (size_t)snprintf(head + at, sizeof head - at, "%s%02X", i ? " " : "", bytes[i]);
    }
    const uint64_t skipped = count - before - 1;
    char more[64] = "";
    if (skipped > 0) {
        snprintf(more, sizeof more, ", %llu more since the last line",
                 (unsigned long long)skipped);
    }
    static const char *const portNames[] = { "Port 1", "Port 2", "CTRL", "MIDI 1", "MIDI 2" };
    hostLogf("host: slot %d: Electra SysEx on %s in ignored, it acts on the whole runtime "
             "(%s%s: %s%s)",
             tag - 1, port >= 0 && port < 5 ? portNames[port] : "?", head,
             length > 8 ? " ..." : "", electraCommandName(bytes, length), more);
}
} // namespace

uint64_t midiSysexIgnored(void)
{
    return sysexIgnored;
}

bool midiFromOutsideTagged(int port, const uint8_t *bytes, size_t length, int tag,
                           const char *source)
{
    if (length == 0 || (midiDropClockIn && isTransportMessage(bytes, length))) {
        return true;
    }
    if (midiTrace) {
        trace("in ", port, 0, bytes, length, source);
    }
    const bool apiPort = port == 0 || port == 1;
    const bool tagOk = tag >= 0 && tag <= 72 && port >= 0 && port < hostMidiPorts;
    if (bytes[0] == 0xF0 || bytes[0] < 0x80) {
        bool &dropping = tagOk ? droppingSysex[tag][port] : droppingSysex[0][0];
        if (bytes[0] == 0xF0) {
            dropping = apiPort && tagOk && !midiTaggedSysexThrough && length >= 4 && bytes[1] == 0x00 && bytes[2] == 0x21
                       && bytes[3] == 0x45;
            if (dropping) {
                logIgnoredSysex(tag, port, bytes, length);
            }
        }
        if (dropping) {
            /* this message's, up to its F7 */
            if (memchr(bytes, 0xF7, length)) {
                dropping = false;
            }
            return true;
        }
    }
    if (bytes[0] == 0xF0 || length > 3) {
        /* SysEx: the board's own way, for every context */
        hostMidiIn(port, bytes, length);
        return true;
    }
    return hostMidiInTagged(port, bytes, length, tag);
}

void midiFromTransport(int port, const uint8_t *bytes, size_t length)
{
    if (midiTrace) {
        trace("in ", port, 0, bytes, length, "transport");
    }
    hostMidiIn(port, bytes, length);
}

void midiFromUsbHostDevice(int slot, int cable, const uint8_t *bytes, size_t length,
                           const char *source)
{
    if (midiDropClockIn && isTransportMessage(bytes, length)) {
        return;
    }
    if (midiTrace) {
        trace("in ", hostMidiHostPort1 + slot, cable, bytes, length, source);
    }
    hostUsbHostIn(slot, cable, bytes, length);
}

static std::atomic<HostMidiSink> outputTaps[4];

void midiAddOutputTap(HostMidiSink tap)
{
    for (auto &entry : outputTaps) {
        HostMidiSink none = nullptr;
        if (entry.compare_exchange_strong(none, tap)) {
            return;
        }
    }
}

static void sink(int port, int cable, const uint8_t *message, size_t length)
{
    if (midiTrace) {
        trace("out", port, cable, message, length, nullptr);
    }
#ifdef HOST_WITH_ALSA
    if (midiAlsa) {
        if (port >= hostMidiHostPort1) {
            alsaMidiSendUsbHost(port - hostMidiHostPort1, cable, message, length);
        } else {
            alsaMidiSend(port, message, length);
        }
    }
#endif
#ifdef HOST_WITH_JACK
    if (midiJack && port < hostMidiHostPort1) {
        jackMidiSend(port, message, length);
    }
#endif
    for (auto &entry : outputTaps) {
        if (HostMidiSink tap = entry.load()) {
            tap(port, cable, message, length);
        }
    }
}

void midiPoll(void)
{
    hostMidiPoll(sink);
}

void midiPollOutput(void)
{
    /* what is allocated here is the host's (the trace, the datagrams) */
    HostHeapUncounted host;
    hostMidiPollOutput(sink);
}

int midiPortByName(const char *name)
{
    for (int i = 0; i < hostMidiPorts + 2; i++) {
        if (strcasecmp(name, hostMidiPortName(i)) == 0) {
            return i;
        }
    }
    return -1;
}
