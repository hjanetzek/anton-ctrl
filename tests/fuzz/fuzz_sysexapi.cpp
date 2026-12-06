/*
 * fuzz_sysexapi.cpp - the firmware's SysEx dispatcher: Electra SysEx (F0 00
 * 21 45 ...) into a source's Port 1/2 input, let through to the firmware's
 * SysEx API as the test switch ANTON_TEST_SYSEX_THROUGH does (the
 * library drops it on these inputs; on the unit it is the editor's
 * channel): the SysEx handlers, the queue, processElectraSysex, the
 * application's SysexApi (uploads, requests, removals, Lua execution, the
 * surface calls, runtime updates), with a preset loaded
 * (tests/fixtures/surface/surface-view, slot 60) and on screen.
 *
 * The input, message after message: a byte (bit 7: Port 2, else Port 1;
 * bits 0-6: n; 7F: n in the next two bytes, big-endian), then n bytes: the message F0 00 21 45 BYTES F7 (the bytes
 * masked to 7 bits). The reboot and update-mode system calls (7F 78, 7F
 * 7F, also after a transaction id) are left out: the runtime would end
 * (ANTON_EDEAD, by design; the library does not let them in).
 */
#include "fuzz.h"
#include "anton.h"

#include "midi.h"

#include <vector>

namespace
{

const int slot = 60;

void setup(void)
{
    static bool done = false;
    if (done) {
        return;
    }
    done = true;
    /* after anton_create, which sets it from the environment */
    fuzz::runtime();
    midiTaggedSysexThrough = true;
    fuzz::loadFixture(slot, "tests/fixtures/surface/surface-view.epr");
    fuzz::check(anton_source_foreground(fuzz::runtime(), slot, fuzz::timeoutMs),
                "anton_source_foreground");
}

} // namespace

FUZZ_TARGET(sysexapi)(const uint8_t *data, size_t size)
{
    setup();
    size_t at = 0;
    std::vector<uint8_t> message;
    while (at < size) {
        const int port = data[at] >> 7;
        size_t length = data[at++] & 0x7F;
        if (length == 0x7F && size - at >= 2) {
            length = (size_t)data[at] << 8 | data[at + 1];
            at += 2;
        }
        if (length > size - at) {
            length = size - at;
        }
        message.assign({ 0xF0, 0x00, 0x21, 0x45 });
        for (size_t i = 0; i < length; i++) {
            message.push_back(data[at + i] & 0x7F);
        }
        message.push_back(0xF7);
        at += length;
        /* the system calls that end the runtime (the command after a
         * transaction id, 00 and two bytes, when there is one) */
        const size_t command = message.size() > 4 && message[4] == 0x00 ? 7 : 4;
        if (message.size() >= command + 3 && message[command] == 0x7F
            && (message[command + 1] == 0x78 || message[command + 1] == 0x7F)) {
            continue;
        }
        fuzz::midiEvent(port, message.data(), message.size(), slot + 1);
    }
    const int tags[1] = { slot + 1 };
    fuzz::midiSettle(tags, 1, slot);
    fuzz::drain();
    return 0;
}
