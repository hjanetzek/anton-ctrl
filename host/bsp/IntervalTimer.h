/*
 * IntervalTimer.h - host IntervalTimer (the interface of the Teensy 3 core's,
 * firmware-mk1/bsp/IntervalTimer.h, PJRC, MIT licence).
 *
 * A timer is an entry in the host timer list (host/bsp/hosttimers.cpp). Its
 * callback, the "ISR", runs on the firmware thread from the main loop and
 * from delay(), when it is due: deterministic, with no data race against the
 * main loop (PLAN.md 3.7).
 */
#ifndef __INTERVALTIMER_H__
#define __INTERVALTIMER_H__

#include <stdint.h>
#include "mk66fx1m0.h"

class IntervalTimer
{
public:
    IntervalTimer() = default;
    ~IntervalTimer()
    {
        end();
    }
    IntervalTimer(const IntervalTimer &) = delete;
    IntervalTimer &operator=(const IntervalTimer &) = delete;

    bool begin(void (*funct)(), unsigned int microseconds)
    {
        if (microseconds == 0) {
            return false;
        }
        return beginPeriod(funct, (double)microseconds);
    }
    bool begin(void (*funct)(), int microseconds)
    {
        if (microseconds < 0) {
            return false;
        }
        return begin(funct, (unsigned int)microseconds);
    }
    bool begin(void (*funct)(), unsigned long microseconds)
    {
        return begin(funct, (unsigned int)microseconds);
    }
    bool begin(void (*funct)(), long microseconds)
    {
        return begin(funct, (int)microseconds);
    }
    bool begin(void (*funct)(), float microseconds)
    {
        if (microseconds <= 0) {
            return false;
        }
        return beginPeriod(funct, (double)microseconds);
    }
    bool begin(void (*funct)(), double microseconds)
    {
        return begin(funct, (float)microseconds);
    }
    void update(unsigned int microseconds)
    {
        if (microseconds > 0) {
            updatePeriod((double)microseconds);
        }
    }
    void update(int microseconds)
    {
        if (microseconds > 0) {
            update((unsigned int)microseconds);
        }
    }
    void update(unsigned long microseconds)
    {
        update((unsigned int)microseconds);
    }
    void update(long microseconds)
    {
        update((int)microseconds);
    }
    void update(float microseconds)
    {
        if (microseconds > 0) {
            updatePeriod((double)microseconds);
        }
    }
    void update(double microseconds)
    {
        update((float)microseconds);
    }
    void end();
    void priority(uint8_t n)
    {
        nvic_priority = n;
    }
    operator IRQ_NUMBER_t()
    {
        return (IRQ_NUMBER_t)NVIC_NUM_INTERRUPTS;
    }

    /* host side */
    void (*callback)() = nullptr;
    double periodUs = 0;
    double nextDueUs = 0;
    bool active = false;
    uint8_t nvic_priority = 128;

private:
    bool beginPeriod(void (*funct)(), double microseconds);
    void updatePeriod(double microseconds);
};

/* runs the due timer callbacks; returns the number run. Called by the host
 * main loop and by delay(). Not reentrant: a callback that delays does not
 * run the timers again. */
int hostRunDueTimers(void);
/* microseconds to the next due timer, or a large value */
double hostNextTimerDueIn(void);

#endif
