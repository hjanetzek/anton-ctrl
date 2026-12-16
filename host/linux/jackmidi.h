/*
 * jackmidi.h - JACK MIDI clients (--midi jack; libanton's
 * sources): the unit's ports as JACK MIDI ports, and JACK transport fed
 * into the firmware's transport (--transport jack). README "Running as a
 * zynthian engine", "The library".
 *
 * A JackMidiClient is one JACK client. The standalone has one (the
 * jackMidi* functions below); the library one per source, each with the
 * source's tag (its slot 1-72): what comes in on its ports reaches only
 * that source's preset context (hostMidiInTagged), and the library sends it
 * only what that context sent.
 *
 * Ports, in this order (zynthian's autoconnect takes a client's first MIDI
 * output and first MIDI input):
 *   midi_out    output: what the firmware sends on Port 1 (USB device cable
 *               1, where the presets send by default), or another port
 *               (--jack-out), or Port 1, Port 2, MIDI 1 and MIDI 2 merged
 *               (--jack-out merge: a preset that sends to "port 1" of every
 *               interface is heard twice)
 *   Port 1 in   input:  USB device cable 1
 *   Port 1 out  output: USB device cable 1
 *   Port 2 in, Port 2 out, CTRL in, CTRL out, MIDI 1 in, MIDI 1 out,
 *   MIDI 2 in, MIDI 2 out
 *   usbhost1, usbhost2  outputs: what the firmware sends to the USB HOST
 *               interface's PORT_1, PORT_2 (hostMidiHostOut1), plugged in or
 *               not (API 10, after M3's ports so their order stays)
 * M3's five outputs get the aliases CLIENT:usbdev1, usbdev2, ctrl, midi1,
 * midi2 (the port map's ids, docs/port-map-plan.md) where the server keeps
 * aliases (jackd2; pipewire-jack 1.6 keeps none).
 *
 * Timing: what comes in is handed to the firmware one JACK period after the
 * cycle it arrived in, at its frame's offset (a thread per client waits for
 * each event's time), so the spacing of events survives; what the firmware
 * sends goes out one period after it was sent, at the matching frame. The
 * modulation engine's pattern notes on the JACK transport (S2) are made
 * ahead of their cycle and go out where the cycle's transport reaches
 * their beat (hosttransport.h): on the transport's grid, no period later.
 *
 * The transport: one follower for the process (jackTransport* below), run
 * in the process callback of one of the clients that follow the transport
 * (handed to another when that one stops); its Start, Stop, Continue, Song
 * Position and clock reach every context (tag 0), a join's only the one
 * that joins. The position each cycle is the process's one
 * (host/bsp/hosttransport.h: computed once a cycle by the first client in
 * it, every client placing its pattern notes by it).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>

struct JackMidiOptions {
    std::string clientName = "anton";
    /* follow JACK transport (--transport jack): this client may run the
     * process's transport follower */
    bool transport = false;
    /* the board port (0-4) the transport's clock comes in on */
    int clockPort = 3;
    /* what midi_out carries: a board port (0-4), or -1 for 0, 1, 3, 4
     * merged */
    int mainOut = 0;
    /* the library: input as tagged messages (hostMidiInTagged), reaching
     * only the context of tag (a slot 1-72); the transport's with its own
     * tags. false: into the board's ports for every context (the
     * standalone) */
    bool tagged = false;
    int tag = 0;
    /* read CTRL in (the SysEx API); the library does not: its calls act on
     * the runtime, and the API would act on all of it */
    bool ctrlIn = true;
};

/* a client's counts so far (anton_stats) */
struct JackMidiStats {
    bool running = false;
    bool shutDown = false;
    uint64_t xruns = 0, cycles = 0, eventsIn = 0, eventsOut = 0, droppedIn = 0,
             droppedOut = 0, pulses = 0;
    float bpm = 0;
    bool rolling = false;
};

class JackMidiClient
{
public:
    JackMidiClient();
    ~JackMidiClient();
    JackMidiClient(const JackMidiClient &) = delete;
    JackMidiClient &operator=(const JackMidiClient &) = delete;

    /* false when there is no JACK server or the name is taken (the name
     * is used exactly: the engine names its processor's client) */
    bool start(const JackMidiOptions &options);
    /* the client closed, its thread joined; it may be started again */
    void stop(void);
    /* a complete message the firmware sent on a board port (0-4) or a
     * USB HOST port (5, 6), firmware thread: to that port's output and, as
     * jack_out says, to midi_out */
    void send(int port, const uint8_t *message, size_t length);
    /* the same as the library's port map says: to the port's own output
     * (own), to midi_out (chain), both or neither */
    void sendRouted(int port, const uint8_t *message, size_t length, bool own, bool chain,
                    uint64_t monotonicUs = 0, double beats = -1, uint32_t gen = 0);
    /* send() stamped with the time it is to go out at (CLOCK_MONOTONIC, us,
     * up to a few tens of ms ahead; in time order, after whatever was
     * stamped before): placed at that frame, a period later as the rest;
     * with a beat and the host transport's generation (gen not 0: a
     * pattern's note on the transport, hosttransport.h) where this cycle's
     * transport reaches that beat, a note on made for a position since
     * left (a stop, a relocation) dropped */
    void sendAt(int port, const uint8_t *message, size_t length, uint64_t monotonicUs,
                double beats = -1, uint32_t gen = 0);
    bool running(void) const;
    /* the server's period (us) as the last cycle had it, 0 before one */
    uint32_t periodUs(void) const;
    /* "" before the start */
    std::string name(void) const;
    const JackMidiOptions &options(void) const;
    JackMidiStats stats(void) const;
    /* for the control port's "jack" */
    std::string describe(void) const;

    struct Impl;

private:
    Impl *impl;
};

/* the JACK name of output port 0-6 (without the client's): "Port 1 out" ...
 * "MIDI 2 out", "usbhost1", "usbhost2"; "" for none */
const char *jackMidiOutputName(int port);

/* --- the process's transport follower --- */

/* firmware thread, often: the transport's tempo into the firmware, a
 * client shut down by the server told */
void jackMidiPoll(void);
/* a context (tag: its slot 1-72) has run its onReady: while the transport
 * rolls, it gets Song Position and Continue just before the downbeat clock
 * of the next bar, and no other context does (the shared clock reaches it
 * from then on: hostMidiInWaitForTransport); nothing while it is stopped.
 * Any thread. */
void jackTransportJoin(int tag);
struct JackTransportStats {
    bool following = false;  /* a client runs the follower */
    std::string client;      /* which */
    bool rolling = false;
    float bpm = 0;           /* 0: no BBT */
    double quarter = 0;      /* the position in quarter notes */
    uint64_t pulses = 0, starts = 0, stops = 0, continues = 0, relocations = 0, joins = 0;
    /* cycles whose position came from the frames because the timebase
     * master's BBT did not move (a stalled tick), and stalls begun */
    uint64_t interpolatedCycles = 0, stalls = 0;
};
JackTransportStats jackTransportStats(void);

/* --- the standalone's one client --- */

bool jackMidiStart(const JackMidiOptions &options);
void jackMidiSend(int port, const uint8_t *message, size_t length);
void jackMidiSendAt(int port, const uint8_t *message, size_t length, uint64_t monotonicUs,
                    double beats = -1, uint32_t gen = 0);
std::string jackMidiClientName(void);
std::string jackMidiDescribe(void);
void jackMidiStop(void);
JackMidiStats jackMidiStats(void);
uint32_t jackMidiPeriodUs(void);

/* --- the JACK frame time (libanton's timestamped lanes) --- */

/* times on CLOCK_MONOTONIC (us) as JACK frame times (jack_time_to_frames
 * of a running client of the process's, the times moved onto JACK's clock
 * by the offset between the two now): false when no client runs. Any
 * thread but a JACK process thread (it takes the clients' list's lock). */
bool jackMidiFramesAt(const uint64_t *monotonicUs, uint32_t *frames, size_t count);
