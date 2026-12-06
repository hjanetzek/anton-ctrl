#pragma once

/**
 * @file SurfaceOrigin.h
 *
 * @brief Who caused a row or selection change (docs/surface-link.md 6b):
 * the origin byte of the 7E 60 and 7E 61 events and of the Lua callbacks.
 *
 * The device itself is the default. SysexApi::process() marks everything a
 * SysEx message does as SysEx, and the Lua functions that change the page,
 * the control set, the row or the selection mark what they do as Lua, so a
 * side effect (the row reset by a page switch) carries its cause's origin.
 * Scoped, so a line of Lua sent over SysEx (08 0D) is Lua.
 */

#include <stdint.h>

namespace SurfaceOrigin
{
    constexpr uint8_t device = 0;
    constexpr uint8_t sysex = 1;
    constexpr uint8_t lua = 2;

    /** The origin of what is being done now. */
    uint8_t current(void);

    /** While it lives, what is done is of this origin. */
    class Scope
    {
    public:
        explicit Scope(uint8_t origin);
        ~Scope();
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

    private:
        uint8_t previous;
    };
} // namespace SurfaceOrigin
