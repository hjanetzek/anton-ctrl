/*
 * core_pins.h - host replacement of firmware-mk1/bsp/core_pins.h: the
 * Arduino pin and time API of the Teensy 3 core (PJRC, MIT licence), with
 * the pins as no-ops and the time from the host clock
 * (host/bsp/hosttime.cpp).
 */
#ifndef _core_pins_h_
#define _core_pins_h_

#include <stdint.h>
#include "mk66fx1m0.h"
#include "pins_electra.h"

#define HIGH 1
#define LOW 0
#define INPUT 0
#define OUTPUT 1
#define INPUT_PULLUP 2
#define INPUT_PULLDOWN 3
#define OUTPUT_OPENDRAIN 4
#define INPUT_DISABLE 5
#define LSBFIRST 0
#define MSBFIRST 1
#define _BV(n) (1 << (n))
#define CHANGE 4
#define FALLING 2
#define RISING 3

#define CORE_NUM_TOTAL_PINS 64
#define CORE_NUM_DIGITAL 64
#define CORE_NUM_INTERRUPT 64
#define CORE_NUM_ANALOG 25
#define CORE_NUM_PWM 22

#define DEFAULT 0
#define INTERNAL 2
#define INTERNAL1V2 2
#define INTERNAL1V1 2
#define EXTERNAL 0

#ifdef __cplusplus
extern "C" {
#endif

void digitalWrite(uint8_t pin, uint8_t val);
static inline void digitalWriteFast(uint8_t pin, uint8_t val)
{
    digitalWrite(pin, val);
}
uint8_t digitalRead(uint8_t pin);
static inline uint8_t digitalReadFast(uint8_t pin)
{
    return digitalRead(pin);
}
void pinMode(uint8_t pin, uint8_t mode);
void init_pins(void);
void analogWrite(uint8_t pin, int val);
uint32_t analogWriteRes(uint32_t bits);
static inline uint32_t analogWriteResolution(uint32_t bits)
{
    return analogWriteRes(bits);
}
void analogWriteFrequency(uint8_t pin, float frequency);
void attachInterrupt(uint8_t pin, void (*function)(void), int mode);
void detachInterrupt(uint8_t pin);

int analogRead(uint8_t pin);
void analogReference(uint8_t type);
void analogReadRes(unsigned int bits);
static inline void analogReadResolution(unsigned int bits)
{
    analogReadRes(bits);
}
void analogReadAveraging(unsigned int num);
void analog_init(void);

void _reboot_Teensyduino_(void) __attribute__((noreturn));
void _restart_Teensyduino_(void) __attribute__((noreturn));

void yield(void);

/* the time: host/bsp/hosttime.cpp. delay() and delayMicroseconds() run the
 * due host timers (the "ISRs", PLAN.md 3.7) while they wait. */
void delay(uint32_t msec);
uint32_t millis(void);
uint32_t micros(void);
void delayMicroseconds(uint32_t usec);

/* the SysTick counter: updated from the host clock by millis() and by the
 * main loop */
extern volatile uint32_t systick_millis_count;

#ifdef __cplusplus
}
#endif

#endif
