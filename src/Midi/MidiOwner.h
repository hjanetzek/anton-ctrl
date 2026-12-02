#pragma once

/**
 * @file MidiOwner.h
 *
 * @brief Which preset context the MIDI going out is sent for, and which one
 *        the MIDI coming in is meant for (the host's zynelectra library: one
 *        JACK client per source, docs/zynthian-inprocess-plan.md L2).
 *
 * A context's tag is 1 + bank * 12 + slot (luaContext.h contextTag); 0 is
 * none. midiOwnerTag is what the bytes written to a port now are tagged
 * with: the context whose Lua runs (lua_pcall sets it, lapi.c), whose map
 * changed, whose clock ticks, whose held messages are due; 0 for the
 * firmware's own. The host reads it when the bytes are written
 * (host/bsp/usb/usb_host.c, Uart.cpp) and hands each message out with it.
 * midiInTarget is the one context a message being handled now reaches (the
 * host's tagged input, MidiMessageTransport::tag); 0: every one, as on the
 * unit. One thread (the firmware's), no locking.
 */

#include <stdint.h>

extern uint8_t midiOwnerTag;
extern uint8_t midiInTarget;

/** For as long as it lives, what is sent is sent for @p tag. */
class MidiOwnerScope
{
public:
    explicit MidiOwnerScope(uint8_t tag) : saved(midiOwnerTag)
    {
        midiOwnerTag = tag;
    }
    ~MidiOwnerScope()
    {
        midiOwnerTag = saved;
    }
    MidiOwnerScope(const MidiOwnerScope &) = delete;
    MidiOwnerScope &operator=(const MidiOwnerScope &) = delete;

private:
    uint8_t saved;
};

/** For as long as it lives, the message handled reaches only @p tag's
 *  context (0: every one). */
class MidiInTargetScope
{
public:
    explicit MidiInTargetScope(uint8_t tag) : saved(midiInTarget)
    {
        midiInTarget = tag;
    }
    ~MidiInTargetScope()
    {
        midiInTarget = saved;
    }
    MidiInTargetScope(const MidiInTargetScope &) = delete;
    MidiInTargetScope &operator=(const MidiInTargetScope &) = delete;

private:
    uint8_t saved;
};
