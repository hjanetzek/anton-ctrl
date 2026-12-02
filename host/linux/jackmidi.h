/*
 * jackmidi.h - the JACK MIDI client (--midi jack): the Electra's ports as JACK
 * MIDI ports, and JACK transport fed into the firmware's transport
 * (--transport jack). README "Running as a zynthian engine".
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
 *
 * Timing: what comes in is handed to the firmware one JACK period after the
 * cycle it arrived in, at its frame's offset (a thread waits for each
 * event's time), so the spacing of events survives; what the firmware sends
 * goes out one period after it was sent, at the matching frame.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>

struct JackMidiOptions {
    std::string clientName = "electra";
    /* follow JACK transport (--transport jack) */
    bool transport = false;
    /* the board port (0-4) the transport's clock comes in on */
    int clockPort = 3;
    /* what midi_out carries: a board port (0-4), or -1 for 0, 1, 3, 4
     * merged */
    int mainOut = 0;
};

/* false when there is no JACK server or the name is taken (the name is
 * used exactly: the engine names its processor's client) */
bool jackMidiStart(const JackMidiOptions &options);
/* a complete message the firmware sent on a board port (0-4), firmware
 * thread */
void jackMidiSend(int port, const uint8_t *message, size_t length);
/* firmware thread, often: the transport's tempo into the firmware */
void jackMidiPoll(void);
/* the client's name, "" before the start */
std::string jackMidiClientName(void);
/* for the control port's "jack": client, rate, period, transport state,
 * position, tempo, pulses and events so far */
std::string jackMidiDescribe(void);
/* the client closed, its threads joined: it may be started again */
void jackMidiStop(void);

/* for the library's ze_stats: the client's counts so far */
struct JackMidiStats {
    bool running = false;
    bool shutDown = false;
    uint64_t xruns = 0, cycles = 0, eventsIn = 0, eventsOut = 0, droppedIn = 0,
             droppedOut = 0, pulses = 0;
    float bpm = 0;
    bool rolling = false;
};
JackMidiStats jackMidiStats(void);
