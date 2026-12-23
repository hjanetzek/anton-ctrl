/*
 * hostcore.cpp - the Teensy core on the host: time, the cooperative
 * IntervalTimers, the interrupt mask, pins, restart.
 *
 * The time functions follow cynthian/port host/core/arduino_time_host.cpp,
 * at 11dc641.
 *
 * The timers (PLAN.md 3.7): an IntervalTimer is an entry in a list. Its
 * callback, which is an interrupt service routine on the unit, runs on the
 * firmware thread when it is due: from the main loop between the
 * TaskScheduler passes and from delay(). So it runs "between main loop
 * instructions" at task granularity, never at the same time as the main
 * loop, as on the chip. A callback that is late runs once, not once per
 * missed period (the PIT does not queue interrupts either).
 *
 * And from inside the display's operations (hostPreemptPoint, called by the
 * host RA8876 at the start of each one; TODO.md R5a): on the unit the MIDI
 * interrupt preempts a repaint between two chip commands, so a page switch
 * - one task pass - does not hold back MIDI in, the router, the USB flush
 * or the internal clock. Checked at most every preemptCheckUs. The firmware
 * learns of it through hostTimersPreempting() (System::displayBusy()): the
 * drawing has the display set up for itself, and what the interrupt would
 * write into the display's memory waits. A timer of the lowest priority
 * (255: the boot spinner, which paints) does not preempt a display
 * operation.
 */
#include "Arduino.h"
#include "IntervalTimer.h"
#include "hostapi.h"

#include <assert.h>
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

/* --- time --- */

/* CLOCK_MONOTONIC (us) at the first look: micros() counts from there */
static std::atomic<uint64_t> microsOrigin{ 0 };

static uint64_t nowMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint64_t us = (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
    uint64_t start = microsOrigin.load(std::memory_order_relaxed);
    if (start == 0) {
        uint64_t none = 0;
        start = microsOrigin.compare_exchange_strong(none, us) ? us : none;
    }
    return us - start;
}

uint64_t hostMicrosFromMonotonic(uint64_t monotonicUs)
{
    nowMicros();
    return monotonicUs - microsOrigin.load(std::memory_order_relaxed);
}

uint64_t hostMonotonicFromMicros(uint64_t micros64)
{
    nowMicros();
    return micros64 + microsOrigin.load(std::memory_order_relaxed);
}

extern "C" {
volatile uint32_t systick_millis_count = 0;
volatile uint32_t SYST_CVR = 0;
volatile uint32_t ARM_DEMCR = 0;
volatile uint32_t ARM_DWT_CTRL = 0;

volatile uint32_t GPIOB_PDOR = 0;
volatile uint32_t GPIOD_PDOR = 0;

uint32_t millis(void)
{
    uint32_t ms = (uint32_t)(nowMicros() / 1000);
    systick_millis_count = ms;
    return ms;
}

uint32_t micros(void)
{
    return (uint32_t)nowMicros();
}

uint32_t host_cycle_count(void)
{
    return (uint32_t)(nowMicros() * (F_CPU / 1000000));
}
}

/* --- the real-time threads (docs/native-timing-plan.md T0) --- */

thread_local bool hostRealtimeThread = false;

void hostRealtimeViolation(const char *where)
{
    /* no logging layer here: it may be what the real-time thread must not
     * reach. Straight to stderr, then abort (the tests see the signal) */
    fprintf(stderr,
            "anton: %s on a real-time thread (MidiCycle::cycle's): Lua and the "
            "firmware are never entered there\n",
            where ? where : "?");
    fflush(stderr);
    abort();
}

bool hostRealtimeGuardBuilt(void)
{
#ifdef ANTON_RT_GUARD
    return true;
#else
    return false;
#endif
}

/* --- the firmware thread --- */

/* atomic: every thread's allocations ask (hostmemory.cpp), while the
 * firmware thread sets itself */
static std::atomic<std::thread::id> firmwareThread{ std::thread::id() };
static std::atomic<bool> firmwareThreadSet{ false };

void hostSetFirmwareThread(void)
{
    firmwareThread = std::this_thread::get_id();
    firmwareThreadSet = true;
}

void hostSetNoFirmwareThreadYet(void)
{
    firmwareThread = std::thread::id();
    firmwareThreadSet = true;
}

bool hostOnFirmwareThread(void)
{
    return !firmwareThreadSet || std::this_thread::get_id() == firmwareThread;
}

/* --- the interrupt mask --- */

static uint32_t irqDepth = 0;
static uint32_t irqDepthMax = 0;

extern "C" void host_disable_irq(void)
{
    /* only the firmware thread masks; the other threads use the rings' own
     * locks */
    assert(hostOnFirmwareThread());
    if (++irqDepth > irqDepthMax) {
        irqDepthMax = irqDepth;
    }
}

extern "C" void host_enable_irq(void)
{
    assert(hostOnFirmwareThread());
    /* the firmware enables without having disabled, as on the chip, where
     * cpsie is not counted */
    if (irqDepth > 0) {
        irqDepth--;
    }
}

extern "C" void interrupts(void)
{
    host_enable_irq();
}

extern "C" void noInterrupts(void)
{
    host_disable_irq();
}

/* --- the timers --- */

static std::vector<IntervalTimer *> &timers(void)
{
    /* never destroyed: the firmware's static IntervalTimers end() in their
     * destructors at exit, after this list would be gone */
    static std::vector<IntervalTimer *> *list = new std::vector<IntervalTimer *>;
    return *list;
}

static bool inTimer = false;
static uint64_t timerCalls = 0;
static uint64_t delayCalls = 0;

bool IntervalTimer::beginPeriod(void (*funct)(), double microseconds)
{
    end();
    callback = funct;
    periodUs = microseconds;
    nextDueUs = (double)nowMicros() + microseconds;
    active = true;
    timers().push_back(this);
    return true;
}

void IntervalTimer::updatePeriod(double microseconds)
{
    /* as the PIT's LDVAL: the new period starts with the next one */
    periodUs = microseconds;
}

void IntervalTimer::end()
{
    if (!active) {
        return;
    }
    active = false;
    auto &list = timers();
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (*it == this) {
            list.erase(it);
            break;
        }
    }
}

static bool preempting = false;
static uint64_t preemptRuns = 0;

/* the stalls: the time between two chances for the timers (the "ISRs": the
 * MIDI interrupt, which takes the clock and the tagged input in, the 1 ms
 * tasks' timers) to run, whether they were due or not. Firmware thread,
 * but for the longest, which any thread may read. */
static bool stallsMeasured = false;
static uint64_t lastTimersUs = 0;
static std::atomic<uint32_t> longestStallUs{ 0 };
static bool stallWindowOpen = false;
static uint32_t stallWindowUs = 0;

void hostStallsStart(void)
{
    stallsMeasured = true;
    lastTimersUs = 0;
}

uint32_t hostLongestStallUs(void)
{
    return longestStallUs.load(std::memory_order_relaxed);
}

void hostStallWindowBegin(void)
{
    stallWindowOpen = true;
    stallWindowUs = 0;
}

uint32_t hostStallWindowEnd(void)
{
    /* the stall under way counts too (the window may end inside one) */
    if (stallsMeasured && lastTimersUs != 0) {
        const uint64_t gap = nowMicros() - lastTimersUs;
        if (gap > stallWindowUs) {
            stallWindowUs = gap > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)gap;
        }
    }
    stallWindowOpen = false;
    return stallWindowUs;
}

static void noteTimersChance(uint64_t nowUs)
{
    if (!stallsMeasured) {
        return;
    }
    if (lastTimersUs != 0 && nowUs > lastTimersUs) {
        const uint64_t gap64 = nowUs - lastTimersUs;
        const uint32_t gap = gap64 > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)gap64;
        if (gap > longestStallUs.load(std::memory_order_relaxed)) {
            longestStallUs.store(gap, std::memory_order_relaxed);
        }
        if (stallWindowOpen && gap > stallWindowUs) {
            stallWindowUs = gap;
        }
    }
    lastTimersUs = nowUs;
}

static int runDueTimers(bool preempt)
{
    int count = 0;
    const uint64_t nowUs = nowMicros();
    noteTimersChance(nowUs);
    double now = (double)nowUs;
    inTimer = true;
    /* by index: a callback may begin() or end() timers */
    for (size_t i = 0; i < timers().size(); i++) {
        IntervalTimer *timer = timers()[i];
        if (!timer->active || now < timer->nextDueUs
            || (preempt && timer->nvic_priority >= 255)) {
            continue;
        }
        timer->nextDueUs += timer->periodUs;
        if (timer->nextDueUs < now) {
            timer->nextDueUs = now + timer->periodUs;
        }
        timer->callback();
        timerCalls++;
        count++;
    }
    inTimer = false;
    return count;
}

int hostRunDueTimers(void)
{
    /* an "ISR" that waits (delay) does not run the others meanwhile, and a
     * masked section holds them back */
    if (inTimer || irqDepth > 0 || !hostOnFirmwareThread()) {
        return 0;
    }
    return runDueTimers(false);
}

static const uint64_t preemptCheckUs = 50;

/* the time the preempting timer runs took, all told (the Lua watchdog
 * leaves it out of a script's budget) */
static uint64_t preemptedUs = 0;

/* a coarser one for Lua (the count hook, the collector, the lexer): every
 * 250 us, the clock's period: a script interleaved with the timers every
 * 50 us ran slower (TSan's Euclidean load, its onReady cut by the watchdog)
 * for latency the engine's 1 ms grid does not need */
static const uint64_t luaPreemptCheckUs = 250;

static void preemptPoint(uint64_t interval)
{
    static uint64_t nextCheck = 0;
    if (inTimer || irqDepth > 0) {
        return;
    }
    uint64_t now = nowMicros();
    if (now < nextCheck || !hostOnFirmwareThread()) {
        return;
    }
    nextCheck = now + interval;
    preempting = true;
    if (runDueTimers(true) > 0) {
        preemptRuns++;
        preemptedUs += nowMicros() - now;
    }
    preempting = false;
}

void hostPreemptPoint(void)
{
    preemptPoint(preemptCheckUs);
}

void hostPreemptPointLua(void)
{
    preemptPoint(luaPreemptCheckUs);
}

uint64_t hostPreemptedUs(void)
{
    return preemptedUs;
}

/* for Lua's C (firmware-mk1/lib/lua: the collector's steps, the lexer's
 * tokens), which runs long without an instruction for the count hook */
extern "C" void host_preempt_point(void)
{
    hostPreemptPointLua();
}

bool hostTimersPreempting(void)
{
    return preempting;
}

void hostAddTimer(void (*callback)(void), double periodUs)
{
    /* the host's, not the firmware's heap */
    HostHeapUncounted host;
    IntervalTimer *timer = new IntervalTimer;
    timer->priority(150);
    timer->begin(callback, periodUs);
}

double hostNextTimerDueIn(void)
{
    double now = (double)nowMicros();
    double next = 1e9;
    for (IntervalTimer *timer : timers()) {
        if (timer->active && timer->nextDueUs - now < next) {
            next = timer->nextDueUs - now;
        }
    }
    return next < 0 ? 0 : next;
}

/* --- idle and delay --- */

static void (*idleHandler)(void) = nullptr;

void hostSetIdleHandler(void (*handler)(void))
{
    idleHandler = handler;
}

static void sleepMicros(uint64_t us)
{
    timespec t;
    t.tv_sec = us / 1000000;
    t.tv_nsec = (us % 1000000) * 1000;
    while (nanosleep(&t, &t) != 0) {
    }
}

static void waitUntil(uint64_t end)
{
    delayCalls++;
    for (;;) {
        hostRunDueTimers();
        uint64_t now = nowMicros();
        if (now >= end) {
            break;
        }
        uint64_t rest = end - now;
        double next = hostNextTimerDueIn();
        if (next < rest) {
            rest = (uint64_t)next;
        }
        if (rest > 200) {
            rest = 200;
        }
        if (rest > 0) {
            sleepMicros(rest);
        }
    }
}

extern "C" void delay(uint32_t msec)
{
    if (!hostOnFirmwareThread()) {
        sleepMicros((uint64_t)msec * 1000);
        return;
    }
    waitUntil(nowMicros() + (uint64_t)msec * 1000);
    if (idleHandler && !inTimer) {
        idleHandler();
    }
}

extern "C" void delayMicroseconds(uint32_t usec)
{
    if (!hostOnFirmwareThread()) {
        sleepMicros(usec);
        return;
    }
    waitUntil(nowMicros() + usec);
}

extern "C" void yield(void)
{
}

HostStats hostStats(void)
{
    HostStats stats;
    stats.timerCalls = timerCalls;
    stats.delayCalls = delayCalls;
    stats.irqDepthMax = irqDepthMax;
    stats.preemptRuns = preemptRuns;
    return stats;
}

/* --- restart --- */

static int savedArgc = 0;
static char **savedArgv = nullptr;

void hostSetCommandLine(int argc, char **argv)
{
    savedArgc = argc;
    savedArgv = argv;
}

static void (*restartHandler)(void) = nullptr;

void hostSetRestartHandler(void (*handler)(void))
{
    restartHandler = handler;
}

static bool powerCommands = true;

void hostSetPowerCommands(bool allowed)
{
    powerCommands = allowed;
}

bool hostPowerCommands(void)
{
    return powerCommands;
}

/* a reset of the MCU: the process starts again with the same arguments (or
 * what the library does instead) */
extern "C" void host_cpu_restart(void)
{
    hostLogf("host: CPU restart");
    if (restartHandler) {
        restartHandler();
    }
    fflush(stderr);
    if (savedArgv) {
        execv("/proc/self/exe", savedArgv);
        perror("host: restart: execv");
    }
    exit(0);
}

extern "C" void _reboot_Teensyduino_(void)
{
    /* the jump to the bootloader for a firmware update; the host has none */
    hostLogf("host: reboot to the bootloader requested, restarting");
    host_cpu_restart();
    abort();
}

extern "C" void _restart_Teensyduino_(void)
{
    host_cpu_restart();
    abort();
}

/* --- pins: no-ops; the inputs are injected above them (host/input) --- */

extern "C" {
void configurePins(void)
{
}
void pinMode(uint8_t pin, uint8_t mode)
{
}
void digitalWrite(uint8_t pin, uint8_t val)
{
}
uint8_t digitalRead(uint8_t pin)
{
    return 0;
}
void init_pins(void)
{
}
void analogWrite(uint8_t pin, int val)
{
}
uint32_t analogWriteRes(uint32_t bits)
{
    return 8;
}
void analogWriteFrequency(uint8_t pin, float frequency)
{
}
/* the interrupt service routines attached to pins: run by
 * hostRaisePinInterrupt() on the firmware thread */
static void (*pinInterrupts[64])(void);

void attachInterrupt(uint8_t pin, void (*function)(void), int mode)
{
    if (pin < 64) {
        pinInterrupts[pin] = function;
    }
}
void detachInterrupt(uint8_t pin)
{
    if (pin < 64) {
        pinInterrupts[pin] = nullptr;
    }
}
int analogRead(uint8_t pin)
{
    return 0;
}
void analogReference(uint8_t type)
{
}
void analogReadRes(unsigned int bits)
{
}
void analogReadAveraging(unsigned int num)
{
}
void analog_init(void)
{
}

/* --- the number conversions of bsp/compat.c (newlib's fcvtf is not in
 * glibc) --- */

char *ultoa(unsigned long val, char *buf, int radix)
{
    char tmp[sizeof(unsigned long) * 8 + 1];
    int i = 0;
    do {
        unsigned digit = val % radix;
        tmp[i++] = (digit < 10) ? '0' + digit : 'A' + digit - 10;
        val /= radix;
    } while (val);
    for (int j = 0; j < i; j++) {
        buf[j] = tmp[i - 1 - j];
    }
    buf[i] = '\0';
    return buf;
}

char *ltoa(long val, char *buf, int radix)
{
    if (val >= 0) {
        return ultoa(val, buf, radix);
    }
    buf[0] = '-';
    ultoa(-(unsigned long)val, buf + 1, radix);
    return buf;
}

char *dtostrf(float val, int width, unsigned int precision, char *buf)
{
    sprintf(buf, "%*.*f", width, precision, (double)val);
    return buf;
}
}

void hostRaisePinInterrupt(int pin)
{
    if (pin >= 0 && pin < 64 && pinInterrupts[pin]) {
        pinInterrupts[pin]();
    }
}

/* --- the model the firmware says it is (--model; PLAN.md 3.10): an mk2
 * unless told mk1, which only changes what is reported --- */

static int controllerModel = 2;

void hostSetControllerModel(int model)
{
    controllerModel = model;
}

int hostControllerModel(void)
{
    return controllerModel;
}
