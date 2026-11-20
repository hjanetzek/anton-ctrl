/*
 * SPI.h - host stub of the Teensy SPI library interface. Nothing talks SPI on
 * the host: the display (lib/RA8876) is replaced at its class interface.
 */
#ifndef _SPI_H_INCLUDED
#define _SPI_H_INCLUDED

#include <stdint.h>
#include <stddef.h>
/* as the Teensy's SPI.h: users get the Arduino API with it (lib/FT5x16) */
#include "Arduino.h"

#define SPI_MODE0 0x00
#define SPI_MODE1 0x04
#define SPI_MODE2 0x08
#define SPI_MODE3 0x0C

#ifdef __cplusplus
class SPISettings
{
public:
    SPISettings(uint32_t clock, uint8_t bitOrder, uint8_t dataMode)
    {
    }
    SPISettings()
    {
    }
};

class SPIClass
{
public:
    void begin()
    {
    }
    void end()
    {
    }
    void beginTransaction(SPISettings settings)
    {
    }
    void endTransaction()
    {
    }
    uint8_t transfer(uint8_t data)
    {
        return 0;
    }
    uint16_t transfer16(uint16_t data)
    {
        return 0;
    }
    void transfer(void *buf, size_t count)
    {
    }
    void transfer(const void *buf, void *retbuf, size_t count)
    {
    }
    void setMOSI(uint8_t pin)
    {
    }
    void setMISO(uint8_t pin)
    {
    }
    void setSCK(uint8_t pin)
    {
    }
    void setCS(uint8_t pin)
    {
    }
};

extern SPIClass SPI;
#endif

#endif
