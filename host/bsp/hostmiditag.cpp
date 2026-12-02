/*
 * hostmiditag.cpp - MIDI in meant for one preset context (hostapi.h
 * hostMidiInTagged; the zynelectra library's JACK clients, one per source:
 * docs/zynthian-inprocess-plan.md L2).
 *
 * A source's client hands its input here with the source's slot as the tag;
 * the firmware's MIDI interrupt (readMidi, TaskReadMidi.cpp, ELECTRA_HOST)
 * takes the messages into its incoming queue as the board's ports would
 * have delivered them, routed as they are (the router's thru, sent for the
 * tagged context), each carrying its tag (MidiMessageTransport::tag);
 * processMidi() lets it reach only that context (MidiOwner.h). Tag 0
 * reaches every one (the shared transport's Start, Stop, Continue, Song
 * Position); hostMidiTagTransport (0xFF, MidiOwner.h midiTagTransport)
 * every one but those waiting for their join (the shared transport's
 * clock).
 *
 * Only channel and system messages: SysEx goes the board's own way (the
 * bytes into the port), untagged.
 *
 * Producers: any thread (the clients' delivery threads); a lock around a
 * fixed ring, held to copy a record in or out.
 */
#include "hostapi.h"
#include "MidiOwner.h"
#include "MidiMessageTransport.h"
#include "MidiInputCallback.h"
#include "TaskReadMidi.h"

#define CIRCULAR_BUFFER_INT_SAFE
#include "CircularBuffer.h"

#include <mutex>

extern CircularBuffer<MidiMessageTransport, 100> incomingQueueL2;
bool runRouteMessageCallback(MidiInput &midiInput, MidiMessage &midiMessage);

namespace
{

struct Tagged {
    uint8_t port;
    uint8_t tag;
    uint8_t length;
    uint8_t bytes[3];
};

const size_t ringSize = 1024;
std::mutex lock;
Tagged ring[ringSize];
size_t head = 0;
size_t count = 0;
uint64_t taken = 0;
uint64_t dropped = 0;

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
    return (true);
}

} // namespace

bool hostMidiInTagged(int port, const uint8_t *bytes, size_t length, int tag)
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
    std::lock_guard<std::mutex> guard(lock);
    if (count == ringSize) {
        dropped++;
        return (false);
    }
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

/* the firmware's MIDI interrupt (readMidi): as many as its queue has room
 * for, a tick's worth at most */
void hostReadTaggedMidi(void)
{
    const size_t room = 100 - incomingQueueL2.size();
    const size_t budget = 24;
    size_t want = room > 20 ? room - 20 : 0;
    if (want > budget) {
        want = budget;
    }
    if (want == 0) {
        return;
    }
    Tagged batch[budget];
    size_t n = 0;
    {
        std::lock_guard<std::mutex> guard(lock);
        while (n < want && count > 0) {
            batch[n++] = ring[head];
            head = (head + 1) % ringSize;
            count--;
        }
        taken += n;
    }
    for (size_t i = 0; i < n; i++) {
        MidiMessageTransport message;
        if (!toTransport(batch[i], message)) {
            continue;
        }
        MidiInput midiInput(message.getInterfaceType(), message.getPort());
        /* the router's thru is sent for the context it was meant for */
        MidiOwnerScope owner(batch[i].tag == midiTagTransport ? 0 : batch[i].tag);
        if (!runRouteMessageCallback(midiInput, message)) {
            continue;
        }
        incomingQueueL2.push(message);
    }
}
