/*
 * midi.cpp - host MIDIDevice (see host/usbhost/USBHost_t36.h).
 *
 * From firmware-mk1/lib/USBHost_t36/midi.cpp (USB EHCI Host for Teensy 3.6,
 * Copyright 2017 Paul Stoffregen, paul@pjrc.com, MIT licence: the notice
 * below). The message parser and the SysEx senders are the library's; the
 * EHCI transfers are replaced by packet rings.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <Arduino.h>
#include "USBHost_t36.h"

void USBDriver::hostSetConnected (bool on, const char *manufacturer, const char *product,
				  const char *serial, uint16_t vendorId, uint16_t productId)
{
	snprintf (strManufacturer, sizeof strManufacturer, "%s", manufacturer ? manufacturer : "");
	snprintf (strProduct, sizeof strProduct, "%s", product ? product : "");
	snprintf (strSerial, sizeof strSerial, "%s", serial ? serial : "");
	vid = vendorId;
	pid = productId;
	connected = on;
}

void MIDIDevice::init ()
{
	handleNoteOff = NULL;
	handleNoteOn = NULL;
	handleVelocityChange = NULL;
	handleControlChange = NULL;
	handleProgramChange = NULL;
	handleAfterTouch = NULL;
	handlePitchChange = NULL;
	handleSysExPartial = NULL;
	handleSysExComplete = NULL;
	handleTimeCodeQuarterFrame = NULL;
	handleSongPosition = NULL;
	handleSongSelect = NULL;
	handleTuneRequest = NULL;
	handleClock = NULL;
	handleStart = NULL;
	handleContinue = NULL;
	handleStop = NULL;
	handleActiveSensing = NULL;
	handleSystemReset = NULL;
	handleRealTimeSystem = NULL;
	rx_head = 0;
	rx_tail = 0;
	tx_head = 0;
	tx_tail = 0;
	msg_sysex_len = 0;
	sysex_out_len = 0;
}

bool MIDIDevice::hostReceive (uint32_t packet)
{
	std::lock_guard<std::mutex> guard (queueLock);
	uint32_t head = rx_head + 1;
	if (head >= RX_QUEUE_SIZE)
	{
		head = 0;
	}
	if (head == rx_tail)
	{
		return (false);		// full: dropped, as a device whose host does not poll
	}
	rx_queue[head] = packet;
	rx_head = head;
	return (true);
}

size_t MIDIDevice::hostTakeTransmitted (uint32_t *packets, size_t maxPackets, uint8_t *owners)
{
	std::lock_guard<std::mutex> guard (queueLock);
	size_t n = 0;
	while (n < maxPackets && tx_tail != tx_head)
	{
		if (++tx_tail >= TX_QUEUE_SIZE)
		{
			tx_tail = 0;
		}
		if (owners)
		{
			owners[n] = tx_owner[tx_tail];
		}
		packets[n++] = tx_queue[tx_tail];
	}
	return (n);
}

/* the preset context the bytes being written now are sent for (MidiOwner.h,
 * host/bsp/hostmidi.cpp) */
extern "C" uint8_t hostMidiOwnerTag (void);

/* nothing is sent while no device is attached, as on the unit */
void MIDIDevice::write_packed (uint32_t data)
{
	if (!connected)
	{
		return;
	}
	std::lock_guard<std::mutex> guard (queueLock);
	uint32_t head = tx_head + 1;
	if (head >= TX_QUEUE_SIZE)
	{
		head = 0;
	}
	if (head == tx_tail)
	{
		return;		// full: dropped
	}
	tx_queue[head] = data;
	tx_owner[head] = hostMidiOwnerTag ();
	tx_head = head;
}

/* A SysEx in pieces (sendSysExPartial: the router's thru hands on the USB
 * driver's 128-byte pieces) need not come in threes: the bytes left over are
 * kept for the next piece (the library's loop stepped over the end of a piece
 * that was not, reading past it - reached once a device always stands for a
 * USB HOST port, hostUsbHostPortDevice). */
void MIDIDevice::send_sysex_buffer_partial (const uint8_t *data, uint32_t length, uint8_t cable)
{
	cable = (cable & 0x0F) << 4;
	for (uint32_t i = 0; i < length; i++)
	{
		sysex_out[sysex_out_len++] = data[i];
		if (sysex_out_len == 3)
		{
			write_packed (0x04 | cable | (sysex_out[0] << 8) | (sysex_out[1] << 16)
				      | ((uint32_t)sysex_out[2] << 24));
			sysex_out_len = 0;
		}
	}
}

void MIDIDevice::send_sysex_buffer_has_term (const uint8_t *data, uint32_t length, uint8_t cable)
{
	cable = (cable & 0x0F) << 4;
	/* what an earlier piece left, then this one */
	const uint32_t kept = sysex_out_len;
	const uint32_t total = kept + length;
	auto at = [&] (uint32_t k) -> uint32_t { return k < kept ? sysex_out[k] : data[k - kept]; };
	uint32_t k = 0;
	while (total - k > 3)
	{
		write_packed (0x04 | cable | (at (k) << 8) | (at (k + 1) << 16) | (at (k + 2) << 24));
		k += 3;
	}
	if (total - k == 3)
	{
		write_packed (0x07 | cable | (at (k) << 8) | (at (k + 1) << 16) | (at (k + 2) << 24));
	}
	else if (total - k == 2)
	{
		write_packed (0x06 | cable | (at (k) << 8) | (at (k + 1) << 16));
	}
	else if (total - k == 1)
	{
		write_packed (0x05 | cable | (at (k) << 8));
	}
	sysex_out_len = 0;
}

void MIDIDevice::send_sysex_add_term_bytes (const uint8_t *data, uint32_t length, uint8_t cable)
{
	cable = (cable & 0x0F) << 4;

	if (length == 0)
	{
		write_packed (0x06 | cable | (0xF0 << 8) | (0xF7 << 16));
		return;
	}
	else if (length == 1)
	{
		write_packed (0x07 | cable | (0xF0 << 8) | (data[0] << 16) | ((uint32_t)0xF7 << 24));
		return;
	}
	else
	{
		write_packed (0x04 | cable | (0xF0 << 8) | (data[0] << 16) | ((uint32_t)data[1] << 24));
		data += 2;
		length -= 2;
	}
	while (length >= 3)
	{
		write_packed (0x04 | cable | (data[0] << 8) | (data[1] << 16) | ((uint32_t)data[2] << 24));
		data += 3;
		length -= 3;
	}
	if (length == 2)
	{
		write_packed (0x07 | cable | (data[0] << 8) | (data[1] << 16) | ((uint32_t)0xF7 << 24));
	}
	else if (length == 1)
	{
		write_packed (0x06 | cable | (data[0] << 8) | (0xF7 << 16));
	}
	else
	{
		write_packed (0x05 | cable | (0xF7 << 8));
	}
}

void MIDIDevice::readNoAction (uint8_t channel)
{
	uint32_t head, tail;

	std::lock_guard<std::mutex> guard (queueLock);
	head = rx_head;
	tail = rx_tail;
	if (head == tail)
	{
		return;
	}
	if (++tail >= RX_QUEUE_SIZE)
	{
		tail = 0;
	}
	rx_tail = tail;
}


bool MIDIDevice::read (uint8_t channel)
{
	uint32_t n, head, tail, ch, type1, type2, b1;

	{
		/* host: only the ring access under the lock; the handlers below
		 * may send, which takes it too */
		std::lock_guard<std::mutex> guard (queueLock);
		head = rx_head;
		tail = rx_tail;
		if (head == tail)
		{
			return (false);
		}
		if (++tail >= RX_QUEUE_SIZE)
		{
			tail = 0;
		}
		n = rx_queue[tail];
		rx_tail = tail;
	}

	type1 = n & 15;
	type2 = (n >> 12) & 15;
	b1 = (n >> 8) & 0xFF;
	ch = (b1 & 15) + 1;
	msg_cable = (n >> 4) & 15;
	if (type1 >= 0x08 && type1 <= 0x0E)
	{
		if (channel && channel != ch)
		{
			// ignore other channels when user wants single channel read
			return (false);
		}
		if (type1 == 0x08 && type2 == 0x08)
		{
			msg_type = 0x80;        // 0x80 = Note off
			if (handleNoteOff)
			{
				(*handleNoteOff)(ch, (n >> 16), (n >> 24));
			}
		}
		else
		if (type1 == 0x09 && type2 == 0x09)
		{
			if ((n >> 24) > 0)
			{
				msg_type = 0x90;    // 0x90 = Note on
				if (handleNoteOn)
				{
					(*handleNoteOn)(ch, (n >> 16), (n >> 24));
				}
			}
			else
			{
				msg_type = 0x80;    // 0x80 = Note off
				if (handleNoteOff)
				{
					(*handleNoteOff)(ch, (n >> 16), (n >> 24));
				}
			}
		}
		else
		if (type1 == 0x0A && type2 == 0x0A)
		{
			msg_type = 0xA0;        // 0xA0 = AfterTouchPoly
			if (handleVelocityChange)
			{
				(*handleVelocityChange)(ch, (n >> 16), (n >> 24));
			}
		}
		else
		if (type1 == 0x0B && type2 == 0x0B)
		{
			msg_type = 0xB0;        // 0xB0 = Control Change
			if (handleControlChange)
			{
				(*handleControlChange)(ch, (n >> 16), (n >> 24));
			}
		}
		else
		if (type1 == 0x0C && type2 == 0x0C)
		{
			msg_type = 0xC0;        // 0xC0 = Program Change
			if (handleProgramChange)
			{
				(*handleProgramChange)(ch, (n >> 16));
			}
		}
		else
		if (type1 == 0x0D && type2 == 0x0D)
		{
			msg_type = 0xD0;        // 0xD0 = After Touch
			if (handleAfterTouch)
			{
				(*handleAfterTouch)(ch, (n >> 16));
			}
		}
		else
		if (type1 == 0x0E && type2 == 0x0E)
		{
			msg_type = 0xE0;        // 0xE0 = Pitch Bend
			if (handlePitchChange)
			{
				int value = ((n >> 16) & 0x7F) | ((n >> 17) & 0x3F80);
				value -= 8192; // 0 to 16383 --> -8192 to +8191
				(*handlePitchChange)(ch, value);
			}
		}
		else
		{
			return (false);
		}
return_message:
		msg_channel = ch;
		msg_data1 = (n >> 16);
		msg_data2 = (n >> 24);
		return (true);
	}
	if (type1 == 0x02 || type1 == 0x03 || (type1 == 0x05 && b1 >= 0xF1 && b1 != 0xF7))
	{
		// system common or system realtime message
system_common_or_realtime:
		switch (b1)
		{
		case 0xF1: // usbMIDI.TimeCodeQuarterFrame
			if (handleTimeCodeQuarterFrame)
			{
				(*handleTimeCodeQuarterFrame)(n >> 16);
			}
			break;
		case 0xF2: // usbMIDI.SongPosition
			if (handleSongPosition)
			{
				(*handleSongPosition)(((n >> 16) & 0x7F) | ((n >> 17) & 0x3F80));
			}
			break;
		case 0xF3: // usbMIDI.SongSelect
			if (handleSongSelect)
			{
				(*handleSongSelect)(n >> 16);
			}
			break;
		case 0xF6: // usbMIDI.TuneRequest
			if (handleTuneRequest)
			{
				(*handleTuneRequest)();
			}
			break;
		case 0xF8: // usbMIDI.Clock
			if (handleClock)
			{
				(*handleClock)();
			}
			else if (handleRealTimeSystem)
			{
				(*handleRealTimeSystem)(0xF8);
			}
			break;
		case 0xFA: // usbMIDI.Start
			if (handleStart)
			{
				(*handleStart)();
			}
			else if (handleRealTimeSystem)
			{
				(*handleRealTimeSystem)(0xFA);
			}
			break;
		case 0xFB: // usbMIDI.Continue
			if (handleContinue)
			{
				(*handleContinue)();
			}
			else if (handleRealTimeSystem)
			{
				(*handleRealTimeSystem)(0xFB);
			}
			break;
		case 0xFC: // usbMIDI.Stop
			if (handleStop)
			{
				(*handleStop)();
			}
			else if (handleRealTimeSystem)
			{
				(*handleRealTimeSystem)(0xFC);
			}
			break;
		case 0xFE: // usbMIDI.ActiveSensing
			if (handleActiveSensing)
			{
				(*handleActiveSensing)();
			}
			else if (handleRealTimeSystem)
			{
				(*handleRealTimeSystem)(0xFE);
			}
			break;
		case 0xFF: // usbMIDI.SystemReset
			if (handleSystemReset)
			{
				(*handleSystemReset)();
			}
			else if (handleRealTimeSystem)
			{
				(*handleRealTimeSystem)(0xFF);
			}
			break;
		default:
			return (false); // unknown message, ignore it
		}
		msg_type = b1;
		goto return_message;
	}
	if (type1 == 0x04)
	{
		sysex_byte (n >> 8);
		sysex_byte (n >> 16);
		sysex_byte (n >> 24);
		return (false);
	}
	if (type1 >= 0x05 && type1 <= 0x07)
	{
		sysex_byte (b1);
		// allow for buggy devices which use code 5 to transmit 1 byte at a time
		// https://forum.pjrc.com/threads/43450?p=164596&viewfull=1#post164596
		if (type1 == 0x05 && b1 != 0xF7)
		{
			return (false);
		}
		if (type1 >= 0x06)
		{
			sysex_byte (n >> 16);
		}
		if (type1 == 0x07)
		{
			sysex_byte (n >> 24);
		}
		uint16_t len = msg_sysex_len;
		msg_data1 = len;
		msg_data2 = len >> 8;
		msg_sysex_len = 0;
		msg_type = 0xF0;            // 0xF0 = SystemExclusive
		if (handleSysExPartial)
		{
			(*handleSysExPartial)(msg_cable, msg_sysex, len, 1);
		}
		else if (handleSysExComplete)
		{
			(*handleSysExComplete)(msg_sysex, len);
		}
		return (true);
	}
	if (type1 == 0x0F)
	{
		if (b1 >= 0xF8)
		{
			goto system_common_or_realtime;
		}
		if (b1 == 0xF0 || msg_sysex_len > 0)
		{
			// Is this really needed?  Mac OS-X does this, but do any devices?
			sysex_byte (b1);
		}
	}
	return (false);
}

void MIDIDevice::sysex_byte (uint8_t b)
{
	if (handleSysExPartial && msg_sysex_len >= SYSEX_MAX_LEN)
	{
		// when buffer is full, send another chunk to partial handler.
		(*handleSysExPartial)(msg_cable, msg_sysex, msg_sysex_len, 0);
		msg_sysex_len = 0;
	}
	if (msg_sysex_len < SYSEX_MAX_LEN)
	{
		msg_sysex[msg_sysex_len++] = b;
	}
}
