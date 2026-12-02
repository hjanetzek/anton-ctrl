/*
 * control.h - the UDP control port (127.0.0.1:PORT): one text command per
 * datagram, one reply each. The pattern is from cynthian/port
 * host/core/hostcontrol.cpp, at 11dc641.
 */
#pragma once

#include "runtime.h"

#include <atomic>
#include <stddef.h>
#include <stdint.h>

/* the start of "uptime" */
void controlStartClock(void);
/* opens the port (0: a free one the kernel picks); the port bound, 0 if it
 * cannot be bound */
unsigned controlOpen(unsigned port);
/* reads and answers the pending commands; on the firmware thread (from the
 * main loop and while the firmware waits in delay()) */
void controlPoll(void);
void controlClose(void);

/* a message the firmware sent: to the "vmidi log on" subscriber as a
 * datagram "vmidi CABLE HEX" (firmware thread) */
void controlVmidiOut(int port, int cable, const uint8_t *message, size_t length);

