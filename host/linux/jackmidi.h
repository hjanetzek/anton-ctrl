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

#include "midicycle.h"

#include <stddef.h>
#include <stdint.h>
#include <string>

/* the client's options (clientName its JACK name, used exactly) and counts:
 * midicycle.h's */
typedef MidiCycleOptions JackMidiOptions;
typedef MidiCycleStats JackMidiStats;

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
                    uint64_t monotonicUs = 0, double beats = -1, uint32_t gen = 0,
                    uint64_t ahead = 0);
    /* send() stamped with the time it is to go out at (CLOCK_MONOTONIC, us,
     * up to a few tens of ms ahead; in time order, after whatever was
     * stamped before): placed at that frame, a period later as the rest;
     * with a beat and the host transport's generation (gen not 0: a
     * pattern's note on the transport, hosttransport.h) where this cycle's
     * transport reaches that beat, a note on made for a position since
     * left (a stop, a relocation) dropped */
    void sendAt(int port, const uint8_t *message, size_t length, uint64_t monotonicUs,
                double beats = -1, uint32_t gen = 0, uint64_t ahead = 0);
    bool running(void) const;
    /* the server's period (us) as the last cycle had it, 0 before one */
    uint32_t periodUs(void) const;
    /* "" before the start */
    std::string name(void) const;
    const JackMidiOptions &options(void) const;
    JackMidiStats stats(void) const;
    /* for the control port's "jack" */
    std::string describe(void) const;
    /* its cycle (API 22: expressions, encodings, the note rings) */
    MidiCycle &core(void);

    struct Impl;

private:
    Impl *impl;
};

/* the JACK name of output port 0-6 (without the client's): "Port 1 out" ...
 * "MIDI 2 out", "usbhost1", "usbhost2"; "" for none */
const char *jackMidiOutputName(int port);

/* --- the process's transport follower (midicycle.h: every backend's) --- */

inline void jackMidiPoll(void)
{
    midiCyclePoll();
}
inline void jackTransportJoin(int tag)
{
    midiCycleTransportJoin(tag);
}
typedef MidiTransportStats JackTransportStats;
inline JackTransportStats jackTransportStats(void)
{
    return midiCycleTransportStats();
}

/* --- the standalone's one client --- */

bool jackMidiStart(const JackMidiOptions &options);
/* the standalone's client: an output port's (0-6) encoding
 * (MidiCycleEncoding) and MPE zone (HostMpeOutSettings::pack; --mpe-out) */
void jackMidiSetEncoding(int port, int encoding, uint64_t mpeOut);
void jackMidiSend(int port, const uint8_t *message, size_t length);
void jackMidiSendAt(int port, const uint8_t *message, size_t length, uint64_t monotonicUs,
                    double beats = -1, uint32_t gen = 0, uint64_t ahead = 0);
/* an expression for a note (API 22: MidiCycle::sendExpression) */
void jackMidiSendExpression(int port, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                            float value, uint64_t monotonicUs = 0, uint64_t ahead = 0);
std::string jackMidiClientName(void);
std::string jackMidiDescribe(void);
void jackMidiStop(void);
JackMidiStats jackMidiStats(void);
uint32_t jackMidiPeriodUs(void);

/* --- the JACK frame time (libanton's timestamped lanes) --- */

/* times on CLOCK_MONOTONIC (us) as JACK frame times: the cycle clock the
 * process callbacks publish (each cycle: its first frame, its start and the
 * next cycle's start on CLOCK_MONOTONIC, JACK's DLL estimates
 * jack_get_cycle_times gives, moved from JACK's clock by the offset of the
 * two read then), mapped as jack_time_to_frames maps them (the frame at the
 * cycle's start plus the time since at the cycle's frames per us). False
 * when no client has run a cycle in the last second. Lock-free, no
 * allocation, no system call but clock_gettime: real-time safe (API next:
 * anton_lane_reader_try_read from a JACK process callback). */
bool jackMidiFramesAt(const uint64_t *monotonicUs, uint32_t *frames, size_t count);
/* jumps of the cycle clock: a cycle whose first frame was more than a
 * millisecond away from where the last cycle's clock put it (an xrun's
 * reset of JACK's DLL, a server restarted, freewheeling): the frames mapped
 * before it are off by the jump. Counted; any thread. */
uint64_t jackMidiFrameJumps(void);
