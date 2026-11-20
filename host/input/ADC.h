/*
 * ADC.h - host replacement of lib/ADC (Pedro Villanueva's Teensy ADC
 * library): the interface the firmware uses. The knobs' readings come from
 * the host (host/input/hostinput.cpp), as the two gangs' values of the pot
 * the multiplexer is set to.
 */
#pragma once

#include <stdint.h>

enum class ADC_CONVERSION_SPEED : uint8_t {
    VERY_LOW_SPEED,
    LOW_SPEED,
    MED_SPEED,
    HIGH_SPEED_16BITS,
    HIGH_SPEED,
    VERY_HIGH_SPEED,
    ADACK_2_4,
    ADACK_4_0,
    ADACK_5_2,
    ADACK_6_2
};

enum class ADC_SAMPLING_SPEED : uint8_t {
    VERY_LOW_SPEED,
    LOW_SPEED,
    MED_SPEED,
    HIGH_SPEED,
    VERY_HIGH_SPEED,
};

#define ADC_ERROR_VALUE -70000

class ADC_Module
{
public:
    void setAveraging(uint8_t num)
    {
    }
    void setResolution(uint8_t bits)
    {
        resolution = bits;
    }
    uint8_t getResolution()
    {
        return resolution;
    }
    void setConversionSpeed(ADC_CONVERSION_SPEED speed)
    {
    }
    void setSamplingSpeed(ADC_SAMPLING_SPEED speed)
    {
    }
    void setReference(uint8_t type)
    {
    }
    int analogRead(uint8_t pin);

private:
    uint8_t resolution = 10;
};

class ADC
{
public:
    ADC();

    struct Sync_result {
        int32_t result_adc0, result_adc1;
    };

    ADC_Module *const adc0;
    ADC_Module *const adc1;

    int analogRead(uint8_t pin, int8_t adc_num = -1);
    Sync_result analogSynchronizedRead(uint8_t pin0, uint8_t pin1);
    Sync_result analogSyncRead(uint8_t pin0, uint8_t pin1)
    {
        return analogSynchronizedRead(pin0, pin1);
    }

private:
    ADC_Module module0;
    ADC_Module module1;
};
