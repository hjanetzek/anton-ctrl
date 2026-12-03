/*
 * fuzz_midi.cpp - arbitrary MIDI into the sources' inputs, as their JACK
 * clients hand it over (midiFromOutsideTagged: events of any size, running
 * status, SysEx assembled across events, partial and malformed messages;
 * then the tagged rings, the firmware's MIDI interrupt, its router,
 * processMidi, the SysEx handlers and the devices' patch responses, the
 * presets' Lua callbacks).
 *
 * Two sources: tests/fuzz/presets/midi (every midi.on* callback, a device
 * with a patch response, controls of every message type) in slot 50 and
 * tests/fixtures/inputs (midi.onSysex, schedule.whenNotes) in slot 51.
 *
 * The input, event after event: a header byte, then the event's bytes.
 *   header & 3: the port (Port 1, Port 2, MIDI 1, MIDI 2)
 *   header >> 2 & 3: the tag (slot 50's, slot 51's, every source, 50's)
 *   header >> 4: the length class: 0-11 that many bytes + 1; 12-15 a
 *     length in the next two bytes (big-endian), modulo 64, 512, 4096 or
 *     70000 (a large SysEx), + 1
 * Each event is a SysEx when its first byte is F0 (the fuzzer finds that);
 * the Electra's own SysEx (F0 00 21 45) is dropped on these inputs, as in
 * the library (fuzz_sysexapi lets it through).
 */
#include "fuzz.h"
#include "zynelectra.h"

#include <vector>

namespace
{

const int slotA = 50, slotB = 51;
const int portOf[4] = { 0, 1, 3, 4 };
const int tagOf[4] = { slotA + 1, slotB + 1, 0, slotA + 1 };

void setup(void)
{
    static bool done = false;
    if (done) {
        return;
    }
    done = true;
    fuzz::loadFixture(slotA, "tests/fuzz/presets/midi.epr");
    fuzz::loadFixture(slotB, "tests/fixtures/inputs/inputs.epr");
}

} // namespace

FUZZ_TARGET(midi)(const uint8_t *data, size_t size)
{
    setup();
    size_t at = 0;
    while (at < size) {
        const uint8_t header = data[at++];
        const int port = portOf[header & 3];
        const int tag = tagOf[(header >> 2) & 3];
        const int lengthClass = header >> 4;
        size_t length;
        if (lengthClass < 12) {
            length = (size_t)lengthClass + 1;
        } else {
            const size_t limits[4] = { 64, 512, 4096, 70000 };
            if (size - at < 2) {
                break;
            }
            length = 1 + ((size_t)data[at] << 8 | data[at + 1]) % limits[lengthClass - 12];
            at += 2;
        }
        if (length > size - at) {
            length = size - at;
        }
        if (length == 0) {
            break;
        }
        fuzz::midiEvent(port, data + at, length, tag);
        at += length;
    }
    const int tags[3] = { slotA + 1, slotB + 1, 0 };
    fuzz::midiSettle(tags, 3, slotA);
    fuzz::drain();
    return 0;
}
