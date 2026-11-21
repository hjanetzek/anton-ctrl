/*
 * alsamidi.h - the ALSA sequencer client "Electra Controller" (PLAN.md 3.5):
 * duplex ports "Electra Port 1", "Electra Port 2", "Electra CTRL" (the USB
 * device cables) and "MIDI 1", "MIDI 2" (the DIN ports). What a port
 * receives goes to the board's port (hostMidiIn); what the firmware sends
 * goes out of it to its subscribers.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* false without a sequencer */
bool alsaMidiStart(void);
/* a complete message out of a port (any thread) */
void alsaMidiSend(int port, const uint8_t *message, size_t length);
/* "client:port" of each port, for the log */
int alsaMidiClient(void);
