/*
 * FT5x16.h - host replacement of lib/FT5x16 (the panel's touch controller).
 * The interface is the library's; the touch points come from the host
 * (host/input/hostinput.cpp: the SDL mouse, the control port), not from the
 * chip over I2C. TouchPoint.h and setup.h are the library's own.
 */
#pragma once

#define CIRCULAR_BUFFER_INT_SAFE
#include "CircularBuffer.h"
#include "TouchPoint.h"

#define FT5x16_I2C_ADDRESS 0x38

class FT5x16
{
public:
    FT5x16(uint8_t newCtpInt);

    void begin(void);
    bool isTouched(void);
    uint8_t readTouch(void);
    bool eventsAvailable(void);
    TouchPoint readEvents(void);
    void clearEvents(void);
    static const char *translateEventToString(TouchPoint::Event event);

private:
    uint8_t ctpInt;
    CircularBuffer<TouchPoint, NUM_TOUCH_POINTS * 2> queue;
};
