/*
 * midi.cpp - the host side of the MIDI ports (see midi.h).
 */
#include "midi.h"
#include "hostnotes.h"
#include "hostnumber.h"
#include "hostapi.h"
#ifdef HOST_WITH_ALSA
#include "alsamidi.h"
#endif
#ifdef HOST_WITH_JACK
#include "jackmidi.h"
#endif

#include <atomic>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <time.h>
#include <vector>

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

/* --- SysEx for the firmware itself on a source's input (the library) ---
 *
 * On the USB device ports (Port 1, Port 2) the firmware hands every message
 * with Electra One's manufacturer id (F0 00 21 45) to its SysEx API
 * (SysexCallbacks.cpp: "accepting Electra SysEx messages on non-CTRL
 * port"), whatever follows; no preset ever sees one there. Every command of
 * that API acts on the whole runtime, not on the source whose input it came
 * in: reboot (7F 78) and update mode (7F 7F) stop the firmware for good
 * (ANTON_EDEAD), the logger and its port (7F 7D, 14 7D), window repaints
 * (7F 7A), uploads, removals, swaps and staged commits into the card (01,
 * 04, 05, 06, 07), Lua run in the screen's context (08), preset, page and
 * set switches (09), MIDI learn (03), live control of the screen's preset
 * (14) and the memory markers (14 7E); its requests (02) answer on the
 * screen's port, not the source's. So in the library they
 * are dropped there (and CTRL in, which is the API's own port, is not read
 * at all). Other SysEx - a device's patch dump, a response a preset asked
 * for - is the source's like its other messages: assembled per source and
 * port from however many JACK events it came in (a long one is often split)
 * and handed whole to the tagged input (hostMidiInTaggedSysex), which gives
 * it to that source's context alone (midi.onSysex, onMessage, the devices'
 * response matching). The MIDI ports (MIDI 1, MIDI 2) never reach the API:
 * an Electra SysEx there is a preset's like any other and is kept. */

namespace
{
std::atomic<uint64_t> sysexIgnored{ 0 };
std::atomic<uint64_t> sysexIgnoredLogged{ 0 };
std::atomic<uint64_t> sysexLastLogMs{ 0 };

uint64_t nowMs(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

const char *sysexCommandName(const uint8_t *bytes, size_t length)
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
             length > 8 ? " ..." : "", sysexCommandName(bytes, length), more);
}
} // namespace

uint64_t midiSysexIgnored(void)
{
    return sysexIgnored;
}

namespace
{
/* the SysEx being assembled per tag and port, from however many events it
 * comes in: only that tag's client's delivery thread touches its entries
 * (not a real-time thread: the vector grows here) */
struct SysexAssembly {
    std::vector<uint8_t> bytes;
    bool active = false;
    bool tooLong = false;
};
SysexAssembly sysexAssembly[73][hostMidiPorts];

/* the bytes a message with this status has, 0 for none known */
size_t messageLength(uint8_t status)
{
    if (status < 0xF0) {
        const uint8_t type = status & 0xF0;
        return (type == 0xC0 || type == 0xD0) ? 2 : 3;
    }
    switch (status) {
        case 0xF1:
        case 0xF3:
            return 2;
        case 0xF2:
            return 3;
        case 0xF6:
        case 0xF8:
        case 0xFA:
        case 0xFB:
        case 0xFC:
        case 0xFE:
        case 0xFF:
            return 1;
        default:
            return 0;
    }
}

/* the note id and expression the input stage gave the message being
 * delivered (midiFromOutsideTagged's caller: a client's delivery thread) */
struct DeliveredNote {
    uint32_t id = 0;
    uint8_t kind = 0;
    float value = 0;
};
thread_local DeliveredNote deliveredNote;

bool deliverTagged(int port, const uint8_t *bytes, size_t length, int tag,
                   uint64_t monotonicUs = 0)
{
    const bool transport = isTransportMessage(bytes, length);
    if (midiDropClockIn && transport) {
        return true;
    }
    if (!transport && (deliveredNote.id != 0 || deliveredNote.kind != 0) && length >= 2
        && bytes[0] >= 0x80 && bytes[0] < 0xF0) {
        return hostMidiInTaggedNote(port, bytes, length, tag, 0, deliveredNote.id,
                                    deliveredNote.kind, deliveredNote.value);
    }
    if (transport && monotonicUs != 0) {
        /* the clock's arrival, not when the firmware read it */
        return hostMidiInTaggedAt(port, bytes, length, tag, monotonicUs);
    }
    return hostMidiInTagged(port, bytes, length, tag);
}

/* a whole SysEx message of a source: for its context alone, unless it is
 * for the firmware itself on Port 1 or 2 (above) */
bool deliverSysex(SysexAssembly &a, int port, int tag)
{
    const std::vector<uint8_t> &m = a.bytes;
    if (a.tooLong) {
        hostMidiInTaggedSysex(port, nullptr, 0, tag); /* counted as dropped */
        return false;
    }
    const bool apiPort = port == 0 || port == 1;
    if (apiPort && !midiTaggedSysexThrough && m.size() >= 4 && m[1] == 0x00 && m[2] == 0x21
        && m[3] == 0x45) {
        logIgnoredSysex(tag, port, m.data(), m.size());
        return true;
    }
    return hostMidiInTaggedSysex(port, m.data(), m.size(), tag);
}
} // namespace

bool midiFromOutsideTagged(int port, const uint8_t *bytes, size_t length, int tag,
                           const char *source, uint64_t monotonicUs, uint32_t noteId,
                           uint8_t exprKind, float exprValue)
{
    struct Note {
        Note(uint32_t id, uint8_t kind, float value)
        {
            deliveredNote.id = id;
            deliveredNote.kind = kind;
            deliveredNote.value = value;
        }
        ~Note()
        {
            deliveredNote = DeliveredNote();
        }
    } note(noteId, exprKind, exprValue);
    if (length == 0 || tag < 0 || tag > 72 || port < 0 || port >= hostMidiPorts) {
        return true;
    }
    if (midiTrace) {
        trace("in ", port, 0, bytes, length, source);
    }
    SysexAssembly &a = sysexAssembly[tag][port];
    bool ok = true;
    uint8_t runningStatus = 0;
    size_t i = 0;
    while (i < length) {
        const uint8_t b = bytes[i];
        if (a.active) {
            if (b >= 0xF8) {
                /* real time, inside a SysEx: on its own, at once */
                ok = deliverTagged(port, &b, 1, tag, monotonicUs) && ok;
                i++;
                continue;
            }
            if (b < 0x80 || b == 0xF7) {
                if (a.bytes.size() < hostMidiTaggedSysexMax) {
                    a.bytes.push_back(b);
                } else {
                    a.tooLong = true;
                }
                i++;
                if (b == 0xF7) {
                    ok = deliverSysex(a, port, tag) && ok;
                    a.active = false;
                    a.tooLong = false;
                    a.bytes.clear();
                }
                continue;
            }
            /* another status ends an unterminated SysEx: it is dropped (as the
             * USB packetizer drops it), the status taken as it is */
            hostMidiInTaggedSysex(port, nullptr, 0, tag);
            a.active = false;
            a.tooLong = false;
            a.bytes.clear();
        }
        if (b == 0xF0) {
            a.active = true;
            a.tooLong = false;
            a.bytes.clear();
            a.bytes.push_back(b);
            runningStatus = 0;
            i++;
            continue;
        }
        uint8_t status = b;
        size_t at = i + 1;
        if (b < 0x80) {
            /* running status within the event; a stray data byte otherwise */
            if (runningStatus == 0) {
                i++;
                continue;
            }
            status = runningStatus;
            at = i;
        }
        const size_t need = messageLength(status);
        if (need == 0) {
            i = at; /* F4, F5, a stray F7: nothing */
            continue;
        }
        uint8_t message[3] = { status, 0, 0 };
        size_t have = 1;
        while (have < need && at < length && bytes[at] < 0x80) {
            message[have++] = bytes[at++];
        }
        if (have == need) {
            ok = deliverTagged(port, message, need, tag, monotonicUs) && ok;
        }
        runningStatus = status < 0xF0 ? status : (status < 0xF8 ? 0 : runningStatus);
        i = at > i ? at : i + 1;
    }
    return ok;
}

bool midiExpressionInTagged(int port, int tag, const char *source, uint64_t monotonicUs,
                            uint32_t noteId, uint8_t channel, uint8_t key, uint8_t exprKind,
                            float exprValue)
{
    (void)source;
    if (tag < 0 || tag > 72 || port < 0 || port >= hostMidiPorts || noteId == 0) {
        return true;
    }
    return hostMidiInTaggedExpression(port, tag, monotonicUs, noteId, channel, key, exprKind,
                                      exprValue);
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
static std::atomic<HostExpressionSink> expressionTaps[4];

void midiAddOutputTap(HostMidiSink tap, HostExpressionSink expression)
{
    for (size_t i = 0; i < 4; i++) {
        HostMidiSink none = nullptr;
        if (outputTaps[i].compare_exchange_strong(none, tap)) {
            expressionTaps[i] = expression;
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
    if (midiAlsa && port < hostMidiHostOut1) {
        if (port >= hostMidiHostPort1) {
            alsaMidiSendUsbHost(port - hostMidiHostPort1, cable, message, length);
        } else {
            alsaMidiSend(port, message, length);
        }
    }
#endif
#ifdef HOST_WITH_JACK
    /* a note of the engine's patterns, stamped ahead: at its frame */
    const uint64_t at = hostMidiOutputTime();
    double beats = -1;
    const uint32_t gen = hostMidiOutputBeat(&beats);
    const uint64_t ahead = hostMidiOutputAhead();
    if (midiJack && port < hostMidiHostPort1) {
        if (at) {
            jackMidiSendAt(port, message, length, at, beats, gen, ahead);
        } else {
            jackMidiSend(port, message, length);
        }
    } else if (midiJack && port >= hostMidiHostOut1) {
        /* the USB HOST ports as such: the client's usbhost1, usbhost2 */
        if (at) {
            jackMidiSendAt(hostMidiPorts + port - hostMidiHostOut1, message, length, at, beats,
                           gen, ahead);
        } else {
            jackMidiSend(hostMidiPorts + port - hostMidiHostOut1, message, length);
        }
    }
#endif
    for (auto &entry : outputTaps) {
        if (HostMidiSink tap = entry.load()) {
            tap(port, cable, message, length);
        }
    }
}

/* an expression for a note (hostNoteExpression): to the outputs that take
 * it as such (the JACK clients' cycles, which encode it per output: the
 * plain encoding, the ring), and in the plain encoding (pressure as poly
 * pressure, the others dropped: docs/mpe-plan.md A4) to those that take
 * only bytes (ALSA, the control port's log) */
static uint64_t expressionPlainDropped = 0;

static void expressionSinkOf(int port, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                             float value)
{
    if (midiTrace) {
        hostLogf("midi expr %s: %s %s id %u ch %d key %d", hostMidiPortName(port),
                 hostExprName(kind) ? hostExprName(kind) : "?", hostFixed(value, 3).c_str(),
                 (unsigned)id, channel + 1, key);
    }
    uint8_t plain[3];
    bool havePlain = false;
    if (kind == HostExprPressure) {
        int v = (int)lroundf(value * 127.0f);
        plain[0] = (uint8_t)(0xA0 | (channel & 0x0F));
        plain[1] = key & 0x7F;
        plain[2] = (uint8_t)(v < 0 ? 0 : v > 127 ? 127 : v);
        havePlain = true;
    }
    bool dropped = false;
#ifdef HOST_WITH_ALSA
    if (midiAlsa && port < hostMidiHostOut1) {
        if (havePlain) {
            if (port >= hostMidiHostPort1) {
                alsaMidiSendUsbHost(port - hostMidiHostPort1, 0, plain, 3);
            } else {
                alsaMidiSend(port, plain, 3);
            }
        } else {
            dropped = true;
        }
    }
#endif
#ifdef HOST_WITH_JACK
    if (midiJack) {
        const int jackPort = port < hostMidiHostPort1   ? port
                             : port >= hostMidiHostOut1 ? hostMidiPorts + port - hostMidiHostOut1
                                                        : -1;
        if (jackPort >= 0) {
            jackMidiSendExpression(jackPort, id, channel, key, kind, value,
                                   hostMidiOutputTime(), hostMidiOutputAhead());
        }
    }
#endif
    for (size_t i = 0; i < 4; i++) {
        HostMidiSink tap = outputTaps[i].load();
        if (!tap) {
            continue;
        }
        if (HostExpressionSink expression = expressionTaps[i].load()) {
            expression(port, id, channel, key, kind, value);
        } else if (havePlain) {
            tap(port, 0, plain, 3);
        } else {
            dropped = true;
        }
    }
    if (dropped) {
        expressionPlainDropped++;
    }
}

uint64_t midiExpressionPlainDropped(void)
{
    return expressionPlainDropped;
}

/* the timed output (hostMidiTimedCheck): the standalone's JACK client, or
 * the library's (midiSetTimedTap); never with ALSA, which sends at once */
static std::atomic<bool (*)(int)> timedTap{ nullptr };
static std::atomic<uint32_t (*)(int)> periodTap{ nullptr };

static bool timedCheck(int tag)
{
    if (midiAlsa) {
        return false;
    }
    if (midiJack) {
        return true;
    }
    bool (*tap)(int) = timedTap.load();
    return tap && tap(tag);
}

static uint32_t timedPeriod(int tag)
{
    if (midiAlsa) {
        return 0;
    }
#ifdef HOST_WITH_JACK
    if (midiJack) {
        return jackMidiPeriodUs();
    }
#endif
    uint32_t (*tap)(int) = periodTap.load();
    return tap ? tap(tag) : 0;
}

static struct TimedCheck {
    TimedCheck()
    {
        hostMidiTimedCheck = timedCheck;
        hostMidiTimedPeriodUs = timedPeriod;
        hostMidiSetExpressionSink(expressionSinkOf);
    }
} timedCheckSet;

void midiSetTimedTap(bool (*available)(int tag), uint32_t (*periodUs)(int tag))
{
    timedTap = available;
    periodTap = periodUs;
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
