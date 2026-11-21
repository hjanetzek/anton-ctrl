/*
 * alsamidi.cpp - the ALSA sequencer client (see alsamidi.h). The locking
 * and the input thread are adapted from cynthian/port
 * host/linux/alsamidi.cpp, at 11dc641: one sequencer handle, non-blocking,
 * under a mutex; a thread polls it for input.
 *
 * Input: each event is decoded to bytes (snd_midi_event_decode) and handed
 * to the board's port as it comes. A long SysEx arrives in several events;
 * the board makes ordered USB packets of the bytes, whatever the
 * fragmentation.
 * Output: a SysEx goes out in events of at most 256 bytes, the way the
 * kernel's rawmidi clients deliver it; other messages as one event each.
 */
#include "alsamidi.h"
#include "hostapi.h"
#include "midi.h"

#include <alsa/asoundlib.h>
#include <mutex>
#include <poll.h>
#include <stdio.h>
#include <thread>
#include <vector>

static snd_seq_t *seq = nullptr;
static std::mutex seqLock;
static int ports[hostMidiPorts];
static snd_midi_event_t *encoder = nullptr;
static snd_midi_event_t *decoder = nullptr;

static const char *const portNames[hostMidiPorts] = { "Electra Port 1", "Electra Port 2",
                                                      "Electra CTRL", "MIDI 1", "MIDI 2" };

static int portIndex(int alsaPort)
{
    for (int i = 0; i < hostMidiPorts; i++) {
        if (ports[i] == alsaPort) {
            return i;
        }
    }
    return -1;
}

static void inputThread(void)
{
    int count = snd_seq_poll_descriptors_count(seq, POLLIN);
    std::vector<pollfd> fds(count);
    snd_seq_poll_descriptors(seq, fds.data(), count, POLLIN);
    std::vector<uint8_t> bytes(65536);
    struct Chunk {
        int port;
        std::vector<uint8_t> data;
    };
    std::vector<Chunk> chunks;

    for (;;) {
        poll(fds.data(), count, 100);
        /* taken out under the lock as fast as possible: there is no flow
         * control between sequencer clients, and what does not fit into
         * this client's input pool (about 46 KB of 256-byte SysEx
         * fragments) is dropped by the kernel */
        chunks.clear();
        {
            std::lock_guard<std::mutex> guard(seqLock);
            for (;;) {
                snd_seq_event_t *event;
                int result = snd_seq_event_input(seq, &event);
                if (result == -ENOSPC) {
                    fprintf(stderr, "host: ALSA input overrun: MIDI was lost\n");
                    continue;
                }
                if (result < 0) {
                    break;
                }
                int port = portIndex(event->dest.port);
                if (port < 0) {
                    continue;
                }
                long n;
                if (event->type == SND_SEQ_EVENT_SYSEX) {
                    /* the raw bytes, a fragment of the message */
                    n = event->data.ext.len;
                    chunks.push_back({ port, std::vector<uint8_t>((uint8_t *)event->data.ext.ptr,
                                                                  (uint8_t *)event->data.ext.ptr + n) });
                } else {
                    n = snd_midi_event_decode(decoder, bytes.data(), bytes.size(), event);
                    if (n > 0) {
                        chunks.push_back({ port, std::vector<uint8_t>(bytes.begin(), bytes.begin() + n) });
                    }
                }
            }
        }
        for (const Chunk &c : chunks) {
            midiFromOutside(c.port, c.data.data(), c.data.size(), "alsa");
        }
    }
}

bool alsaMidiStart(void)
{
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0) {
        fprintf(stderr, "host: no ALSA sequencer\n");
        seq = nullptr;
        return false;
    }
    snd_seq_set_client_name(seq, "Electra Controller");
    /* a SysEx sent to a user client is one event, copied into the
     * receiver's input pool in cells of 28 bytes: the pool is the largest
     * the kernel allows (2000 cells, about 56 KB of SysEx in one event) */
    snd_seq_set_client_pool_input(seq, 2000);
    snd_seq_set_input_buffer_size(seq, 1 << 20);
    for (int i = 0; i < hostMidiPorts; i++) {
        ports[i] = snd_seq_create_simple_port(
            seq, portNames[i],
            SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ | SND_SEQ_PORT_CAP_WRITE
                | SND_SEQ_PORT_CAP_SUBS_WRITE | SND_SEQ_PORT_CAP_DUPLEX,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    }
    snd_midi_event_new(4096, &encoder);
    snd_midi_event_new(4096, &decoder);
    snd_midi_event_no_status(decoder, 1);
    snd_midi_event_no_status(encoder, 1);
    fprintf(stderr, "host: ALSA sequencer client %d \"Electra Controller\": ports 0-4 %s, %s, "
                    "%s, %s, %s\n",
            snd_seq_client_id(seq), portNames[0], portNames[1], portNames[2], portNames[3],
            portNames[4]);
    std::thread(inputThread).detach();
    return true;
}

int alsaMidiClient(void)
{
    return seq ? snd_seq_client_id(seq) : -1;
}

static void output(snd_seq_event_t &event, int port)
{
    snd_seq_ev_set_source(&event, ports[port]);
    snd_seq_ev_set_subs(&event);
    snd_seq_ev_set_direct(&event);
    snd_seq_event_output_direct(seq, &event);
}

void alsaMidiSend(int port, const uint8_t *message, size_t length)
{
    if (!seq || port < 0 || port >= hostMidiPorts || length == 0) {
        return;
    }
    std::lock_guard<std::mutex> guard(seqLock);
    if (message[0] == 0xF0) {
        for (size_t offset = 0; offset < length; offset += 256) {
            size_t n = length - offset < 256 ? length - offset : 256;
            snd_seq_event_t event;
            snd_seq_ev_clear(&event);
            snd_seq_ev_set_sysex(&event, n, (void *)(message + offset));
            output(event, port);
        }
        return;
    }
    snd_midi_event_reset_encode(encoder);
    for (size_t i = 0; i < length; i++) {
        snd_seq_event_t event;
        snd_seq_ev_clear(&event);
        if (snd_midi_event_encode_byte(encoder, message[i], &event) == 1) {
            output(event, port);
        }
    }
}
