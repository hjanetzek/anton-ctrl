/*
 * hostmiditag.cpp - MIDI in meant for one preset context (hostapi.h
 * hostMidiInTagged; libanton's JACK clients, one per source:
 * docs/zynthian-inprocess-plan.md L2).
 *
 * A source's client hands its input here with the source's slot as the tag;
 * the firmware's MIDI interrupt (readMidi, TaskReadMidi.cpp, ANTON_HOST)
 * takes the messages into its incoming queue as the board's ports would
 * have delivered them, routed as they are (the router's thru, sent for the
 * tagged context), each carrying its tag (MidiMessageTransport::tag);
 * processMidi() lets it reach only that context (MidiOwner.h). Tag 0
 * reaches every one (the shared transport's Start, Stop, Continue, Song
 * Position); hostMidiTagTransport (0xFF, MidiOwner.h midiTagTransport)
 * every one but those waiting for their join (the shared transport's
 * clock).
 *
 * SysEx too (hostMidiInTaggedSysex): a whole message, F0 to F7, assembled
 * by the caller from however many pieces it came in, into a byte ring, with
 * a marker in the record ring where it came, so the order between a
 * source's SysEx and its other messages holds. The interrupt hands it to
 * the firmware's SysEx handlers for that port (SysexCallbacks.cpp:
 * handleMidiUsbDevSysEx, handleMidiIoSysExPort0/1), in the USB driver's
 * pieces of 128 bytes, all at once (no other message on the port can come
 * between two of them), with the message's context as the target
 * (MidiInTargetScope: midi.onSysex, onMessage, the devices' response
 * matching each hear it only in that context) and the owner of what is
 * sent in answer (MidiOwnerScope: the router's SysEx thru goes out of the
 * source's client). Not while the display is busy (System::displayBusy:
 * the handlers would keep it aside, without its tag): it waits for the
 * next interrupt, and the messages behind it with it.
 *
 * A note's expression without a message (N3, API 28: a note ring's UMP
 * record; hostMidiInTaggedExpression): a record of its own in the same
 * ring, so it keeps its place among the source's messages; the interrupt
 * passes it on where its note went (the thru: hostNoteExpressionTo, unless
 * the context turned the thru off) and queues it as a message of no type
 * (MidiMessage::InvalidType, the note's channel and key) carrying the
 * id and the expression, which processMidi hands to midi.onNoteExpression
 * only (midiNoteExpressionIn).
 *
 * Producers: any thread (the clients' delivery threads); a lock around
 * fixed rings, held to copy a record in or out.
 */
#include "hostapi.h"
#include "MidiOwner.h"
#include "MidiMessageTransport.h"
#include "MidiInputCallback.h"
#include "TaskReadMidi.h"
#include "System.h"
#include "luaContext.h"

#define CIRCULAR_BUFFER_INT_SAFE
#include "CircularBuffer.h"

#include <algorithm>
#include <mutex>
#include <string.h>

extern CircularBuffer<MidiMessageTransport, 100> incomingQueueL2;
bool runRouteMessageCallback(MidiInput &midiInput, MidiMessage &midiMessage);
/* SysexCallbacks.cpp (MidiUsbDev.h, MidiIo.h) */
void handleMidiUsbDevSysEx(uint8_t cable, const uint8_t *sysExData, uint16_t sysExSize,
                           bool complete);
void handleMidiIoSysExPort0(const uint8_t *sysExData, uint16_t sysExSize, bool complete);
void handleMidiIoSysExPort1(const uint8_t *sysExData, uint16_t sysExSize, bool complete);

namespace
{

/* length 0: the next message of the SysEx ring */
struct Tagged {
    uint8_t port;
    uint8_t tag;
    uint8_t length;
    uint8_t bytes[3];
    /* micros() when it arrived (hostMidiInTaggedAt), if timed */
    bool timed;
    uint32_t micros;
    /* its note's id and expression (hostMidiInTaggedNote), 0 none */
    uint32_t noteId;
    uint8_t exprKind;
    float exprValue;
    /* (N3) an expression without a message: bytes[0] its note's channel,
     * bytes[1] its key */
    bool exprOnly;
};

const size_t ringSize = 1024;
std::mutex lock;
Tagged ring[ringSize];
size_t head = 0;
size_t count = 0;
uint64_t taken = 0;
uint64_t dropped = 0;

/* the SysEx messages: each a uint32_t length and its bytes, wrapping */
const size_t sysexRingSize = 1 << 20;
uint8_t sysexRing[sysexRingSize];
size_t sysexHead = 0;
size_t sysexUsed = 0;
uint64_t sysexTaken = 0;
uint64_t sysexDropped = 0;
/* the interrupt's copy of the message it hands over (firmware thread) */
uint8_t sysexMessage[hostMidiTaggedSysexMax];
/* what one interrupt hands over at most (a longer message goes whole) */
const size_t sysexBudget = 4096;
/* the USB MIDI driver's piece (bsp/usb/usb_midi.h USB_MIDI_SYSEX_MAX) */
const size_t sysexPiece = 128;

void sysexCopyIn(size_t at, const uint8_t *from, size_t length)
{
    at %= sysexRingSize;
    const size_t first = std::min(length, sysexRingSize - at);
    memcpy(sysexRing + at, from, first);
    memcpy(sysexRing, from + first, length - first);
}

void sysexCopyOut(size_t at, uint8_t *to, size_t length)
{
    at %= sysexRingSize;
    const size_t first = std::min(length, sysexRingSize - at);
    memcpy(to, sysexRing + at, first);
    memcpy(to + first, sysexRing, length - first);
}

/* a whole message to the firmware's SysEx handlers of its port, in the USB
 * driver's pieces, meant for its context alone */
void deliverSysex(uint8_t port, uint8_t tag, const uint8_t *bytes, size_t length)
{
    MidiInTargetScope target(tag);
    MidiOwnerScope owner(tag);
    for (size_t at = 0; at < length; at += sysexPiece) {
        const size_t piece = std::min(sysexPiece, length - at);
        const bool complete = at + piece >= length;
        if (port <= 1) {
            handleMidiUsbDevSysEx(port, bytes + at, (uint16_t)piece, complete);
        } else if (port == 3) {
            handleMidiIoSysExPort0(bytes + at, (uint16_t)piece, complete);
        } else if (port == 4) {
            handleMidiIoSysExPort1(bytes + at, (uint16_t)piece, complete);
        }
    }
}

/* the firmware's reading of a message: channel 1-16, a note-on of velocity
 * 0 a note-off (the MIDI library's default) */
bool toTransport(const Tagged &in, MidiMessageTransport &out)
{
    const uint8_t status = in.bytes[0];
    MidiInterface::Type interface =
        (in.port >= 3) ? MidiInterface::Type::MidiIo : MidiInterface::Type::MidiUsbDev;
    const uint8_t port = (in.port >= 3) ? (uint8_t)(in.port - 3) : in.port;
    uint8_t channel = 0;
    uint8_t data1 = (in.length > 1) ? in.bytes[1] : 0;
    uint8_t data2 = (in.length > 2) ? in.bytes[2] : 0;
    MidiMessage::Type type;

    if (in.exprOnly) {
        out = MidiMessageTransport(interface, port, (uint8_t)((in.bytes[0] & 0x0F) + 1),
                                   MidiMessage::Type::InvalidType, (uint8_t)(in.bytes[1] & 0x7F),
                                   0);
        out.tag = in.tag;
        out.noteId = in.noteId;
        out.exprKind = in.exprKind;
        out.exprValue = in.exprValue;
        out.noteDecoded = true;
        if (in.timed) {
            out.id = in.micros;
        }
        return (true);
    }
    if (status < 0x80) {
        return (false);
    }
    if (status < 0xF0) {
        type = (MidiMessage::Type)(status & 0xF0);
        channel = (uint8_t)((status & 0x0F) + 1);
        const uint8_t need = ((type == MidiMessage::Type::ProgramChange)
                              || (type == MidiMessage::Type::AfterTouchChannel))
                                 ? 2
                                 : 3;
        if (in.length < need) {
            return (false);
        }
        if ((type == MidiMessage::Type::NoteOn) && (data2 == 0)) {
            type = MidiMessage::Type::NoteOff;
        }
    } else {
        switch (status) {
            case 0xF1:
            case 0xF2:
            case 0xF3:
            case 0xF6:
            case 0xF8:
            case 0xFA:
            case 0xFB:
            case 0xFC:
            case 0xFE:
            case 0xFF:
                type = (MidiMessage::Type)status;
                break;
            default:
                return (false);
        }
    }
    out = MidiMessageTransport(interface, port, channel, type, data1, data2);
    out.tag = in.tag;
    out.noteId = in.noteId;
    out.exprKind = in.exprKind;
    out.exprValue = in.exprValue;
    if (in.timed) {
        /* its arrival: when the host had it, not when the interrupt read it */
        out.id = in.micros;
    }
    return (true);
}

} // namespace

static bool inTagged(int port, const uint8_t *bytes, size_t length, int tag, bool timed,
                     uint64_t monotonicUs, uint32_t noteId = 0, uint8_t exprKind = 0,
                     float exprValue = 0);

bool hostMidiInTagged(int port, const uint8_t *bytes, size_t length, int tag)
{
    return inTagged(port, bytes, length, tag, false, 0);
}

bool hostMidiInTaggedAt(int port, const uint8_t *bytes, size_t length, int tag,
                        uint64_t monotonicUs)
{
    return inTagged(port, bytes, length, tag, true, monotonicUs);
}

bool hostMidiInTaggedNote(int port, const uint8_t *bytes, size_t length, int tag,
                          uint64_t monotonicUs, uint32_t noteId, uint8_t exprKind,
                          float exprValue)
{
    return inTagged(port, bytes, length, tag, monotonicUs != 0, monotonicUs, noteId, exprKind,
                    exprValue);
}

static bool inTagged(int port, const uint8_t *bytes, size_t length, int tag, bool timed,
                     uint64_t monotonicUs, uint32_t noteId, uint8_t exprKind, float exprValue)
{
    if ((port < 0) || (port >= hostMidiPorts) || !bytes || (length == 0) || (length > 3)
        || (bytes[0] == 0xF0) || (tag < 0) || ((tag > 72) && (tag != hostMidiTagTransport))) {
        return (false);
    }
    Tagged record = {};
    record.port = (uint8_t)port;
    record.tag = (uint8_t)tag;
    record.length = (uint8_t)length;
    for (size_t i = 0; i < length; i++) {
        record.bytes[i] = bytes[i];
    }
    if (timed) {
        record.timed = true;
        record.micros = (uint32_t)hostMicrosFromMonotonic(monotonicUs);
    }
    record.noteId = noteId;
    record.exprKind = exprKind;
    record.exprValue = exprValue;
    std::lock_guard<std::mutex> guard(lock);
    if (count == ringSize) {
        dropped++;
        return (false);
    }
    ring[(head + count) % ringSize] = record;
    count++;
    return (true);
}

bool hostMidiInTaggedExpression(int port, int tag, uint64_t monotonicUs, uint32_t noteId,
                                uint8_t channel, uint8_t key, uint8_t exprKind, float exprValue)
{
    if ((port < 0) || (port >= hostMidiPorts) || (tag < 0) || (tag > 72) || (noteId == 0)
        || (exprKind == 0)) {
        return (false);
    }
    Tagged record = {};
    record.port = (uint8_t)port;
    record.tag = (uint8_t)tag;
    record.length = 2; /* (not 0: a SysEx's marker) */
    record.bytes[0] = (uint8_t)(channel & 0x0F);
    record.bytes[1] = (uint8_t)(key & 0x7F);
    record.exprOnly = true;
    if (monotonicUs != 0) {
        record.timed = true;
        record.micros = (uint32_t)hostMicrosFromMonotonic(monotonicUs);
    }
    record.noteId = noteId;
    record.exprKind = exprKind;
    record.exprValue = exprValue;
    std::lock_guard<std::mutex> guard(lock);
    if (count == ringSize) {
        dropped++;
        return (false);
    }
    ring[(head + count) % ringSize] = record;
    count++;
    return (true);
}

bool hostMidiInTaggedSysex(int port, const uint8_t *bytes, size_t length, int tag)
{
    /* CTRL (2) is the SysEx API's own port, which the library does not read */
    if ((port < 0) || (port >= hostMidiPorts) || (port == 2) || !bytes || (length < 2)
        || (length > hostMidiTaggedSysexMax) || (bytes[0] != 0xF0)
        || (bytes[length - 1] != 0xF7) || (tag < 0) || (tag > 72)) {
        std::lock_guard<std::mutex> guard(lock);
        sysexDropped++;
        return (false);
    }
    Tagged record = {};
    record.port = (uint8_t)port;
    record.tag = (uint8_t)tag;
    record.length = 0;
    const uint32_t size = (uint32_t)length;
    std::lock_guard<std::mutex> guard(lock);
    if ((count == ringSize) || (sysexUsed + sizeof size + length > sysexRingSize)) {
        sysexDropped++;
        return (false);
    }
    const size_t tail = sysexHead + sysexUsed;
    sysexCopyIn(tail, (const uint8_t *)&size, sizeof size);
    sysexCopyIn(tail + sizeof size, bytes, length);
    sysexUsed += sizeof size + length;
    ring[(head + count) % ringSize] = record;
    count++;
    return (true);
}

void hostMidiInWaitForTransport(int tag)
{
    midiInSetWaiting((uint8_t)tag, true);
}

void hostMidiTaggedStats(uint64_t *takenSoFar, uint64_t *droppedSoFar)
{
    std::lock_guard<std::mutex> guard(lock);
    *takenSoFar = taken;
    *droppedSoFar = dropped;
}

size_t hostMidiTaggedPending(void)
{
    std::lock_guard<std::mutex> guard(lock);
    return count;
}

void hostMidiTaggedSysexStats(uint64_t *takenSoFar, uint64_t *droppedSoFar)
{
    std::lock_guard<std::mutex> guard(lock);
    *takenSoFar = sysexTaken;
    *droppedSoFar = sysexDropped;
}

/* the firmware's MIDI interrupt (readMidi): as many channel messages as its
 * queue has room for, a tick's worth at most, and SysEx up to sysexBudget
 * bytes (a whole message at least), in the order they came */
void hostReadTaggedMidi(void)
{
    const size_t room = 100 - incomingQueueL2.size();
    const size_t budget = 24;
    size_t want = room > 20 ? room - 20 : 0;
    if (want > budget) {
        want = budget;
    }
    const bool sysexOk = !System::displayBusy();
    size_t sysexBytes = 0;
    for (;;) {
        Tagged batch[budget];
        size_t n = 0;
        bool sysex = false;
        Tagged marker = {};
        size_t sysexLength = 0;
        {
            std::lock_guard<std::mutex> guard(lock);
            while (n < want && count > 0 && ring[head].length != 0) {
                batch[n++] = ring[head];
                head = (head + 1) % ringSize;
                count--;
            }
            taken += n;
            want -= n;
            if (n == 0 && count > 0 && ring[head].length == 0 && sysexOk
                && sysexBytes < sysexBudget) {
                /* the SysEx message next in line */
                marker = ring[head];
                head = (head + 1) % ringSize;
                count--;
                uint32_t size = 0;
                sysexCopyOut(sysexHead, (uint8_t *)&size, sizeof size);
                sysexCopyOut(sysexHead + sizeof size, sysexMessage, size);
                sysexHead = (sysexHead + sizeof size + size) % sysexRingSize;
                sysexUsed -= sizeof size + size;
                sysexTaken++;
                sysex = true;
                sysexLength = size;
            }
        }
        for (size_t i = 0; i < n; i++) {
            MidiMessageTransport message;
            if (!toTransport(batch[i], message)) {
                continue;
            }
            MidiInput midiInput(message.getInterfaceType(), message.getPort());
            /* the router's thru is sent for the context it was meant for,
             * with the message's note id (MidiRouter.h) */
            MidiOwnerScope owner(batch[i].tag == midiTagTransport ? 0 : batch[i].tag);
            if (batch[i].exprOnly) {
                /* (N3) the thru of a note's expression: where its note
                 * went (the thru's note keeps the input's id); then to
                 * the application */
                if (midiThruFor(batch[i].tag)) {
                    hostNoteExpressionTo(message.noteId, message.exprKind, message.exprValue, 0,
                                         0, 0);
                }
                incomingQueueL2.push(message);
                continue;
            }
            hostInputNoteId(message);
            {
                MidiInNoteScope note(message.noteId, message.exprKind, message.exprValue);
                if (!runRouteMessageCallback(midiInput, message)) {
                    continue;
                }
            }
            incomingQueueL2.push(message);
        }
        if (sysex) {
            deliverSysex(marker.port, marker.tag, sysexMessage, sysexLength);
            sysexBytes += sysexLength;
            continue;
        }
        if (n == 0) {
            return; /* nothing more, no room, or a SysEx that waits */
        }
    }
}
