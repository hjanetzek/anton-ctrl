/*
 * hostapi.h - the host board layer as the Linux front end (host/linux) sees
 * it. Plain types only: the front end is compiled without the firmware's
 * flags and headers.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string>

/* --- the firmware (src/main.cpp) --- */
void initialise(void);
void processEvents(void);

/* --- the firmware thread and the cooperative timers (hostcore.cpp) --- */

/* the calling thread is the firmware's: __disable_irq and the timers check */
void hostSetFirmwareThread(void);
bool hostOnFirmwareThread(void);
/* runs the due IntervalTimer callbacks ("ISRs"); returns how many ran */
int hostRunDueTimers(void);
/* microseconds until the next timer is due (large when none is) */
double hostNextTimerDueIn(void);
/* the callback the firmware thread runs while it waits in delay() and
 * between main loop passes: the control port's queued commands */
void hostSetIdleHandler(void (*handler)(void));
/* the command line, for a restart (_reboot_Teensyduino_, CPU_RESTART) */
void hostSetCommandLine(int argc, char **argv);

struct HostStats {
    uint64_t timerCalls;    /* IntervalTimer callbacks run */
    uint64_t delayCalls;    /* delay() and delayMicroseconds() */
    uint32_t irqDepthMax;   /* deepest __disable_irq nesting */
};
HostStats hostStats(void);

/* --- the card and the EEPROM --- */
void hostCardSetRoot(const char *directory);
void hostEepromSetFile(const char *path);

/* --- memory (hostmemory.cpp) --- */
enum class HostRamModel { Teensy, Unlimited };
void hostSetRamModel(HostRamModel model);
/* bytes the firmware thread holds on the heap now, and at most */
size_t hostHeapUsed(void);
size_t hostHeapPeak(void);

/* --- the firmware's tasks (hosttasks.cpp) --- */
/* one line per task: name, runs, milliseconds since the last run */
std::string hostTaskReport(void);
/* the last lines of the firmware log */
std::string hostLogTail(size_t lines);

/* --- the panel (host/ra8876/hostscreen.cpp) --- */
/* the pixel the panel shows, 0xRRGGBB */
uint32_t hostPanelPixel(int x, int y);
void hostPanelSize(int *width, int *height);
/* a PNG of what the panel shows */
bool hostScreenshot(const char *file);
