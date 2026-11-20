/*
 * Random.h - host replacement of firmware-mk1/bsp/Random.h. The Arduino
 * random(void) would clash with glibc's long random(void); the host keeps
 * glibc's declaration and implements the Arduino overloads with the
 * firmware's generator (host/bsp/Random.cpp).
 */
#pragma once

#include <stdint.h>
#include <stdlib.h>

uint32_t random(uint32_t howbig);
int32_t random(int32_t howsmall, int32_t howbig);
void randomSeed(uint32_t newseed);
