/*
 * BU21072.h - host replacement of lib/BU21072 (the knobs' capacitive touch
 * sensor chip). The interface is the library's; the sensor state comes from
 * the host (host/input/hostinput.cpp).
 */
#pragma once

#include <stdint.h>
#include "helpers.h"

#define BU21078MUV_ADDRESS 0x5D

#define LED0 0x01
#define LED1 0x02
#define LED2 0x04
#define LED3 0x08
#define LED4 0x10
#define LED5 0x20
#define LED6 0x40
#define LED7 0x80

class BU21072
{
public:
    BU21072();
    void begin(void);
    void reset(void);
    bool init(void);
    void clearAllInterrupts(void);
    uint16_t readSensors(void);
    uint8_t readAdc(uint8_t sensor);
    void writeRegister(uint8_t regAddress, uint8_t data);
    uint8_t readRegister(uint8_t regAddress);
    void LED(uint8_t led, bool on);

private:
    uint8_t registerLED = 0;
};
