/*
 * alsamidi.cpp - the ALSA sequencer client (see alsamidi.h). The locking
 * and the input thread are adapted from cynthian/port
 * host/linux/alsamidi.cpp, at 11dc641: one sequencer handle, non-blocking,
 * under a mutex; a thread polls it for input.
 *
 * Input: there is no flow control between sequencer clients. What does not
 * fit into this client's input pool (2000 cells, the kernel's limit: about
 * 46 KB of 256-byte SysEx events) is refused, and at the next read the
 * kernel empties the whole queue (snd_seq_read: snd_seq_fifo_clear). So
 * the input thread only drains: it reads every pending event, copies its
 * bytes into an unbounded queue and goes back to poll(); a second thread
 * hands the bytes to the board's ports (the packetizing, the USB packets).
 * It asks for a real-time priority and goes on without one. An overrun is
 * logged into the firmware's log (logsearch finds it), once per burst,
 * with the number of events the kernel refused.
 *
 * Midi Through, connected both ways to a port (--through, or the user's
 * own aconnect, so that a browser that sees only Midi Through can talk to
 * the firmware): Midi Through sends everything back to all who read from
 * it, so what the firmware sends on that port comes straight back into
 * it, in the middle of what the browser is sending - a reply to an
 * earlier request lands inside a preset upload and corrupts it. Those
 * echoes are recognised (the same bytes, in the order they were sent,
 * from the Midi Through port) and dropped.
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
 * into the Electra One.
 */
#include "alsamidi.h"
#include "hostapi.h"
#include "hostlocale.h"
#include "midi.h"

#include <algorithm>
#include <alsa/asoundlib.h>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>

static snd_seq_t *seq = nullptr;
static std::mutex seqLock;
static int ports[hostMidiPorts];
static snd_midi_event_t *encoder = nullptr;
static snd_midi_event_t *decoder = nullptr;

static const char *const portNames[hostMidiPorts] = { "Electra Port 1", "Electra Port 2",
                                                      "Electra CTRL", "MIDI 1", "MIDI 2" };

/* --- Midi Through loops: a port connected both ways with Midi Through
 * gets its own output back (seqLock held for all of this) --- */

struct Loop {
    int client = -1;
    int port = -1;
};
static Loop loops[hostMidiPorts];
static bool rescanLoops = true;
struct Echo {
    std::vector<uint8_t> bytes;
    std::chrono::steady_clock::time_point sent;
};
static std::deque<Echo> echoes[hostMidiPorts];
static unsigned long echoesDropped = 0;

static bool isMidiThrough(int client)
{
    snd_seq_client_info_t *info;
    snd_seq_client_info_alloca(&info);
    if (snd_seq_get_any_client_info(seq, client, info) < 0) {
        return false;
    }
    return snd_seq_client_info_get_type(info) == SND_SEQ_KERNEL_CLIENT
           && strncmp(snd_seq_client_info_get_name(info), "Midi Through", 12) == 0;
}

/* the addresses subscribed to our port in one direction */
static std::vector<snd_seq_addr_t> subscribers(int port, snd_seq_query_subs_type_t type)
{
    std::vector<snd_seq_addr_t> found;
    snd_seq_query_subscribe_t *query;
    snd_seq_query_subscribe_alloca(&query);
    snd_seq_addr_t root = { (unsigned char)snd_seq_client_id(seq), (unsigned char)port };
    snd_seq_query_subscribe_set_root(query, &root);
    snd_seq_query_subscribe_set_type(query, type);
    snd_seq_query_subscribe_set_index(query, 0);
    while (snd_seq_query_port_subscribers(seq, query) >= 0) {
        found.push_back(*snd_seq_query_subscribe_get_addr(query));
        snd_seq_query_subscribe_set_index(query, snd_seq_query_subscribe_get_index(query) + 1);
    }
    return found;
}

static void scanLoops(void)
{
    for (int i = 0; i < hostMidiPorts; i++) {
        Loop loop;
        std::vector<snd_seq_addr_t> readers = subscribers(ports[i], SND_SEQ_QUERY_SUBS_READ);
        std::vector<snd_seq_addr_t> writers = subscribers(ports[i], SND_SEQ_QUERY_SUBS_WRITE);
        for (const snd_seq_addr_t &r : readers) {
            for (const snd_seq_addr_t &w : writers) {
                if (r.client == w.client && r.port == w.port && isMidiThrough(r.client)) {
                    loop.client = r.client;
                    loop.port = r.port;
                }
            }
        }
        if (loop.client != loops[i].client || loop.port != loops[i].port) {
            if (loop.client >= 0) {
                fprintf(stderr,
                        "host: %s is connected both ways with Midi Through %d:%d: its own "
                        "output comes back, and is dropped\n",
                        portNames[i], loop.client, loop.port);
            }
            echoes[i].clear();
        }
        loops[i] = loop;
    }
}

/* an event about to be sent on our port: its echo will come back */
static void expectEcho(int port, const uint8_t *bytes, size_t length)
{
    if (loops[port].client < 0) {
        return;
    }
    echoes[port].push_back({ std::vector<uint8_t>(bytes, bytes + length),
                             std::chrono::steady_clock::now() });
}

/* an event that came in on our port from its Midi Through loop: is it the
 * echo of one we sent? */
static bool isEcho(int port, const snd_seq_addr_t &source, const uint8_t *bytes, size_t length)
{
    if (loops[port].client < 0 || source.client != loops[port].client
        || source.port != loops[port].port) {
        return false;
    }
    std::deque<Echo> &queue = echoes[port];
    /* an echo the kernel could not deliver is not waited for long */
    auto now = std::chrono::steady_clock::now();
    while (!queue.empty() && now - queue.front().sent > std::chrono::seconds(2)) {
        queue.pop_front();
    }
    size_t limit = std::min<size_t>(queue.size(), 16);
    for (size_t i = 0; i < limit; i++) {
        const std::vector<uint8_t> &e = queue[i].bytes;
        if (e.size() == length && memcmp(e.data(), bytes, length) == 0) {
            queue.erase(queue.begin(), queue.begin() + i + 1);
            echoesDropped++;
            return true;
        }
    }
    return false;
}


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

/* --- input: drained by one thread, delivered by another --- */

struct Chunk {
    int port;
    int cable;
    std::vector<uint8_t> data;
};
static std::mutex queueLock;
static std::condition_variable queueReady;
static std::deque<Chunk> queue;

/* this client's input pool's refusals so far (/proc/asound/seq/clients:
 * "Alloc failures" of its input pool), or -1 */
static long inputPoolFailures(void)
{
    FILE *f = fopen("/proc/asound/seq/clients", "r");
    if (!f) {
        return -1;
    }
    char line[256];
    char header[32];
    snprintf(header, sizeof header, "Client %3d :", snd_seq_client_id(seq));
    bool ours = false, input = false;
    long failures = -1;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "Client ", 7) == 0) {
            ours = strncmp(line, header, strlen(header)) == 0;
            input = false;
        } else if (ours && strstr(line, "Input pool")) {
            input = true;
        } else if (ours && input && strstr(line, "Alloc failures")) {
            const char *colon = strchr(line, ':');
            failures = colon ? atol(colon + 1) : -1;
            break;
        }
    }
    fclose(f);
    return failures;
}

static void deliverThread(void)
{
    pthread_setname_np(pthread_self(), "anton-alsaout");
    std::deque<Chunk> batch;
    for (;;) {
        {
            std::unique_lock<std::mutex> guard(queueLock);
            queueReady.wait(guard, [] { return !queue.empty(); });
            batch.swap(queue);
        }
        for (const Chunk &c : batch) {
            if (c.port >= hostMidiHostPort1) {
                midiFromUsbHostDevice(c.port - hostMidiHostPort1, c.cable, c.data.data(),
                                      c.data.size(), "alsa");
            } else {
                midiFromOutside(c.port, c.data.data(), c.data.size(), "alsa");
            }
        }
        batch.clear();
    }
}

static void inputThread(void)
{
    pthread_setname_np(pthread_self(), "anton-alsain");
    /* first in line for the CPU when it can be had (RLIMIT_RTPRIO); the
     * default otherwise */
    sched_param priority = {};
    priority.sched_priority = 10;
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &priority) != 0) {
        priority.sched_priority = 0;
    }
    int count = snd_seq_poll_descriptors_count(seq, POLLIN);
    std::vector<pollfd> fds(count);
    snd_seq_poll_descriptors(seq, fds.data(), count, POLLIN);
    std::vector<uint8_t> bytes(65536);
    std::vector<Chunk> chunks;
    long failuresSeen = inputPoolFailures();
    bool overrun = false;
    auto lastOverrun = std::chrono::steady_clock::now();

    for (;;) {
        poll(fds.data(), count, 100);
        chunks.clear();
        {
            std::lock_guard<std::mutex> guard(seqLock);
            if (rescan) {
                rescan = false;
                scanUsbHost();
            }
            if (rescanLoops) {
                rescanLoops = false;
                scanLoops();
            }
            for (;;) {
                snd_seq_event_t *event;
                int result = snd_seq_event_input(seq, &event);
                if (result == -ENOSPC) {
                    overrun = true;
                    lastOverrun = std::chrono::steady_clock::now();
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
                        rescanLoops = true;
                        continue;
                    case SND_SEQ_EVENT_PORT_SUBSCRIBED:
                    case SND_SEQ_EVENT_PORT_UNSUBSCRIBED:
                        rescanLoops = true;
                        continue;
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
                const uint8_t *data;
                long n;
                if (event->type == SND_SEQ_EVENT_SYSEX) {
                    /* the raw bytes, a fragment of the message */
                    data = (const uint8_t *)event->data.ext.ptr;
                    n = event->data.ext.len;
                } else {
                    data = bytes.data();
                    n = snd_midi_event_decode(decoder, bytes.data(), bytes.size(), event);
                }
                if (n <= 0) {
                    continue;
                }
                if (port < hostMidiPorts && isEcho(port, event->source, data, n)) {
                    continue;
                }
                chunks.push_back({ port, cable, std::vector<uint8_t>(data, data + n) });
            }
        }
        if (!chunks.empty()) {
            std::lock_guard<std::mutex> guard(queueLock);
            for (Chunk &c : chunks) {
                queue.push_back(std::move(c));
            }
            queueReady.notify_one();
        }
        /* one report per burst: when the input has been quiet for a
         * moment after an overrun */
        if (overrun && std::chrono::steady_clock::now() - lastOverrun
                           > std::chrono::milliseconds(200)) {
            overrun = false;
            long failures = inputPoolFailures();
            char message[200];
            if (failures >= 0 && failuresSeen >= 0) {
                snprintf(message, sizeof message,
                         "host: ALSA input overrun: the kernel refused %ld events and emptied "
                         "the input queue - MIDI was lost (the sender does not pace)",
                         failures - failuresSeen);
            } else {
                snprintf(message, sizeof message,
                         "host: ALSA input overrun: the kernel emptied the input queue - MIDI "
                         "was lost (the sender does not pace)");
            }
            failuresSeen = failures;
            hostLogHost(message);
        }
    }
}

bool alsaMidiStart(const char *usbHost, bool through, const char *clientName)
{
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0) {
        fprintf(stderr, "host: no ALSA sequencer\n");
        seq = nullptr;
        return false;
    }
    snd_seq_set_client_name(seq, clientName);
    /* events are copied into the receiver's input pool in cells of 28
     * bytes: the pool is the largest the kernel allows (2000 cells; 46 KB
     * of 256-byte SysEx events), the read buffer takes all of it */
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
    fprintf(stderr, "host: ALSA sequencer client %d \"%s\": ports 0-4 %s, %s, "
                    "%s, %s, %s\n",
            snd_seq_client_id(seq), clientName, portNames[0], portNames[1], portNames[2], portNames[3],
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
    hostThread(deliverThread).detach();
    hostThread(inputThread).detach();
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
            expectEcho(port, message + offset, n);
            output(event, port);
        }
        return;
    }
    snd_midi_event_reset_encode(encoder);
    size_t from = 0;
    for (size_t i = 0; i < length; i++) {
        snd_seq_event_t event;
        snd_seq_ev_clear(&event);
        if (snd_midi_event_encode_byte(encoder, message[i], &event) == 1) {
            expectEcho(port, message + from, i + 1 - from);
            from = i + 1;
            output(event, port);
        }
    }
}
