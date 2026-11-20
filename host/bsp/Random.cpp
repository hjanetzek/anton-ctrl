/*
 * Random.cpp - the Arduino random() overloads of firmware-mk1/bsp/Random.cpp
 * (the avr-libc 1.6.4 generator), without the random(void) that glibc
 * declares. The firmware's sequence is kept.
 */
#include "Random.h"

static uint32_t seed;

static int32_t nextRandom(void)
{
    int32_t hi, lo, x;

    x = seed;
    if (x == 0) {
        x = 123459876;
    }
    hi = x / 127773;
    lo = x % 127773;
    x = 16807 * lo - 2836 * hi;
    if (x < 0) {
        x += 0x7FFFFFFF;
    }
    seed = x;
    return x;
}

void randomSeed(uint32_t newseed)
{
    if (newseed > 0) {
        seed = newseed;
    }
}

uint32_t random(uint32_t howbig)
{
    if (howbig == 0) {
        return 0;
    }
    return nextRandom() % howbig;
}

int32_t random(int32_t howsmall, int32_t howbig)
{
    if (howsmall >= howbig) {
        return howsmall;
    }
    int32_t diff = howbig - howsmall;
    return random((uint32_t)diff) + howsmall;
}
