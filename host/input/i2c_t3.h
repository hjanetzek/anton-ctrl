/*
 * i2c_t3.h - host replacement of lib/i2c_t3 (the Teensy 3 I2C library): the
 * calls lib/FT5x16/FT5x16.cpp makes, answered by an emulated FT5x16 touch
 * controller (host/input/hostinput.cpp). The firmware's own FT5x16 driver,
 * with its click, double click and long hold logic, runs unchanged on it.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

class i2c_t3
{
public:
    void begin(void)
    {
    }
    void setClock(uint32_t frequency)
    {
    }
    void beginTransmission(uint8_t address)
    {
        target = address;
        registerPointerSet = false;
    }
    size_t write(uint8_t data);
    uint8_t endTransmission(uint8_t sendStop = 1)
    {
        return 0;
    }
    uint8_t requestFrom(uint8_t address, size_t length);
    int available(void)
    {
        return (int)(length - position);
    }
    int read(void)
    {
        return position < length ? buffer[position++] : -1;
    }

private:
    uint8_t target = 0;
    bool registerPointerSet = false;
    uint8_t buffer[64] = {};
    size_t length = 0;
    size_t position = 0;
};

extern i2c_t3 Wire1;
