/*
 * Arduino.h - host replacement of firmware-mk1/bsp/Arduino.h.
 * Same include guard as the original, so that a quoted include of
 * "Arduino.h" from a firmware bsp header (elapsedMillis.h) is a no-op.
 */
#ifndef ARDUINO_H
#define ARDUINO_H

#include "compat.h"
#include "pins_electra.h"
#include "SPI.h"
#include "Print.h"

#endif // ARDUINO_H
