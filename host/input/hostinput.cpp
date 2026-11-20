/*
 * hostinput.cpp - the input chips on the host: the panel touch (FT5x16),
 * the knob touch sensors (BU21072) and the ADC the knobs are read through.
 *
 * Phase 2 of PLAN.md: null input. No touch, no knob touch, the knobs at
 * rest. Phase 4 feeds them from the SDL window and the control port.
 */
#include "ADC.h"
#include "BU21072.h"
#include "FT5x16.h"

/* --- FT5x16 --- */

FT5x16::FT5x16(uint8_t newCtpInt) : ctpInt(newCtpInt)
{
}

void FT5x16::begin(void)
{
}

bool FT5x16::isTouched(void)
{
    return false;
}

uint8_t FT5x16::readTouch(void)
{
    return 0;
}

bool FT5x16::eventsAvailable(void)
{
    return !queue.isEmpty();
}

TouchPoint FT5x16::readEvents(void)
{
    return queue.shift();
}

void FT5x16::clearEvents(void)
{
    queue.clear();
}

const char *FT5x16::translateEventToString(TouchPoint::Event event)
{
    switch (event) {
        case TouchPoint::Start:
            return "Start";
        case TouchPoint::Move:
            return "Move";
        case TouchPoint::End:
            return "End";
        case TouchPoint::LongHold:
            return "LongHold";
        case TouchPoint::Click:
            return "Click";
        case TouchPoint::DoubleClick:
            return "DoubleClick";
        default:
            return "TouchPoint::None";
    }
}

/* --- BU21072 --- */

BU21072::BU21072()
{
}

void BU21072::begin(void)
{
}

void BU21072::reset(void)
{
}

/* the calibration succeeds */
bool BU21072::init(void)
{
    return true;
}

void BU21072::clearAllInterrupts(void)
{
}

uint16_t BU21072::readSensors(void)
{
    return 0;
}

uint8_t BU21072::readAdc(uint8_t sensor)
{
    return 0;
}

void BU21072::writeRegister(uint8_t regAddress, uint8_t data)
{
}

uint8_t BU21072::readRegister(uint8_t regAddress)
{
    return 0;
}

void BU21072::LED(uint8_t led, bool on)
{
    if (on) {
        registerLED |= led;
    } else {
        registerLED &= ~led;
    }
}

/* --- ADC --- */

ADC::ADC() : adc0(&module0), adc1(&module1)
{
}

int ADC_Module::analogRead(uint8_t pin)
{
    return 1 << (resolution - 1);
}

int ADC::analogRead(uint8_t pin, int8_t adc_num)
{
    return module0.analogRead(pin);
}

/* a knob at rest: the two gangs of the pot the multiplexer is set to, at
 * a quarter turn from each other (POTS.md) */
ADC::Sync_result ADC::analogSynchronizedRead(uint8_t pin0, uint8_t pin1)
{
    Sync_result result;
    int full = (1 << module0.getResolution()) - 1;
    result.result_adc0 = full / 2;
    result.result_adc1 = full / 4;
    return result;
}
