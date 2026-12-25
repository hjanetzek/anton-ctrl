/*
 * midi.h - the host side of the MIDI ports: from the outside (ALSA, the
 * control port's virtual cables) into the board, and what the firmware
 * sends out to ALSA, the virtual cables and the trace.
 */
#pragma once

#include "hostapi.h"

#include <stddef.h>
#include <stdint.h>

/* --midi-trace: every message in and out on stderr */
extern bool midiTrace;
/* ALSA in use (--midi alsa, the default) */
extern bool midiAlsa;
/* JACK in use (--midi jack) */
extern bool midiJack;
/* --transport jack or internal: MIDI clock, Start, Stop, Continue and Song
 * Position that arrive on any input (ALSA, JACK, the control port's virtual
 * cables) are dropped; the firmware's transport hears only the JACK
 * transport's (jack) or nothing from outside (internal) */
extern bool midiDropClockIn;
/* test only: midiFromOutsideTagged lets the Electra SysEx through (the
 * library's ANTON_TEST_SYSEX_THROUGH=1, to reach the reset path) */
extern bool midiTaggedSysexThrough;

/* bytes from the outside into a port (any thread); source for the trace */
void midiFromOutside(int port, const uint8_t *bytes, size_t length, const char *source);
/* the same, meant for one preset context (tag: its slot 1-72; the
 * library's JACK clients; length any, one or more whole messages or a
 * piece of a SysEx): channel and system messages reach only it
 * (hostMidiInTagged), and so does SysEx, assembled per tag and port across
 * calls and handed over whole (hostMidiInTaggedSysex), except SysEx for the
 * the firmware itself (F0 00 21 45) on Port 1 or Port 2, which the firmware would
 * hand to its SysEx API (acting on the whole runtime: reboot, update mode,
 * uploads...): dropped, a log line a second at most; false when the tagged
 * queue is full (dropped). One thread per tag (the client's delivery
 * thread). */
bool midiFromOutsideTagged(int port, const uint8_t *bytes, size_t length, int tag,
                           const char *source, uint64_t monotonicUs = 0, uint32_t noteId = 0,
                           uint8_t exprKind = 0, float exprValue = 0);
/* (noteId, exprKind, exprValue: the id the input stage gave a note's
 * message and the expression it carries, API 22: hostnotes.h) */
/* (monotonicUs, not 0: when it arrived, CLOCK_MONOTONIC us, the JACK
 * event's frame as the delivery thread hands it over: the clock, Start,
 * Stop, Continue and Song Position carry it into the firmware, whose
 * transport takes it as theirs, hostMidiInTaggedAt) */
/* (N3, API 28) a note's expression without a message (a note ring's UMP
 * record: zynthian's per-note pitch, pressure, timbre), meant for one preset
 * context: midi.onNoteExpression for note id (channel 0-15 and key: the
 * note's), and the thru's (where the note went) unless the context turned
 * it off (hostMidiInTaggedExpression); false when the tagged queue is full */
bool midiExpressionInTagged(int port, int tag, const char *source, uint64_t monotonicUs,
                            uint32_t noteId, uint8_t channel, uint8_t key, uint8_t exprKind,
                            float exprValue);
/* the host transport's own clock, Start, Stop, Continue, Song Position into
 * a port (any thread): not dropped by midiDropClockIn */
void midiFromTransport(int port, const uint8_t *bytes, size_t length);
/* the Electra SysEx dropped by midiFromOutsideTagged so far */
uint64_t midiSysexIgnored(void);
/* bytes from a cable (0-15) of the device in USB host socket slot (0, 1) */
void midiFromUsbHostDevice(int slot, int cable, const uint8_t *bytes, size_t length,
                           const char *source);
/* the firmware's output, on the firmware thread (the idle handler) */
void midiPoll(void);
/* only the output, from a timer (main.cpp: every 250 us, so a repaint does
 * not hold it back) */
void midiPollOutput(void);
/* port number of a cable name: port1 port2 ctrl din1 din2 host1 host2, or -1 */
int midiPortByName(const char *name);
/* what the firmware sends, also to this (the control port's vmidi log, the
 * library's events): complete messages, firmware thread. Up to four. */
void midiAddOutputTap(HostMidiSink tap, HostExpressionSink expression = nullptr);
/* (expression: the notes' expressions as such, API 22; a tap without gets
 * them in the plain encoding: pressure as poly pressure, the others not) */
/* the expressions an output that takes only bytes could not take (pitch,
 * timbre in the plain encoding) */
uint64_t midiExpressionPlainDropped(void);
/* the library: whether the source with tag (1-72) takes stamped messages
 * (its JACK client; hostMidiTimedCheck), its output tap reading
 * hostMidiOutputTime() */
void midiSetTimedTap(bool (*available)(int tag), uint32_t (*periodUs)(int tag) = nullptr);
