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

/* false without a sequencer. usbHost: comma separated patterns of other
 * clients' names: the first two clients that match (in the patterns'
 * order) are plugged into the USB host sockets; a client is a USB device,
 * its ports are its cables. Clients that come and go later are found again
 * (the sequencer's announcements). through: connect Electra CTRL both ways
 * with Midi Through:0 (for a browser that only sees Midi Through). clientName:
 * the client's name (--client-name; default "Electra Controller") */
bool alsaMidiStart(const char *usbHost, bool through, const char *clientName);
/* a complete message to a cable of the device in USB host socket slot */
void alsaMidiSendUsbHost(int slot, int cable, const uint8_t *message, size_t length);
/* a complete message out of a port (any thread) */
void alsaMidiSend(int port, const uint8_t *message, size_t length);
/* "client:port" of each port, for the log */
int alsaMidiClient(void);
