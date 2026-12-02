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

bool midiTrace = false;
bool midiAlsa = false;
bool midiJack = false;
bool midiDropClockIn = false;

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

bool midiFromOutsideTagged(int port, const uint8_t *bytes, size_t length, int tag,
                           const char *source)
{
    if (length == 0 || (midiDropClockIn && isTransportMessage(bytes, length))) {
        return true;
    }
    if (midiTrace) {
        trace("in ", port, 0, bytes, length, source);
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
