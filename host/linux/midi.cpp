/*
 * midi.cpp - the host side of the MIDI ports (see midi.h).
 */
#include "midi.h"
#include "control.h"
#include "hostapi.h"
#ifdef HOST_WITH_ALSA
#include "alsamidi.h"
#endif

#include <stdio.h>
#include <string.h>
#include <string>

bool midiTrace = false;
bool midiAlsa = false;

static void trace(const char *direction, int port, const uint8_t *bytes, size_t length,
                  const char *source)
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
    fprintf(stderr, "midi %s %s%s%s:%s\n", direction, hostMidiPortName(port), source ? " " : "",
            source ? source : "", text.c_str());
}

void midiFromOutside(int port, const uint8_t *bytes, size_t length, const char *source)
{
    if (midiTrace) {
        trace("in ", port, bytes, length, source);
    }
    hostMidiIn(port, bytes, length);
}

static void sink(int port, const uint8_t *message, size_t length)
{
    if (midiTrace) {
        trace("out", port, message, length, nullptr);
    }
#ifdef HOST_WITH_ALSA
    if (midiAlsa) {
        alsaMidiSend(port, message, length);
    }
#endif
    controlVmidiOut(port, message, length);
}

void midiPoll(void)
{
    hostMidiPoll(sink);
}

int midiPortByName(const char *name)
{
    for (int i = 0; i < hostMidiPorts; i++) {
        if (strcasecmp(name, hostMidiPortName(i)) == 0) {
            return i;
        }
    }
    return -1;
}
