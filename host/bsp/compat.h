/*
 * compat.h - host replacement of firmware-mk1/bsp/compat.h (the Arduino
 * helpers of the Teensy 3 core, PJRC, MIT licence; see that file).
 *
 * Differences to the original:
 *   - no exp10/pow10 declarations (glibc declares exp10 with another
 *     exception specification; the firmware does not use them);
 *   - <string.h> instead of "String.h" (which only resolves on a
 *     case-insensitive file system);
 *   - DMAMEM and FASTRUN are empty;
 *   - typeof() is defined for C++ only (C has it);
 *   - map() of an empty input range is out_min, where the original divides
 *     by zero (on the ARM integer division by zero gives 0; on the host
 *     it traps; tests/fuzz).
 */
#ifndef COMPAT_H
#define COMPAT_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "core_id.h"
#include "core_pins.h"

#ifdef __cplusplus
#include <type_traits>

template <class T, class A, class B, class C, class D>
long map(T _x, A _in_min, B _in_max, C _out_min, D _out_max,
         typename std::enable_if<std::is_integral<T>::value>::type * = 0)
{
    long x = _x, in_min = _in_min, in_max = _in_max, out_min = _out_min,
         out_max = _out_max;
    /* an empty input range (a preset's min equal to its max): the ARM's
     * division by zero gives 0, the host's traps (SIGFPE), so out_min as
     * on the unit */
    if ((in_max - in_min) > (out_max - out_min)) {
        if (in_max - in_min + 1 == 0) {
            return out_min;
        }
        return (x - in_min) * (out_max - out_min + 1) / (in_max - in_min + 1)
               + out_min;
    } else {
        if (in_max == in_min) {
            return out_min;
        }
        return (x - in_min) * (out_max - out_min) / (in_max - in_min) + out_min;
    }
}

template <class T, class A, class B, class C, class D>
T map(T x, A in_min, B in_max, C out_min, D out_max,
      typename std::enable_if<std::is_floating_point<T>::value>::type * = 0)
{
    /* an empty input range: out_min, not 0/0 (NaN: its conversion to an
     * integer, 0 on the ARM, is undefined in C++) */
    if ((T)in_max == (T)in_min) {
        return (T)out_min;
    }
    return (x - (T)in_min) * ((T)out_max - (T)out_min) / ((T)in_max - (T)in_min)
           + (T)out_min;
}

#include <utility>

template <class A, class B>
constexpr auto min(A &&a, B &&b) -> decltype(a < b ? std::forward<A>(a)
                                                   : std::forward<B>(b))
{
    return a < b ? std::forward<A>(a) : std::forward<B>(b);
}
template <class A, class B>
constexpr auto max(A &&a, B &&b) -> decltype(a < b ? std::forward<A>(a)
                                                   : std::forward<B>(b))
{
    return a >= b ? std::forward<A>(a) : std::forward<B>(b);
}
#else
#define min(a, b)                                                              \
    ({                                                                         \
        typeof(a) _a = (a);                                                    \
        typeof(b) _b = (b);                                                    \
        (_a < _b) ? _a : _b;                                                   \
    })
#define max(a, b)                                                              \
    ({                                                                         \
        typeof(a) _a = (a);                                                    \
        typeof(b) _b = (b);                                                    \
        (_a > _b) ? _a : _b;                                                   \
    })
#endif

#ifdef PI
#undef PI
#endif
#define PI 3.1415926535897932384626433832795
#define HALF_PI 1.5707963267948966192313216916398
#define TWO_PI 6.283185307179586476925286766559
#define DEG_TO_RAD 0.017453292519943295769236907684886
#define RAD_TO_DEG 57.295779513082320876798154814105

#ifndef M_PI
#define M_PI 3.1415926535897932384626433832795
#endif
#ifndef M_SQRT2
#define M_SQRT2 1.4142135623730950488016887
#endif

#define SERIAL 0
#define DISPLAY 1

#ifdef abs
#undef abs
#endif

#ifdef __cplusplus
#define typeof(a) decltype(a)
#endif

#define constrain(amt, low, high)                                              \
    ({                                                                         \
        typeof(amt) _amt = (amt);                                              \
        typeof(low) _low = (low);                                              \
        typeof(high) _high = (high);                                           \
        (_amt < _low) ? _low : ((_amt > _high) ? _high : _amt);                \
    })
#define radians(deg) ((deg) * DEG_TO_RAD)
#define degrees(rad) ((rad) * RAD_TO_DEG)
#define sq(x)                                                                  \
    ({                                                                         \
        typeof(x) _x = (x);                                                    \
        _x * _x;                                                               \
    })

#ifdef __cplusplus
extern "C" {
#endif

#define stricmp(a, b) strcasecmp(a, b)

#define sei() interrupts()
#define cli() noInterrupts()

void interrupts(void);
void noInterrupts(void);

#define clockCyclesPerMicrosecond() (F_CPU / 1000000L)
#define clockCyclesToMicroseconds(a) ((a) / clockCyclesPerMicrosecond())
#define microsecondsToClockCycles(a) ((a) * clockCyclesPerMicrosecond())

#define lowByte(w) ((uint8_t)((w) & 0xFF))
#define highByte(w) ((uint8_t)((w) >> 8))

#define bitRead(value, bit) (((value) >> (bit)) & 0x01)
#define bitSet(value, bit) ((value) |= (1UL << (bit)))
#define bitClear(value, bit) ((value) &= ~(1UL << (bit)))
#define bitWrite(value, bit, bitvalue)                                         \
    ((bitvalue) ? bitSet((value), (bit)) : bitClear((value), (bit)))

typedef unsigned int word;

#define bit(b) (1UL << (b))

typedef uint8_t byte;

#ifdef __cplusplus
} // extern "C"
#endif

#ifdef __cplusplus
typedef bool boolean;
#else
typedef uint8_t boolean;
#ifndef __bool_true_false_are_defined
#define false 0
#define true (!false)
#endif
#endif

#include <math.h>
#include "Uart.h"

#define DMAMEM
#define FASTRUN

#ifdef __cplusplus
#include "elapsedMillis.h"
#include "IntervalTimer.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif
char *ultoa(unsigned long val, char *buf, int radix);
char *ltoa(long val, char *buf, int radix);
char *dtostrf(float val, int width, unsigned int precision, char *buf);
#ifdef __cplusplus
}
#endif

#ifndef cbi
#define cbi(sfr, bit) ((sfr) &= ~_BV(bit))
#endif
#ifndef sbi
#define sbi(sfr, bit) ((sfr) |= _BV(bit))
#endif

typedef void (*voidFuncPtr)(void);

#endif // COMPAT_H
