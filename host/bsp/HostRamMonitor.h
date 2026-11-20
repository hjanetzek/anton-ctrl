/*
 * HostRamMonitor.h - RamMonitor (src/Hardware/RamMonitor.h) for the host
 * build: the same interface, answering from a model of the Teensy's 256 KB
 * (PLAN.md 3.8). Heap use is what the firmware thread holds through the
 * wrapped allocator (host/bsp/hostmemory.cpp). The figures are approximate:
 * 64-bit pointers make the host's objects larger than the unit's.
 *
 * With --ram-model unlimited the free figures are large, and the firmware
 * refuses no preset for its size.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

struct HostRamFigures {
    int32_t unallocated; /* between the heap top and the stack */
    uint32_t stackUsed;
    uint32_t heapUsed;
    uint32_t total;
};
HostRamFigures hostRamFigures(void);

class RamMonitor
{
public:
    int32_t unallocated() const
    {
        return hostRamFigures().unallocated;
    }
    uint32_t stack_used() const
    {
        return hostRamFigures().stackUsed;
    }
    uint32_t heap_total() const
    {
        return hostRamFigures().heapUsed;
    }
    uint32_t heap_used() const
    {
        return hostRamFigures().heapUsed;
    }
    uint32_t heap_free() const
    {
        return 0;
    }
    int32_t free() const
    {
        return unallocated() + heap_free();
    }
    uint32_t total() const
    {
        return hostRamFigures().total;
    }
    uint32_t stack_total()
    {
        return stack_used();
    }
    int32_t stack_free()
    {
        return unallocated();
    }
    int32_t adj_unallocd()
    {
        return unallocated();
    }
    int32_t adj_free()
    {
        return adj_unallocd() + heap_free();
    }
    bool warning_lowmem() const
    {
        return state & msLow;
    }
    bool warning_crash() const
    {
        return state & msCrash;
    }
    void initialize()
    {
        state = msOk;
    }
    void run()
    {
        int32_t unallocd = adj_unallocd();
        if (unallocd < 0) {
            state = msCrash | msLow;
        } else if (unallocd < LOWMEM) {
            state = msLow;
        } else {
            state = msOk;
        }
    }

#define MAX_RAM 210000 // as in src/Hardware/RamMonitor.h

    size_t getFreeRam(void)
    {
        int freeRam = adj_free();
        if (freeRam < 0) {
            freeRam = 0;
        }
        return (freeRam / (MAX_RAM / 100));
    }

private:
    static const uint16_t LOWMEM = 4096;
    static const uint8_t msOk = 0;
    static const uint8_t msLow = 1;
    static const uint8_t msCrash = 2;
    uint8_t state = msOk;
};
