#pragma once

/**
 * @file MidiOwner.h
 *
 * @brief Which preset context the MIDI going out is sent for, and which one
 *        the MIDI coming in is meant for (the host's libanton: one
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
 *
 * midiTagTransport marks the host's shared transport clock (the library's
 * JACK follower): it reaches every context but those still waiting to be
 * told where the transport is (midiInWaiting: a context loaded since the
 * last Start or Continue that reached every context, until its own join's
 * Continue). A preset that counts every clock from its load would otherwise
 * play out of phase until its join.
 */

#include <stdint.h>

extern uint8_t midiOwnerTag;
extern uint8_t midiInTarget;

const uint8_t midiTagTransport = 0xFF;
/* tags 1-72 waiting for the transport: bit tag - 1 */
extern uint64_t midiInWaiting[2];

inline bool midiInIsWaiting(uint8_t tag)
{
    return ((tag >= 1) && (tag <= 72)
            && ((midiInWaiting[(tag - 1) / 64] >> ((tag - 1) % 64)) & 1));
}

inline void midiInSetWaiting(uint8_t tag, bool waiting)
{
    if ((tag >= 1) && (tag <= 72)) {
        const uint64_t bit = 1ull << ((tag - 1) % 64);
        if (waiting) {
            midiInWaiting[(tag - 1) / 64] |= bit;
        } else {
            midiInWaiting[(tag - 1) / 64] &= ~bit;
        }
    }
}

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

/* micros() when the message being handled (processMidi) arrived - read
 * from its input by the MIDI interrupt, or the host's own time for it
 * (hostMidiInTaggedAt: the JACK frame it was due at) - and whether there is
 * one: the transport follower stamps its pulses with it, not with when the
 * main loop got round to them (luaTransport.cpp followPosition) */
extern uint32_t midiInArrivalMicros;
extern bool midiInArrivalKnown;

class MidiInArrivalScope
{
public:
    explicit MidiInArrivalScope(uint32_t micros)
        : savedMicros(midiInArrivalMicros), savedKnown(midiInArrivalKnown)
    {
        midiInArrivalMicros = micros;
        midiInArrivalKnown = true;
    }
    ~MidiInArrivalScope()
    {
        midiInArrivalMicros = savedMicros;
        midiInArrivalKnown = savedKnown;
    }
    MidiInArrivalScope(const MidiInArrivalScope &) = delete;
    MidiInArrivalScope &operator=(const MidiInArrivalScope &) = delete;

private:
    uint32_t savedMicros;
    bool savedKnown;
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

/*
 * Note ids and per-note expression (the host's, docs/mpe-plan.md A1, A2;
 * zero and unused on the unit). midiSendNote: what is sent now is for that
 * note (an output's note on or off; id 0: the host's table gives a note on
 * one, a note off its key's oldest), with its parent and the record's
 * flags (host/bsp/hostnotes.h). midiInNote*: the message being handled
 * (processMidi): its note's id (0 none) and the expression it carries
 * (kind 0: none; 1 pitch, 2 pressure, 3 timbre).
 */
struct MidiNoteMeta {
    uint32_t id;
    uint32_t parent;
    uint8_t flags;
    /* (API 27) a note on made from parent: the parent's expressions its
     * audio thread passes on to it while both sound (bits 1 << kind: 0x02
     * pitch, 0x04 pressure, 0x08 timbre; 0 none), and the part of them it
     * takes (0..1) */
    uint8_t follow;
    float amount;
};
extern MidiNoteMeta midiSendNote;
extern uint32_t midiInNoteId;
extern uint8_t midiInExprKind;
extern float midiInExprValue;
/* the host's: a note on or off that leaves through the firmware's port
 * buffers (not stamped) with midiSendNote.id set, for the host's output to
 * know it again (host/bsp/hostmidi.cpp); interface as
 * MidiInterface::Type, channel 1-16 */
extern void (*midiNoteSentHook)(uint8_t tag, uint8_t interface, uint8_t port, uint8_t status,
                                uint8_t channel, uint8_t key);

class MidiSendNoteScope
{
public:
    MidiSendNoteScope(uint32_t id, uint32_t parent, uint8_t flags, uint8_t follow = 0,
                      float amount = 1.0f)
        : saved(midiSendNote)
    {
        midiSendNote.id = id;
        midiSendNote.parent = parent;
        midiSendNote.flags = flags;
        midiSendNote.follow = (parent != 0) ? follow : 0;
        midiSendNote.amount = amount;
    }
    ~MidiSendNoteScope()
    {
        midiSendNote = saved;
    }
    MidiSendNoteScope(const MidiSendNoteScope &) = delete;
    MidiSendNoteScope &operator=(const MidiSendNoteScope &) = delete;

private:
    MidiNoteMeta saved;
};

class MidiInNoteScope
{
public:
    MidiInNoteScope(uint32_t id, uint8_t kind, float value)
        : savedId(midiInNoteId), savedKind(midiInExprKind), savedValue(midiInExprValue)
    {
        midiInNoteId = id;
        midiInExprKind = kind;
        midiInExprValue = value;
    }
    ~MidiInNoteScope()
    {
        midiInNoteId = savedId;
        midiInExprKind = savedKind;
        midiInExprValue = savedValue;
    }
    MidiInNoteScope(const MidiInNoteScope &) = delete;
    MidiInNoteScope &operator=(const MidiInNoteScope &) = delete;

private:
    uint32_t savedId;
    uint8_t savedKind;
    float savedValue;
};
