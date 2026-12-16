/*
 * simtransport.h - a simulated host transport for the tests: the control
 * port's "hosttransport" (control.cpp), a backend of the abstract
 * transport input (host/bsp/hosttransport.h) with no audio server, so the
 * regression scripts (tests/hosttransport.sim) drive the position, the
 * placement of the pattern notes and the engine's steps on it
 * deterministically. Not for use next to a JACK client that follows the
 * transport (both would feed the one position).
 *
 *   hosttransport                      the latest position
 *   hosttransport reset                none (the next one starts afresh)
 *   hosttransport cycle roll|start|stop FRAME BPM [NFRAMES [int]]
 *                                      one cycle at FRAME (the BBT of a
 *                                      constant BPM from frame 0, exact, or
 *                                      in whole ticks with "int"): its
 *                                      position
 *   hosttransport place BEATS cur|prev|GEN on|off
 *                                      where a pattern's note (a note on or
 *                                      not) of that beat and generation
 *                                      goes in the latest cycle: "frame N
 *                                      [late]", "later" or "drop"
 *   hosttransport run BPM [NFRAMES]    cycles at real time from frame 0
 *                                      (a starting cycle, then rolling)
 *   hosttransport tempo BPM | locate FRAME | start | stop
 */
#pragma once

#include <string>

std::string simTransportCommand(const char *args);
/* the running one stopped (the program ends) */
void simTransportEnd(void);
