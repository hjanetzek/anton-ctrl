/*
 * control.h - the UDP control port (127.0.0.1:PORT): one text command per
 * datagram, one reply each. The pattern is from cynthian/port
 * host/core/hostcontrol.cpp, at 11dc641.
 */
#pragma once

#include <atomic>
#include <stddef.h>
#include <stdint.h>

/* the start of "uptime" */
void controlStartClock(void);
/* opens the port; false if it cannot be bound */
bool controlOpen(unsigned port);
/* reads and answers the pending commands; on the firmware thread (from the
 * main loop and while the firmware waits in delay()) */
void controlPoll(void);
void controlClose(void);

/* the main loop's figures, for "uptime" */
struct LoopStats {
    uint64_t passes;          /* main loop passes (TaskScheduler executions) */
    uint32_t longestPassUs;   /* the longest pass since the main loop began */
    uint32_t mainLoopSinceMs; /* when the main loop began */
};
extern LoopStats loopStats;

/* a message the firmware sent: to the "vmidi log on" subscriber as a
 * datagram "vmidi CABLE HEX" (firmware thread) */
void controlVmidiOut(int port, int cable, const uint8_t *message, size_t length);

/* data pipes: the firmware's samples also go to the control port PORT on
 * 127.0.0.1 as "pipe sample ..." (another instance; --pipe-peer) */
void controlAddPipePeer(unsigned port);

/* set by "quit" */
extern std::atomic<bool> quitRequested;
