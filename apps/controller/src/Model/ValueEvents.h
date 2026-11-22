#pragma once

/**
 * @file ValueEvents.h
 *
 * @brief The value-change event (7E 0D): "control X's value Y is now Z",
 * sent on the event port to a host that subscribed to it (14 79's second
 * flags byte, bit 0), whatever changed the value - a knob, a touch,
 * incoming MIDI, Lua, SysEx. For virtual and Lua-only controls this is the
 * only way a host learns of a change: they send no MIDI of their own.
 *
 * Rate-limited per value: at most one event every intervalMs; a change
 * inside that interval is sent when it ends, with the value as it is then
 * (the latest wins), so the last change of a sweep always arrives.
 */

#include "LookupEntry.h"
#include "Origin.h"

#include <stdint.h>

class Preset;

class ValueEvents
{
public:
    static constexpr uint32_t intervalMs = 20;

    void setPreset(Preset *newPreset);
    void setPort(uint8_t newPort);
    void setEnabled(bool shouldBeEnabled);
    bool isEnabled(void) const;

    /** A parameter changed (ParameterMap's onChange): its values. */
    void note(LookupEntry *entry, Origin origin, uint32_t nowMs);

    /** Every millisecond or so: what the rate limit held back. */
    void flush(uint32_t nowMs);

    /** A preset went away: nothing of it is due any more. */
    void clear(void);

private:
    struct Slot {
        uint16_t controlId;
        uint8_t valueIndex;
        bool used;
        bool pending;
        Origin origin;
        uint32_t lastSent;
    };

    static constexpr uint8_t numSlots = 64;

    void send(uint16_t controlId, uint8_t valueIndex, Origin origin);
    Slot *slotFor(uint16_t controlId, uint8_t valueIndex, uint32_t nowMs);

    Slot slots[numSlots] = {};
    Preset *preset = nullptr;
    uint8_t port = 0;
    bool enabled = false;
};

extern ValueEvents valueEvents;
