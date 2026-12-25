/*
 * hostmidi.cpp - the MIDI ports of the board on the host (PLAN.md 3.5).
 *
 * Five ports, as byte streams to and from the host's MIDI layer (the ALSA
 * client, the control port's virtual cables):
 *
 *   0, 1, 2  the USB device cables (Port 1, Port 2, CTRL): bytes in are made
 *            into USB MIDI event packets (cable number, code index) and
 *            queued for the firmware's own bsp/usb/usb_midi.c
 *            (usb_host_receive); the packets it sends are taken apart again.
 *            A long SysEx arriving in fragments goes in as ordered packets,
 *            as the USB stack would deliver it.
 *   3, 4     the DIN ports (Serial1, Serial2): the Uart rings.
 *   5, 6     the USB host sockets: the firmware's midiDevice1 and
 *            midiDevice2 (USBHost_t36 MIDIDevice, host/usbhost). A device is
 *            attached with a name and USB ids; its cables are the ports of
 *            the ALSA client or virtual device behind it.
 *   7, 8     out only: the USB HOST interface's PORT_1 and PORT_2 as such
 *            (hostMidiHostOut1): what the firmware sends there whether a
 *            device is plugged in or not, through a device of its own that
 *            MidiUsbHost::forEachDeviceOn adds (hostUsbHostPortDevice);
 *            the library's JACK ports usbhost1 and usbhost2.
 *
 * hostMidiIn() may be called from any thread; hostMidiPoll() runs on the
 * firmware thread and hands complete outgoing messages to the sink.
 */
#include "Arduino.h"
#include "Uart.h"
#include "usb/usb_host.h"
#include "USBHost_t36.h"
#include "hostapi.h"
#include "hostnotes.h"
#include "hostmpe.h"
#include "MidiOwner.h"

/* luaModulation.h's (the per-note voices, API 26) */
void modulation_noteOut(uint8_t tag, uint32_t id, uint8_t channel, uint8_t key, uint8_t velocity,
                        bool own, uint64_t micros64);
void modulation_channelOut(uint8_t tag, uint8_t channel, uint64_t micros64);

#include <string>

#include <atomic>
#include <mutex>
#include <vector>

/* --- bytes to USB MIDI event packets, per cable --- */

struct Packetizer {
    uint8_t runningStatus = 0;
    uint8_t data[2];
    uint8_t have = 0;
    uint8_t need = 0;
    bool inSysex = false;
    uint8_t sysex[3];
    uint8_t sysexHave = 0;
};

static inline uint32_t packet(uint8_t cable, uint8_t cin, uint8_t b1, uint8_t b2 = 0, uint8_t b3 = 0)
{
    return (uint32_t)((cable << 4) | cin) | ((uint32_t)b1 << 8) | ((uint32_t)b2 << 16)
           | ((uint32_t)b3 << 24);
}

static void packetize(Packetizer &p, uint8_t cable, uint8_t b, std::vector<uint32_t> &out)
{
    if (b >= 0xF8) {
        out.push_back(packet(cable, 0xF, b)); /* real time, anywhere */
        return;
    }
    if (p.inSysex) {
        if (b == 0xF7) {
            p.sysex[p.sysexHave++] = b;
            uint8_t cin = p.sysexHave == 1 ? 0x5 : p.sysexHave == 2 ? 0x6 : 0x7;
            out.push_back(packet(cable, cin, p.sysex[0], p.sysexHave > 1 ? p.sysex[1] : 0,
                                 p.sysexHave > 2 ? p.sysex[2] : 0));
            p.inSysex = false;
            p.sysexHave = 0;
            return;
        }
        if (b < 0x80) {
            p.sysex[p.sysexHave++] = b;
            if (p.sysexHave == 3) {
                out.push_back(packet(cable, 0x4, p.sysex[0], p.sysex[1], p.sysex[2]));
                p.sysexHave = 0;
            }
            return;
        }
        /* a status byte ends an unterminated SysEx: it is dropped */
        p.inSysex = false;
        p.sysexHave = 0;
    }
    if (b == 0xF0) {
        p.inSysex = true;
        p.sysex[0] = b;
        p.sysexHave = 1;
        p.runningStatus = 0;
        return;
    }
    if (b >= 0x80) {
        p.have = 0;
        if (b < 0xF0) {
            p.runningStatus = b;
            p.need = ((b & 0xF0) == 0xC0 || (b & 0xF0) == 0xD0) ? 1 : 2;
        } else {
            p.runningStatus = 0; /* system common clears running status */
            if (b == 0xF1 || b == 0xF3) {
                p.runningStatus = b;
                p.need = 1;
            } else if (b == 0xF2) {
                p.runningStatus = b;
                p.need = 2;
            } else if (b == 0xF6) {
                out.push_back(packet(cable, 0x5, b));
            }
        }
        return;
    }
    if (!p.runningStatus) {
        return; /* a data byte without a status */
    }
    p.data[p.have++] = b;
    if (p.have < p.need) {
        return;
    }
    uint8_t s = p.runningStatus;
    uint8_t cin = s < 0xF0 ? (s >> 4) : (p.need == 1 ? 0x2 : 0x3);
    out.push_back(packet(cable, cin, s, p.data[0], p.need > 1 ? p.data[1] : 0));
    p.have = 0;
    if (s >= 0xF0) {
        p.runningStatus = 0;
    }
}

/* --- complete messages out of a byte stream --- */

struct Assembler {
    std::vector<uint8_t> message;
    uint8_t runningStatus = 0;
    uint8_t need = 0;
    bool inSysex = false;
    /* the tag of the message's first byte (MidiOwner.h) */
    uint8_t owner = 0;
};

/* the tag of the message being handed to the sink (hostMidiOutputOwner) */
static int sinkOwner = 0;
/* and its time, if stamped (hostMidiOutputTime), and its beat on the host's
 * transport (hostMidiOutputBeat) */
static uint64_t sinkTime = 0;
static double sinkBeats = -1;
static uint32_t sinkGen = 0;
/* and, made ahead to the MIDI horizon, its target and revision
 * (hostMidiOutputAhead) */
static uint64_t sinkAhead = 0;
/* the sink the output is polled to (the timed messages go straight to it) */
static HostMidiSink outputSink = nullptr;

bool (*hostMidiTimedCheck)(int tag) = nullptr;
uint32_t (*hostMidiTimedPeriodUs)(int tag) = nullptr;

uint64_t hostMidiOutputTime(void)
{
    return sinkTime;
}

uint32_t hostMidiOutputBeat(double *beats)
{
    if (beats) {
        *beats = sinkBeats;
    }
    return sinkGen;
}

uint64_t hostMidiOutputAhead(void)
{
    return sinkAhead;
}

/* --- the targets' revisions (T2) and the MIDI horizon (API 21) ---
 *
 * Per key: its revision now, and for the last 16 revisions the time each
 * voided what came before it from. A message of revision r is void once a
 * later revision exists and its time is at or past the start of r + 1 (the
 * revisions' times only grow: the next one's is the earliest that voids
 * it); 16 or more revisions on, it is void anyway (no message waits that
 * long). One writer (the firmware thread), any number of readers. */
namespace
{
struct AheadKey {
    std::atomic<uint32_t> rev{ 0 };
    std::atomic<uint64_t> from[16];
};
AheadKey aheadKeys[hostMidiAheadKeys];
std::atomic<int> midiHorizon{ 0 };
} // namespace

uint32_t hostMidiAheadRevise(uint16_t key, uint64_t fromUs)
{
    if (key == 0 || key >= hostMidiAheadKeys) {
        return 0;
    }
    AheadKey &k = aheadKeys[key];
    const uint32_t next = k.rev.load(std::memory_order_relaxed) + 1;
    k.from[next & 15].store(fromUs, std::memory_order_relaxed);
    k.rev.store(next, std::memory_order_release);
    return next;
}

uint32_t hostMidiAheadRevision(uint16_t key)
{
    if (key == 0 || key >= hostMidiAheadKeys) {
        return 0;
    }
    return aheadKeys[key].rev.load(std::memory_order_acquire);
}

bool hostMidiAheadDropped(uint16_t key, uint32_t rev, uint64_t timeUs)
{
    if (key == 0 || key >= hostMidiAheadKeys) {
        return false;
    }
    const AheadKey &k = aheadKeys[key];
    const uint32_t now = k.rev.load(std::memory_order_acquire);
    if (now == rev) {
        return false;
    }
    if (now - rev >= 16) {
        return true;
    }
    const uint64_t from = k.from[(rev + 1) & 15].load(std::memory_order_relaxed);
    /* (the slot rewritten meanwhile: 16 revisions on, void anyway) */
    if (k.rev.load(std::memory_order_acquire) - rev >= 16) {
        return true;
    }
    return timeUs >= from;
}

void hostSetMidiHorizon(int us)
{
    midiHorizon.store(us < 0 ? -1 : (us > 100000 ? 100000 : us), std::memory_order_relaxed);
}

int hostMidiHorizonOption(void)
{
    return midiHorizon.load(std::memory_order_relaxed);
}

/* --- note ids on the output side (docs/mpe-plan.md A2; hostnotes.h) ---
 *
 * The firmware thread's. Every note on that reaches the sink gets an id:
 * the one its sender gave (midiSendNote: midi.sendNoteOn's, a pattern
 * step's), else a new one; a note off the one its sender gave, else its
 * key's oldest sounding (FIFO); poly pressure the one its sender gave
 * through the port's buffer (the router's thru), else the newest; per
 * source (the tag) and sink port. A note given an id that leaves through the
 * firmware's port buffers (not stamped) is noted when it is sent
 * (midiNoteSentHook: pending) and met again here as its bytes come out
 * of each port it went to. */
namespace
{
uint32_t outCounter = 0;
std::atomic<uint32_t> inCounter{ 0 };

HostNoteTable<1024> outNotes;
/* the notes ended lately (their off out), by id: a note's expression in its
 * release still finds its ports (a per-note envelope's tail) */
HostNoteTable<256> endedNotes;

struct PendingNote {
    bool used = false;
    uint8_t tag = 0;
    uint8_t status = 0; /* 0x90, 0x80, 0xA0 (poly pressure: the router's thru) */
    uint8_t channel = 0; /* 0-15 */
    uint8_t key = 0;
    uint16_t expect = 0; /* the sink ports it goes to */
    uint16_t done = 0;   /* and those it reached */
    uint32_t seq = 0;
    uint32_t atMs = 0;
    MidiNoteMeta meta = { 0, 0, 0 };
};
const size_t maxPending = 256;
PendingNote pending[maxPending];
uint32_t pendingSeq = 0;

struct PendingExpression {
    bool used = false;
    uint8_t tag = 0;
    uint8_t kind = 0;
    uint32_t id = 0;
    float value = 0;
    uint64_t micros64 = 0;
    uint32_t atMs = 0;
};
const size_t maxPendingExpressions = 128;
PendingExpression pendingExpressions[maxPendingExpressions];

/* what the sink is handed now (hostMidiOutputNote) */
MidiNoteMeta sinkNote = { 0, 0, 0 };
HostExpressionSink expressionSink = nullptr;
bool polling = false;

HostNoteStats noteStats;

uint16_t groupOf(uint8_t tag, int sinkPort)
{
    return (uint16_t)(tag * 16 + (sinkPort & 15));
}

/* the sink ports interface (MidiInterface::Type: 0 MIDI IO, 1 USB DEV, 2
 * USB HOST, 3 all) and port reach */
uint16_t sinkPortsOf(uint8_t interface, uint8_t port)
{
    uint16_t mask = 0;
    if ((interface == 1 || interface == 3) && port <= 2) {
        mask |= 1u << port;
    }
    if ((interface == 0 || interface == 3) && port <= 1) {
        mask |= 1u << (3 + port);
    }
    if ((interface == 2 || interface == 3) && port <= 1) {
        mask |= 1u << (hostMidiHostOut1 + port);
    }
    return mask;
}

void expirePending(uint32_t nowMs)
{
    for (PendingNote &p : pending) {
        if (p.used && (uint32_t)(nowMs - p.atMs) > 200) {
            p.used = false;
            noteStats.pendingExpired++;
        }
    }
    for (PendingExpression &e : pendingExpressions) {
        if (e.used && (uint32_t)(nowMs - e.atMs) > 1000) {
            e.used = false;
            noteStats.expressionUnmatched++;
        }
    }
}

void notePending(uint8_t tag, uint8_t interface, uint8_t port, uint8_t status, uint8_t channel,
                 uint8_t key)
{
    const uint32_t nowMs = millis();
    expirePending(nowMs);
    const uint8_t kind = (status & 0xF0) == 0x90 ? 0x90 : (status & 0xF0) == 0xA0 ? 0xA0 : 0x80;
    const uint8_t ch = (uint8_t)((channel - 1) & 0x0F);
    /* the same note again (all interfaces, then each of them: MidiAll's
     * send passes here for both): one entry, its ports together */
    for (PendingNote &p : pending) {
        if (p.used && p.tag == tag && p.status == kind && p.channel == ch && p.key == (key & 0x7F)
            && p.meta.id == midiSendNote.id && !(p.done & sinkPortsOf(interface, port))) {
            p.expect |= sinkPortsOf(interface, port);
            return;
        }
    }
    PendingNote *slot = nullptr;
    for (PendingNote &p : pending) {
        if (!p.used) {
            slot = &p;
            break;
        }
    }
    if (!slot) {
        /* full: the oldest goes */
        for (PendingNote &p : pending) {
            if (!slot || (int32_t)(p.seq - slot->seq) < 0) {
                slot = &p;
            }
        }
        noteStats.pendingExpired++;
    }
    slot->used = true;
    slot->tag = tag;
    slot->status = kind;
    slot->channel = ch;
    slot->key = key & 0x7F;
    slot->expect = sinkPortsOf(interface, port);
    slot->done = 0;
    slot->seq = ++pendingSeq;
    slot->atMs = nowMs;
    slot->meta = midiSendNote;
}

/* the pending note the message on sinkPort is, if any: its meta, taken */
bool takePending(uint8_t tag, int sinkPort, uint8_t status, uint8_t channel, uint8_t key,
                 MidiNoteMeta &meta)
{
    PendingNote *best = nullptr;
    const uint16_t bit = (uint16_t)(1u << (sinkPort & 15));
    for (PendingNote &p : pending) {
        if (p.used && p.tag == tag && p.status == status && p.channel == channel && p.key == key
            && (p.expect & bit) && !(p.done & bit) && (!best || (int32_t)(p.seq - best->seq) < 0)) {
            best = &p;
        }
    }
    if (!best) {
        return false;
    }
    meta = best->meta;
    best->done |= bit;
    if ((best->done & best->expect) == best->expect) {
        best->used = false;
    }
    return true;
}

void deliverExpression(uint8_t tag, int sinkPort, uint32_t id, uint8_t channel, uint8_t key,
                       uint8_t kind, float value, uint64_t micros64, uint64_t ahead = 0);

/* a note on or off out (the modulation engine's per-note voices and the
 * notes its expression targets go to: luaModulation.h); own: an id Anton
 * gave at the send, not an input's the router's thru kept */
bool ownNoteId(uint32_t id)
{
    return (id >> 28) == hostNoteOrigin && !(id & hostNoteInputBit);
}

uint64_t sinkMicros64(void)
{
    return sinkTime ? hostMicrosFromMonotonic(sinkTime) : 0;
}

/* the expressions waiting for the note id (its note on came out on sinkPort
 * now) */
void releaseExpressions(uint8_t tag, int sinkPort, uint32_t id, uint8_t channel, uint8_t key)
{
    for (PendingExpression &e : pendingExpressions) {
        if (e.used && e.tag == tag && e.id == id) {
            deliverExpression(tag, sinkPort, id, channel, key, e.kind, e.value, e.micros64);
            e.used = false;
            noteStats.expressionLate++;
        }
    }
}

/* the note meta of a message going to the sink (given: its sender's, a
 * stamped one's), the output's table updated */
MidiNoteMeta noteMetaOut(uint8_t tag, int sinkPort, const uint8_t *m, size_t n,
                         const MidiNoteMeta *given)
{
    MidiNoteMeta meta = { 0, 0, 0 };
    if (n < 3 || m[0] < 0x80 || m[0] >= 0xF0) {
        return meta;
    }
    const uint8_t type = m[0] & 0xF0;
    const uint8_t channel = m[0] & 0x0F;
    const uint8_t key = m[1] & 0x7F;
    const uint16_t group = groupOf(tag, sinkPort);
    if (type == 0x90 && m[2] > 0) {
        if (given && given->id) {
            meta = *given;
        } else if (!takePending(tag, sinkPort, 0x90, channel, key, meta)) {
            meta.id = hostNoteIdOut();
        }
        if (!meta.id) {
            meta.id = hostNoteIdOut();
        }
        outNotes.on(group, channel, key, meta.id);
        noteStats.notesOut++;
        if (meta.parent) {
            noteStats.parents++;
        }
        releaseExpressions(tag, sinkPort, meta.id, channel, key);
        modulation_noteOut(tag, meta.id, channel, key, m[2], ownNoteId(meta.id), sinkMicros64());
    } else if (type == 0x80 || type == 0x90) {
        MidiNoteMeta from = { 0, 0, 0 };
        if (given && given->id) {
            from = *given;
        } else {
            takePending(tag, sinkPort, 0x80, channel, key, from);
        }
        meta.id = from.id ? outNotes.offId(group, channel, key, from.id)
                          : outNotes.off(group, channel, key);
        if (meta.id) {
            endedNotes.on(group, channel, key, meta.id);
            modulation_noteOut(tag, meta.id, channel, key, 0, ownNoteId(meta.id), sinkMicros64());
        }
    } else if (type == 0xA0) {
        /* the note it was sent for through the port's buffer (the router's
         * thru: the input's), else the key's newest */
        MidiNoteMeta from = { 0, 0, 0 };
        takePending(tag, sinkPort, 0xA0, channel, key, from);
        meta.id = from.id ? from.id : outNotes.newest(group, channel, key);
    } else if (type == 0xB0 && (key == 123 || key == 120)) {
        for (const auto &e : outNotes.entries) {
            if (e.used && e.group == group && e.channel == channel) {
                endedNotes.on(group, channel, e.key, e.id);
            }
        }
        outNotes.endChannel(group, channel);
        modulation_channelOut(tag, channel, sinkMicros64());
    }
    return meta;
}

/* a message to the sink with its note meta */
void toSink(HostMidiSink sink, int port, int cable, const uint8_t *m, size_t n, uint8_t tag,
            const MidiNoteMeta *given)
{
    sinkOwner = tag;
    sinkNote = noteMetaOut(tag, port, m, n, given);
    sink(port, cable, m, n);
    sinkNote = { 0, 0, 0 };
    sinkOwner = 0;
}
} // namespace

uint32_t hostNoteIdOut(void)
{
    outCounter = (outCounter + 1) & (hostNoteCounterMask & ~hostNoteInputBit);
    if (outCounter == 0) {
        outCounter = 1;
    }
    noteStats.idsOut++;
    return (hostNoteOrigin << 28) | outCounter;
}

uint32_t hostNoteIdIn(void)
{
    uint32_t counter = (inCounter.fetch_add(1, std::memory_order_relaxed) + 1)
                       & (hostNoteCounterMask & ~hostNoteInputBit);
    if (counter == 0) {
        counter = 1;
    }
    return (hostNoteOrigin << 28) | hostNoteInputBit | counter;
}

uint32_t hostMidiOutputNote(uint32_t *parent, uint8_t *flags)
{
    if (parent) {
        *parent = sinkNote.parent;
    }
    if (flags) {
        *flags = sinkNote.flags;
    }
    return sinkNote.id;
}

uint8_t hostMidiOutputFollow(float *amount)
{
    if (amount) {
        *amount = sinkNote.follow ? sinkNote.amount : 1.0f;
    }
    return sinkNote.follow;
}

void hostMidiSetExpressionSink(HostExpressionSink sink)
{
    expressionSink = sink;
}

namespace
{
void deliverExpression(uint8_t tag, int sinkPort, uint32_t id, uint8_t channel, uint8_t key,
                       uint8_t kind, float value, uint64_t micros64, uint64_t ahead)
{
    if (!expressionSink) {
        return;
    }
    sinkOwner = tag;
    sinkTime = micros64 ? hostMonotonicFromMicros(micros64) : 0;
    /* stamped: placed by its time, apart from the patterns' ring (it need
     * not come in time order); never revised (key 0) unless made ahead
     * by a modulation's target (its key and revision) */
    sinkAhead = micros64 ? (ahead ? ahead : midiAheadWord(0, 0)) : 0;
    sinkNote = { id, 0, 0 };
    expressionSink(sinkPort, id, channel, key, kind, value);
    noteStats.expressionOut++;
    sinkNote = { 0, 0, 0 };
    sinkAhead = 0;
    sinkTime = 0;
    sinkOwner = 0;
}

/* the expression to the ports the note sounds on: false when it sounds on
 * none */
bool expressionToNote(uint8_t tag, uint32_t id, uint8_t kind, float value, uint64_t micros64)
{
    bool found = false;
    for (const auto &e : outNotes.entries) {
        if (e.used && e.id == id && (e.group >> 4) == tag) {
            deliverExpression(tag, e.group & 15, id, e.channel, e.key, kind, value, micros64);
            found = true;
        }
    }
    return found;
}
} // namespace

bool hostNoteExpression(uint8_t tag, uint32_t id, uint8_t kind, float value, uint64_t micros64)
{
    if (kind == HostExprNone || kind >= hostExprKinds || id == 0) {
        return false;
    }
    noteStats.expressionSent++;
    if (expressionToNote(tag, id, kind, value, micros64)) {
        return true;
    }
    /* its note on still in the ports' buffers: out first */
    if (outputSink && !polling) {
        usb_midi_flush_output();
        hostMidiPollOutput(outputSink);
        if (expressionToNote(tag, id, kind, value, micros64)) {
            return true;
        }
    }
    /* not out yet (a DIN line busy): when it comes, for a second; a note
     * neither sounding nor on its way gets none */
    expirePending(millis());
    bool coming = false;
    for (const PendingNote &p : pending) {
        coming = coming || (p.used && p.tag == tag && p.status == 0x90 && p.meta.id == id);
    }
    if (!coming) {
        noteStats.expressionUnmatched++;
        return false;
    }
    for (PendingExpression &e : pendingExpressions) {
        if (!e.used) {
            e.used = true;
            e.tag = tag;
            e.id = id;
            e.kind = kind;
            e.value = value;
            e.micros64 = micros64;
            e.atMs = millis();
            return true;
        }
    }
    noteStats.expressionUnmatched++;
    return false;
}

int hostNoteExpressionTo(uint32_t id, uint8_t kind, float value, uint64_t micros64, uint16_t key,
                         uint32_t rev)
{
    if (kind == HostExprNone || kind >= hostExprKinds || id == 0) {
        return 0;
    }
    const uint64_t ahead = micros64 ? midiAheadWord(key, rev) : 0;
    int n = 0;
    for (const auto &e : outNotes.entries) {
        if (e.used && e.id == id) {
            deliverExpression((uint8_t)(e.group >> 4), e.group & 15, id, e.channel, e.key, kind, value,
                              micros64, ahead);
            n++;
        }
    }
    if (n == 0) {
        /* ended: in its release (its ports as they were) */
        for (const auto &e : endedNotes.entries) {
            if (e.used && e.id == id) {
                deliverExpression((uint8_t)(e.group >> 4), e.group & 15, id, e.channel, e.key, kind,
                                  value, micros64, ahead);
                n++;
            }
        }
    }
    noteStats.expressionSent++;
    if (n == 0) {
        noteStats.expressionUnmatched++;
    }
    return n;
}

int hostNoteExpressionAll(uint8_t tag, uint8_t kind, float value, uint64_t micros64)
{
    if (kind == HostExprNone || kind >= hostExprKinds) {
        return 0;
    }
    int n = 0;
    for (const auto &e : outNotes.entries) {
        if (e.used && (e.group >> 4) == tag) {
            deliverExpression(tag, e.group & 15, e.id, e.channel, e.key, kind, value, micros64);
            n++;
        }
    }
    noteStats.expressionSent += (uint64_t)n;
    return n;
}

namespace
{
HostNoteTable<512> inNotes;
/* MPE per interface and port (interface * 4 + port), the firmware thread's */
const int mpeInputs = 12;
HostMpeDecoder inMpe[mpeInputs];
uint64_t inMpeSettings = 0;
}

void hostNoteMpeInput(uint64_t settings)
{
    inMpeSettings = settings;
    for (HostMpeDecoder &d : inMpe) {
        d.configure(settings);
    }
}

uint32_t hostNoteIdsInput(uint8_t interface, uint8_t port, const uint8_t *bytes, size_t length,
                          uint8_t *kind, float *value)
{
    const uint16_t group = (uint16_t)(interface * 4 + port);
    HostNoteDecoded d = hostNoteDecodePlain(inNotes, group, bytes, length, [] {
        noteStats.idsIn++;
        return hostNoteIdIn();
    });
    /* MPE (B2): a member channel's bend, pressure, CC 74 its newest note's */
    if (group < mpeInputs) {
        HostMpeDecoder &mpe = inMpe[group];
        const uint64_t changes = mpe.zoneChanges;
        uint32_t id = 0;
        uint8_t k = 0;
        float v = 0;
        if (mpe.decode(bytes, length, d.id, &id, &k, &v) && d.kind == 0) {
            d.id = id;
            d.kind = k;
            d.value = v;
            noteStats.mpeExpressionsIn++;
        }
        noteStats.mpeZoneChanges += mpe.zoneChanges - changes;
    }
    if (kind) {
        *kind = d.kind;
    }
    if (value) {
        *value = d.value;
    }
    return d.id;
}

HostNoteStats hostNoteStats(void)
{
    HostNoteStats out = noteStats;
    out.sounding = outNotes.sounding();
    out.evicted = outNotes.evicted;
    return out;
}

extern "C" uint8_t hostMidiOwnerTag(void)
{
    return midiOwnerTag;
}

int hostMidiOutputOwner(void)
{
    return sinkOwner;
}

static void assemble(Assembler &a, uint8_t b, int port, HostMidiSink sink, int cable = 0,
                     uint8_t owner = 0)
{
    auto emit = [&](const std::vector<uint8_t> &m, uint8_t tag) {
        if (sink && !m.empty()) {
            toSink(sink, port, cable, m.data(), m.size(), tag, nullptr);
        }
    };
    if (b >= 0xF8) {
        emit({ b }, owner);
        return;
    }
    if (a.inSysex) {
        a.message.push_back(b);
        if (b == 0xF7) {
            emit(a.message, a.owner);
            a.message.clear();
            a.inSysex = false;
        }
        return;
    }
    if (b == 0xF0) {
        a.inSysex = true;
        a.message.assign(1, b);
        a.owner = owner;
        return;
    }
    if (b >= 0x80) {
        a.message.assign(1, b);
        a.owner = owner;
        if (b < 0xF0) {
            a.runningStatus = b;
            a.need = ((b & 0xF0) == 0xC0 || (b & 0xF0) == 0xD0) ? 1 : 2;
        } else {
            a.runningStatus = 0;
            a.need = (b == 0xF1 || b == 0xF3) ? 1 : (b == 0xF2) ? 2 : 0;
            if (a.need == 0) {
                emit(a.message, a.owner);
                a.message.clear();
            }
        }
        return;
    }
    if (a.message.empty()) {
        if (!a.runningStatus) {
            return;
        }
        a.message.assign(1, a.runningStatus);
        a.owner = owner;
    }
    a.message.push_back(b);
    if (a.message.size() == (size_t)a.need + 1) {
        emit(a.message, a.owner);
        a.message.clear();
    }
}

/* --- the ports --- */

static std::mutex inLock;
static Packetizer packetizers[3];
static Assembler assemblers[5];

/* the USB host sockets */
extern MIDIDevice midiDevice1;
extern MIDIDevice midiDevice2;
static MIDIDevice *const hostDevices[2] = { &midiDevice1, &midiDevice2 };
static Packetizer hostPacketizers[2][16];
static Assembler hostAssemblers[2][16];

/* the USB HOST ports as such (7, 8): always attached, never read */
static MIDIDevice portDevice1((USBHost *)nullptr);
static MIDIDevice portDevice2((USBHost *)nullptr);
static MIDIDevice *portDevices[2] = { nullptr, nullptr }; /* once attached */
static Assembler portAssemblers[2];

MIDIDevice *hostUsbHostPortDevice(uint8_t port)
{
    if (port > 1) {
        return nullptr;
    }
    if (!portDevices[port]) {
        MIDIDevice *device = port ? &portDevice2 : &portDevice1;
        device->hostSetConnected(true, "", port ? "USB HOST 2" : "USB HOST 1");
        portDevices[port] = device;
    }
    return portDevices[port];
}

struct Attachment {
    int slot;
    bool attach;
    std::string manufacturer, product, serial;
    uint16_t vid, pid;
};
static std::vector<Attachment> attachments; /* under inLock, applied by the poll */

void hostUsbHostAttach(int slot, const char *manufacturer, const char *product,
                       const char *serial, uint16_t vid, uint16_t pid)
{
    if (slot < 0 || slot > 1) {
        return;
    }
    std::lock_guard<std::mutex> guard(inLock);
    attachments.push_back({ slot, true, manufacturer ? manufacturer : "",
                            product ? product : "", serial ? serial : "", vid, pid });
}

void hostUsbHostDetach(int slot)
{
    if (slot < 0 || slot > 1) {
        return;
    }
    std::lock_guard<std::mutex> guard(inLock);
    attachments.push_back({ slot, false, "", "", "", 0, 0 });
}

void hostUsbHostIn(int slot, int cable, const uint8_t *bytes, size_t length)
{
    if (slot < 0 || slot > 1 || cable < 0 || cable > 15) {
        return;
    }
    std::vector<uint32_t> packets;
    std::lock_guard<std::mutex> guard(inLock);
    for (size_t i = 0; i < length; i++) {
        packetize(hostPacketizers[slot][cable], (uint8_t)cable, bytes[i], packets);
    }
    for (uint32_t p : packets) {
        if (!hostDevices[slot]->hostReceive(p)) {
            break; /* the device's queue is full: dropped */
        }
    }
}

void hostMidiStart(void)
{
    /* the computer reads the USB device's MIDI from the start */
    usb_host_set_consumer(1);
}

void hostMidiIn(int port, const uint8_t *bytes, size_t length)
{
    if (port >= 0 && port < 3) {
        std::vector<uint32_t> packets;
        std::lock_guard<std::mutex> guard(inLock);
        for (size_t i = 0; i < length; i++) {
            packetize(packetizers[port], (uint8_t)port, bytes[i], packets);
        }
        if (!packets.empty()) {
            usb_host_receive(packets.data(), packets.size());
        }
    } else if (port == 3) {
        Serial1.hostReceive(bytes, length);
    } else if (port == 4) {
        Serial2.hostReceive(bytes, length);
    }
}

static int countOf(uint8_t cin)
{
    switch (cin) {
        case 0x2:
        case 0xC:
        case 0xD:
        case 0x6:
            return 2;
        case 0x5:
        case 0xF:
            return 1;
        case 0x3:
        case 0x4:
        case 0x7:
        case 0x8:
        case 0x9:
        case 0xA:
        case 0xB:
        case 0xE:
            return 3;
        default:
            return 0;
    }
}

void hostMidiPoll(HostMidiSink sink)
{
    /* devices plugged in and out: on the firmware thread, which reads
     * their state (scanUSBHost) */
    {
        std::lock_guard<std::mutex> guard(inLock);
        for (const Attachment &a : attachments) {
            hostDevices[a.slot]->hostSetConnected(a.attach, a.manufacturer.c_str(),
                                                  a.product.c_str(), a.serial.c_str(), a.vid,
                                                  a.pid);
        }
        attachments.clear();
    }
    hostMidiPollOutput(sink);
}

void hostMidiPollOutput(HostMidiSink sink)
{
    outputSink = sink;
    struct Polling {
        bool was;
        Polling() : was(polling) { polling = true; }
        ~Polling() { polling = was; }
    } guard;
    for (int slot = 0; slot < 2; slot++) {
        uint32_t packets[256];
        size_t n;
        while ((n = hostDevices[slot]->hostTakeTransmitted(packets, 256)) > 0) {
            for (size_t i = 0; i < n; i++) {
                uint32_t p = packets[i];
                uint8_t cable = (p >> 4) & 0x0F;
                uint8_t b[3] = { (uint8_t)(p >> 8), (uint8_t)(p >> 16), (uint8_t)(p >> 24) };
                int count = countOf(p & 0x0F);
                for (int j = 0; j < count; j++) {
                    assemble(hostAssemblers[slot][cable], b[j], 5 + slot, sink, cable);
                }
            }
        }
    }
    for (int port = 0; port < 2; port++) {
        if (!portDevices[port]) {
            continue;
        }
        uint32_t packets[256];
        uint8_t owners[256];
        size_t n;
        while ((n = portDevices[port]->hostTakeTransmitted(packets, 256, owners)) > 0) {
            for (size_t i = 0; i < n; i++) {
                uint32_t p = packets[i];
                uint8_t b[3] = { (uint8_t)(p >> 8), (uint8_t)(p >> 16), (uint8_t)(p >> 24) };
                int count = countOf(p & 0x0F);
                for (int j = 0; j < count; j++) {
                    assemble(portAssemblers[port], b[j], hostMidiHostOut1 + port, sink, 0,
                             owners[i]);
                }
            }
        }
    }

    /* the USB start of frame: the Teensy's USB interrupt sends a partly
     * filled MIDI packet every millisecond (usb_dev.c) */
    static uint32_t lastFrame = 0;
    if (micros() - lastFrame >= 1000) {
        lastFrame = micros();
        usb_midi_flush_output();
    }

    uint32_t packets[256];
    uint8_t owners[256];
    size_t n;
    while ((n = usb_host_take_transmitted(packets, owners, 256)) > 0) {
        for (size_t i = 0; i < n; i++) {
            uint32_t p = packets[i];
            uint8_t cable = (p >> 4) & 0x0F;
            uint8_t cin = p & 0x0F;
            uint8_t b[3] = { (uint8_t)(p >> 8), (uint8_t)(p >> 16), (uint8_t)(p >> 24) };
            int count = countOf(cin);
            if (cable < 3) {
                for (int j = 0; j < count; j++) {
                    assemble(assemblers[cable], b[j], cable, sink, 0, owners[i]);
                }
            }
        }
    }
    uint8_t bytes[256];
    Uart *uarts[2] = { &Serial1, &Serial2 };
    for (int u = 0; u < 2; u++) {
        while ((n = uarts[u]->hostTakeTransmitted(bytes, sizeof bytes, owners)) > 0) {
            for (size_t i = 0; i < n; i++) {
                assemble(assemblers[3 + u], bytes[i], 3 + u, sink, 0, owners[i]);
            }
        }
    }
}

const char *hostMidiPortName(int port)
{
    static const char *const names[] = { "port1", "port2", "ctrl",     "din1",    "din2",
                                         "host1", "host2", "usbhost1", "usbhost2" };
    return port >= 0 && port < 9 ? names[port] : "?";
}

/* --- the modulation engine's timed notes (luaPattern.h) --- */

#include "luaPattern.h"
#include "luaMidi.h"

/* luaModulation.cpp's (docs/mpe-plan.md A6) */
extern int (*modulationSendExpressionAll)(uint8_t tag, uint8_t kind, float value,
                                          uint64_t micros64);
extern uint64_t (*modulationNotesOut)(void);
extern int (*modulationSendExpressionTo)(uint32_t id, uint8_t kind, float value, uint64_t micros64,
                                         uint16_t key, uint32_t rev);

namespace
{

bool timedOutput(uint8_t tag)
{
    bool (*check)(int) = hostMidiTimedCheck;
    return outputSink && check && check(tag);
}

/* a whole message, stamped, straight to the sink (not through the USB and
 * UART buffers, which would lose its time): as the firmware's interface and
 * port would have it go out (the sink's port numbers, its owner's tag) */
bool sendAt(uint8_t tag, MidiInterface::Type interface, uint8_t port, const uint8_t *bytes,
            uint8_t length, uint64_t micros64, double beats, uint32_t gen)
{
    if (!outputSink || port > 2) {
        return false;
    }
    int sinkPort;
    switch (interface) {
        case MidiInterface::Type::MidiUsbDev:
            sinkPort = port;
            break;
        case MidiInterface::Type::MidiIo:
            if (port > 1) {
                return false;
            }
            sinkPort = 3 + port;
            break;
        case MidiInterface::Type::MidiUsbHost:
            if (port > 1) {
                return false;
            }
            sinkPort = hostMidiHostOut1 + port;
            break;
        default:
            return false;
    }
    sinkTime = hostMonotonicFromMicros(micros64);
    sinkBeats = gen ? beats : -1;
    sinkGen = gen;
    toSink(outputSink, sinkPort, 0, bytes, length, tag, &midiSendNote);
    sinkTime = 0;
    sinkBeats = -1;
    sinkGen = 0;
    return true;
}

uint32_t timedPeriod(uint8_t tag)
{
    uint32_t (*period)(int) = hostMidiTimedPeriodUs;
    return period ? period(tag) : 0;
}

/* the MIDI horizon of the context with tag (us; 0: none, the output
 * timer): a timed output with a period known, the option not -1 */
uint32_t aheadHorizon(uint8_t tag)
{
    const int option = hostMidiHorizonOption();
    if (option < 0 || !timedOutput(tag)) {
        return 0;
    }
    const uint32_t period = timedPeriod(tag);
    if (period == 0) {
        return 0;
    }
    return option > 0 ? (uint32_t)option : period + 2000;
}

/* a message made ahead: stamped as a pattern's, and its target's key and
 * revision with it (the host keeps such messages apart and drops those a
 * revision voided) */
bool aheadSend(uint8_t tag, MidiInterface::Type interface, uint8_t port, const uint8_t *bytes,
               uint8_t length, uint64_t micros64, uint16_t key, uint32_t rev)
{
    sinkAhead = midiAheadWord(key, rev);
    const bool sent = sendAt(tag, interface, port, bytes, length, micros64, -1, 0);
    sinkAhead = 0;
    return sent;
}

uint32_t aheadRevise(uint16_t key, uint64_t fromMicros64)
{
    return hostMidiAheadRevise(key, hostMonotonicFromMicros(fromMicros64));
}

uint32_t aheadRevision(uint16_t key)
{
    return hostMidiAheadRevision(key);
}

struct TimedHooks {
    TimedHooks()
    {
        patternTimedOutput = timedOutput;
        patternSendAt = sendAt;
        patternOutputPeriodUs = timedPeriod;
        midiAheadHorizonUs = aheadHorizon;
        midiAheadSend = aheadSend;
        midiAheadRevise = aheadRevise;
        midiAheadRevision = aheadRevision;
        midiNoteSentHook = notePending;
        patternNewNoteId = hostNoteIdOut;
        patternSendExpression = hostNoteExpression;
        modulationSendExpressionAll = hostNoteExpressionAll;
        modulationSendExpressionTo = hostNoteExpressionTo;
        modulationNotesOut = [] { return noteStats.notesOut; };
    }
} timedHooks;

} // namespace
