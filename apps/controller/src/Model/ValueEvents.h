#pragma once

/**
 * @file ValueEvents.h
 *
 * @brief The value-change event (7E 63): "control X's value Y is now Z",
 * sent on the event port to a host that subscribed to it (14 79's second
 * flags byte, bit 0), whatever changed the value - a knob, a touch,
 * incoming MIDI, Lua, SysEx. For virtual and Lua-only controls this is the
 * only way a host learns of a change: they send no MIDI of their own.
 *
 * Rate-limited per value: at most one event every intervalMs; a change
 * inside that interval is sent when it ends, with the value as it is then
 * (the latest wins), so the last change of a sweep always arrives.
 *
 * The screen's preset's values only, as on the unit; or every context's
 * (setAllContexts: the host's zynelectra library), each event sent for its
 * context (MidiOwner.h), so the host tells them apart.
 */

#include "LookupEntry.h"
#include "Origin.h"

#include <stdint.h>

class Preset;
struct PresetContext;

class ValueEvents
{
public:
    static constexpr uint32_t intervalMs = 20;

    void setPort(uint8_t newPort);
    void setEnabled(bool shouldBeEnabled);
    bool isEnabled(void) const;
    /** Every context's values, not only the screen's. */
    void setAllContexts(bool shouldBeAll);
    bool isAllContexts(void) const;

    /** A parameter of @p context's map changed (its onChange): its
     *  values. */
    void note(PresetContext &context, LookupEntry *entry, Origin origin, uint32_t nowMs);

    /** Every millisecond or so: what the rate limit held back. */
    void flush(uint32_t nowMs);

    /** Nothing is due any more. */
    void clear(void);
    /** A context went away: nothing of it is due any more. */
    void clear(const PresetContext &context);

private:
    struct Slot {
        /* the context's tag (luaContext.h contextTag) */
        uint8_t context;
        uint16_t controlId;
        uint8_t valueIndex;
        bool used;
        bool pending;
        Origin origin;
        uint32_t lastSent;
    };

    static constexpr uint8_t numSlots = 64;

    void send(uint8_t context, uint16_t controlId, uint8_t valueIndex, Origin origin);
    Slot *slotFor(uint8_t context, uint16_t controlId, uint8_t valueIndex, uint32_t nowMs);

    Slot slots[numSlots] = {};
    uint8_t port = 0;
    bool enabled = false;
    bool allContexts = false;
};

extern ValueEvents valueEvents;
