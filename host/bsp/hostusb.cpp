/*
 * hostusb.cpp - the usbMIDI object (bsp/usb/usb_midi.c defines it only when
 * compiled as C++, which the Makefile does not do) and the SPI object.
 */
#include "Arduino.h"
#include "usb/usb_midi.h"

usb_midi_class usbMIDI;
SPIClass SPI;
