/**
 * @file SurfaceOrigin.cpp
 *
 * @brief See SurfaceOrigin.h.
 */

#include "SurfaceOrigin.h"

namespace SurfaceOrigin
{
    static uint8_t now = device;

    uint8_t current(void)
    {
        return (now);
    }

    Scope::Scope(uint8_t origin) : previous(now)
    {
        now = origin;
    }

    Scope::~Scope()
    {
        now = previous;
    }
} // namespace SurfaceOrigin
