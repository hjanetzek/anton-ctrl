/*
 * hostmemory.cpp - the heap of the host build (PLAN.md 3.8).
 *
 * - The allocations of the firmware thread are counted, for the RAM model
 *   behind RamMonitor (HostRamMonitor.h).
 * - Every allocation is zeroed (HOST_ZERO_MALLOC, on by default): newlib on
 *   the Teensy does not zero either, so this is a crutch against code that
 *   relies on fresh memory being zero; run without it under ASan to find
 *   such code.
 *
 * Linked with --wrap=malloc,calloc,realloc,free; operator new and delete
 * are defined here because the shared libstdc++'s call malloc() from
 * outside our objects, which --wrap does not reach. The pattern is from
 * cynthian/port addon/arduino/zeromalloc.cpp, at 11dc641.
 *
 * HOST_NO_MALLOC_WRAP (the zynelectra library): no wrap, no operator new
 * of our own (a library must not replace its host process's allocator),
 * nothing counted; the RAM model is "unlimited" there.
 */
#include "HostRamMonitor.h"
#include "hostapi.h"

#include <atomic>
#include <malloc.h>
#include <new>
#include <stdlib.h>
#include <string.h>

#ifndef HOST_NO_MALLOC_WRAP
extern "C" {
void *__real_malloc(size_t size);
void *__real_calloc(size_t n, size_t size);
void *__real_realloc(void *p, size_t size);
void __real_free(void *p);
}

#endif

static std::atomic<size_t> heapUsed{ 0 };
static std::atomic<size_t> heapPeak{ 0 };
static HostRamModel ramModel = HostRamModel::Teensy;
#ifdef HOST_NO_ZERO_MALLOC
static const bool zeroMalloc = false;
#else
static const bool zeroMalloc = true;
#endif

static thread_local int uncountedDepth = 0;

HostHeapUncounted::HostHeapUncounted()
{
    uncountedDepth++;
}

HostHeapUncounted::~HostHeapUncounted()
{
    uncountedDepth--;
}

#ifndef HOST_NO_MALLOC_WRAP
static void counted(void *p)
{
    if (p && uncountedDepth == 0 && hostOnFirmwareThread()) {
        size_t used = heapUsed += malloc_usable_size(p);
        size_t peak = heapPeak;
        while (used > peak && !heapPeak.compare_exchange_weak(peak, used)) {
        }
    }
}

static void uncounted(void *p)
{
    if (p && uncountedDepth == 0 && hostOnFirmwareThread()) {
        size_t size = malloc_usable_size(p);
        size_t used = heapUsed;
        while (!heapUsed.compare_exchange_weak(used, used > size ? used - size : 0)) {
        }
    }
}

/* The wrappers have default visibility, though the core is built with
 * -fvisibility=hidden: the linker applies --wrap to the shared libraries'
 * references too where those are unversioned (musl: "hidden symbol
 * `__wrap_malloc' ... is referenced by DSO" otherwise; glibc's are
 * malloc@GLIBC_2.2.5, which --wrap leaves alone). The executable exports
 * them with either C library (--export-dynamic-symbol, CMakeLists.txt);
 * at run time a shared library's malloc is still the C library's. operator
 * new and delete below are declared with default visibility by <new>. */
#define HOST_WRAPPER extern "C" __attribute__((visibility("default")))

HOST_WRAPPER void *__wrap_malloc(size_t size)
{
    void *p = zeroMalloc ? __real_calloc(1, size) : __real_malloc(size);
    counted(p);
    return p;
}

HOST_WRAPPER void *__wrap_calloc(size_t n, size_t size)
{
    void *p = __real_calloc(n, size);
    counted(p);
    return p;
}

HOST_WRAPPER void *__wrap_realloc(void *p, size_t size)
{
    size_t old = p ? malloc_usable_size(p) : 0;
    uncounted(p);
    void *q = __real_realloc(p, size);
    if (!q) {
        counted(p);
        return q;
    }
    if (zeroMalloc) {
        size_t now = malloc_usable_size(q);
        if (now > old) {
            memset((char *)q + old, 0, now - old);
        }
    }
    counted(q);
    return q;
}

HOST_WRAPPER void __wrap_free(void *p)
{
    uncounted(p);
    __real_free(p);
}

void *operator new(size_t size)
{
    void *p = __wrap_malloc(size ? size : 1);
    if (!p) {
        throw std::bad_alloc();
    }
    return p;
}
void *operator new[](size_t size)
{
    return operator new(size);
}
void *operator new(size_t size, const std::nothrow_t &) noexcept
{
    return __wrap_malloc(size ? size : 1);
}
void *operator new[](size_t size, const std::nothrow_t &) noexcept
{
    return __wrap_malloc(size ? size : 1);
}
void operator delete(void *p) noexcept
{
    __wrap_free(p);
}
void operator delete[](void *p) noexcept
{
    __wrap_free(p);
}
void operator delete(void *p, size_t) noexcept
{
    __wrap_free(p);
}
void operator delete[](void *p, size_t) noexcept
{
    __wrap_free(p);
}

#else
/* the unwrapped allocator under the names the host's own code calls when it
 * means "not counted" (host/bsp/usb/usb_host.c) */
extern "C" void *__real_calloc(size_t n, size_t size)
{
    return calloc(n, size);
}
extern "C" void __real_free(void *p)
{
    free(p);
}
#endif /* HOST_NO_MALLOC_WRAP */

size_t hostHeapUsed(void)
{
    return heapUsed;
}

size_t hostHeapPeak(void)
{
    return heapPeak;
}

void hostSetRamModel(HostRamModel model)
{
    ramModel = model;
}

/* The Teensy 3.6: 256 KB of SRAM; about 59 KB of it static data in the
 * production image (ARCHITECTURE.md 1); the stack below the top, of which a
 * few KB are in use in the main loop (assumed). */
static const uint32_t teensyRam = 262144;
static const uint32_t teensyStatic = 60 * 1024;
static const uint32_t teensyStack = 6 * 1024;

/* The host's objects are larger than the unit's, and the model takes the
 * heap the firmware thread holds at 3/4 (assumed; docs/fidelity-findings.md
 * has the reasoning): the preset model's own types measure 0.8 of their
 * host size on the unit (Control 32 / 40, ControlValue 52 / 64, Message
 * 12 / 12; LookupEntry 8 / 16 and the pointer vectors 1/2), and the control
 * value pool is the largest single part of a big preset's heap. The unit's
 * own figures (tools/compat/SRAM-CANDIDATES.md, measured after loading
 * several presets in a row, so bounded by the allocator's high water mark)
 * cannot settle it more closely. */
static const uint32_t heapScaleNumerator = 3;
static const uint32_t heapScaleDenominator = 4;

HostRamFigures hostRamFigures(void)
{
    HostRamFigures figures;
    figures.total = teensyRam;
    figures.stackUsed = teensyStack;
    figures.heapUsed = (uint32_t)((uint64_t)heapUsed * heapScaleNumerator / heapScaleDenominator);
    if (ramModel == HostRamModel::Unlimited) {
        figures.unallocated = 64 * 1024 * 1024;
    } else {
        figures.unallocated =
            (int32_t)(teensyRam - teensyStatic - teensyStack) - (int32_t)figures.heapUsed;
    }
    return figures;
}
