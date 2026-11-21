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
 *
 * The USB host sockets (--usb-host): other clients whose names match are
 * the devices. A device's readable ports are its cables in (subscribed to
 * the hidden port "USB host"), its writable ports its cables out (the
 * hidden port is connected to them, which opens a kernel client's device,
 * and each message is sent to its port directly). The model of
 * cynthian/port host/linux/alsamidi.cpp and host/core/hostmidi.cpp, at
 * 11dc641, from the other side: here the clients are the devices plugged
 * into the Electra.
 */
#include "alsamidi.h"
#include "hostapi.h"
#include "midi.h"

#include <algorithm>
#include <alsa/asoundlib.h>
#include <string>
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

/* --- the USB host sockets --- */

static int hostPort = -1;
static std::vector<std::string> hostPatterns;
static bool rescan = false;

struct HostDevice {
    bool attached = false;
    int client = -1;
    std::string name;
    std::vector<int> inPorts;  /* its readable ports: what it sends, by cable */
    std::vector<int> outPorts; /* its writable ports: cables to it */
};
static HostDevice hostDevices[2];

/* the socket of the device a client is, or -1 */
static int hostSlotOf(int client)
{
    for (int i = 0; i < 2; i++) {
        if (hostDevices[i].attached && hostDevices[i].client == client) {
            return i;
        }
    }
    return -1;
}

/* attach matching clients, detach the ones that went away (seqLock held) */
static void scanUsbHost(void)
{
    if (hostPatterns.empty()) {
        return;
    }
    std::vector<int> present;
    snd_seq_client_info_t *clientInfo;
    snd_seq_port_info_t *portInfo;
    snd_seq_client_info_alloca(&clientInfo);
    snd_seq_port_info_alloca(&portInfo);

    /* in the patterns' order: the first pattern's client gets the first
     * free socket */
    for (const std::string &pattern : hostPatterns) {
        snd_seq_client_info_set_client(clientInfo, -1);
        while (snd_seq_query_next_client(seq, clientInfo) >= 0) {
            int client = snd_seq_client_info_get_client(clientInfo);
            const char *name = snd_seq_client_info_get_name(clientInfo);
            if (client == snd_seq_client_id(seq) || client == SND_SEQ_CLIENT_SYSTEM
                || pattern.empty() || !strstr(name, pattern.c_str())) {
                continue;
            }
            present.push_back(client);
            if (hostSlotOf(client) >= 0) {
                continue;
            }
            int slot = !hostDevices[0].attached ? 0 : !hostDevices[1].attached ? 1 : -1;
            if (slot < 0) {
                continue;
            }
            HostDevice &d = hostDevices[slot];
            d.inPorts.clear();
            d.outPorts.clear();
            snd_seq_port_info_set_client(portInfo, client);
            snd_seq_port_info_set_port(portInfo, -1);
            while (snd_seq_query_next_port(seq, portInfo) >= 0) {
                unsigned caps = snd_seq_port_info_get_capability(portInfo);
                if (caps & SND_SEQ_PORT_CAP_NO_EXPORT) {
                    continue;
                }
                int port = snd_seq_port_info_get_port(portInfo);
                if ((caps & (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ))
                    == (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)) {
                    d.inPorts.push_back(port);
                }
                if ((caps & (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE))
                    == (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE)) {
                    d.outPorts.push_back(port);
                }
            }
            if (d.inPorts.empty() && d.outPorts.empty()) {
                continue;
            }
            for (int port : d.inPorts) {
                snd_seq_connect_from(seq, hostPort, client, port);
            }
            for (int port : d.outPorts) {
                snd_seq_connect_to(seq, hostPort, client, port);
            }
            d.attached = true;
            d.client = client;
            d.name = name;
            /* the client's name is the product; no USB ids behind ALSA */
            hostUsbHostAttach(slot, "ALSA", name, std::to_string(client).c_str(), 0, 0);
            fprintf(stderr, "host: USB host socket %d: ALSA client %d \"%s\" (%zu in, %zu out)\n",
                    slot + 1, client, name, d.inPorts.size(), d.outPorts.size());
        }
    }
    for (int slot = 0; slot < 2; slot++) {
        HostDevice &d = hostDevices[slot];
        if (d.attached
            && std::find(present.begin(), present.end(), d.client) == present.end()) {
            d.attached = false;
            hostUsbHostDetach(slot);
            fprintf(stderr, "host: USB host socket %d: ALSA client %d \"%s\" gone\n", slot + 1,
                    d.client, d.name.c_str());
        }
    }
}

void alsaMidiSendUsbHost(int slot, int cable, const uint8_t *message, size_t length)
{
    if (!seq || slot < 0 || slot > 1 || length == 0) {
        return;
    }
    std::lock_guard<std::mutex> guard(seqLock);
    HostDevice &d = hostDevices[slot];
    if (!d.attached || cable < 0 || cable >= (int)d.outPorts.size()) {
        return;
    }
    auto send = [&](snd_seq_event_t &event) {
        snd_seq_ev_set_source(&event, hostPort);
        snd_seq_ev_set_dest(&event, d.client, d.outPorts[cable]);
        snd_seq_ev_set_direct(&event);
        snd_seq_event_output_direct(seq, &event);
    };
    if (message[0] == 0xF0) {
        for (size_t offset = 0; offset < length; offset += 256) {
            size_t n = length - offset < 256 ? length - offset : 256;
            snd_seq_event_t event;
            snd_seq_ev_clear(&event);
            snd_seq_ev_set_sysex(&event, n, (void *)(message + offset));
            send(event);
        }
        return;
    }
    snd_midi_event_reset_encode(encoder);
    for (size_t i = 0; i < length; i++) {
        snd_seq_event_t event;
        snd_seq_ev_clear(&event);
        if (snd_midi_event_encode_byte(encoder, message[i], &event) == 1) {
            send(event);
        }
    }
}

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
        int cable;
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
            if (rescan) {
                rescan = false;
                scanUsbHost();
            }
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
                switch (event->type) {
                    case SND_SEQ_EVENT_CLIENT_START:
                    case SND_SEQ_EVENT_CLIENT_EXIT:
                    case SND_SEQ_EVENT_PORT_START:
                    case SND_SEQ_EVENT_PORT_EXIT:
                        rescan = true;
                        continue;
                    case SND_SEQ_EVENT_PORT_SUBSCRIBED:
                    case SND_SEQ_EVENT_PORT_UNSUBSCRIBED:
                    case SND_SEQ_EVENT_CLIENT_CHANGE:
                    case SND_SEQ_EVENT_PORT_CHANGE:
                        continue;
                    default:
                        break;
                }
                int port;
                int cable = 0;
                if (event->dest.port == hostPort) {
                    /* from a device in a USB host socket: its port is the cable */
                    int slot = hostSlotOf(event->source.client);
                    if (slot < 0) {
                        continue;
                    }
                    const std::vector<int> &in = hostDevices[slot].inPorts;
                    auto it = std::find(in.begin(), in.end(), (int)event->source.port);
                    if (it == in.end()) {
                        continue;
                    }
                    port = hostMidiHostPort1 + slot;
                    cable = (int)(it - in.begin());
                } else {
                    port = portIndex(event->dest.port);
                }
                if (port < 0) {
                    continue;
                }
                long n;
                if (event->type == SND_SEQ_EVENT_SYSEX) {
                    /* the raw bytes, a fragment of the message */
                    n = event->data.ext.len;
                    chunks.push_back({ port, cable,
                                       std::vector<uint8_t>((uint8_t *)event->data.ext.ptr,
                                                            (uint8_t *)event->data.ext.ptr + n) });
                } else {
                    n = snd_midi_event_decode(decoder, bytes.data(), bytes.size(), event);
                    if (n > 0) {
                        chunks.push_back(
                            { port, cable, std::vector<uint8_t>(bytes.begin(), bytes.begin() + n) });
                    }
                }
            }
        }
        for (const Chunk &c : chunks) {
            if (c.port >= hostMidiHostPort1) {
                midiFromUsbHostDevice(c.port - hostMidiHostPort1, c.cable, c.data.data(),
                                      c.data.size(), "alsa");
            } else {
                midiFromOutside(c.port, c.data.data(), c.data.size(), "alsa");
            }
        }
    }
}

bool alsaMidiStart(const char *usbHost, bool through)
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
    /* the USB host sockets' side, not for others to connect to */
    hostPort = snd_seq_create_simple_port(
        seq, "USB host",
        SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_NO_EXPORT,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    snd_seq_connect_from(seq, hostPort, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);
    if (usbHost) {
        std::string patterns = usbHost;
        size_t start = 0;
        while (start <= patterns.size()) {
            size_t end = patterns.find(',', start);
            if (end == std::string::npos) {
                end = patterns.size();
            }
            if (end > start) {
                hostPatterns.push_back(patterns.substr(start, end - start));
            }
            start = end + 1;
        }
    }
    snd_midi_event_new(4096, &encoder);
    snd_midi_event_new(4096, &decoder);
    snd_midi_event_no_status(decoder, 1);
    snd_midi_event_no_status(encoder, 1);
    fprintf(stderr, "host: ALSA sequencer client %d \"Electra Controller\": ports 0-4 %s, %s, "
                    "%s, %s, %s\n",
            snd_seq_client_id(seq), portNames[0], portNames[1], portNames[2], portNames[3],
            portNames[4]);
    if (through) {
        snd_seq_addr_t addr;
        if (snd_seq_parse_address(seq, &addr, "Midi Through:0") >= 0) {
            snd_seq_connect_to(seq, ports[2], addr.client, addr.port);
            snd_seq_connect_from(seq, ports[2], addr.client, addr.port);
            fprintf(stderr, "host: Electra CTRL connected both ways with Midi Through:0 "
                            "(%d:%d)\n", addr.client, addr.port);
        } else {
            fprintf(stderr, "host: --through: no Midi Through port\n");
        }
    }
    {
        std::lock_guard<std::mutex> guard(seqLock);
        scanUsbHost();
    }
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
