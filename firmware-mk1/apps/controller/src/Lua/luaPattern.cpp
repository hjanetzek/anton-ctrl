/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*
* This product includes software developed by the
* Electra One Project (http://electra.one/).
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.
*/

/**
 * @file luaPattern.cpp
 *
 * @brief Note patterns, played by the modulation engine. See luaPattern.h
 *        and docs/patterns.md.
 *
 * Two halves, as the rest of the engine:
 *
 * - the interrupt (pattern_tick, from modulation_tick every 250 us): for
 *   each pattern, the steps whose onset comes within the horizon are made
 *   into events (note ons and offs with their times, from the transport's
 *   position: the step's beat, swing and micro timing, mapped to a time
 *   through the last clock pulse and its length), in step order; the
 *   events that are due are sent, in time order. Probability is drawn from
 *   a hash of the seed and the step's number since the transport's origin,
 *   so a seed plays the same at the same place. No Lua, no allocation.
 *   With the host's timed output (patternTimedOutput: the library's JACK
 *   client) the events go up to LookaheadUs early, stamped with their
 *   time, and the client places them at their frame: a stall of the
 *   firmware thread shorter than that moves nothing. Without it (the unit,
 *   the standalone's ALSA, a source without JACK) each goes when due.
 * - the main loop (pattern_run): the onStep callbacks; the Lua API, whose
 *   changes are made with interrupts masked.
 *
 * Every note on sent is remembered (sounding, a bit a note) until its note
 * off is sent: at its gate's end, or at once (after whatever was sent
 * ahead) when the pattern stops, is muted or removed, the transport stops,
 * the context is suspended or ends, All Notes Off comes on its channel, its
 * channel or output changes, or the step that played it is edited away. A
 * note on for a note the context's patterns already sound on that channel
 * sends its note off first.
 *
 * Fixed tables: 64 patterns for every context together, 16 a context, 64
 * steps each, 1024 events waiting.
 */

#include "luaPattern.h"
#include "luaContext.h"
#include "luaExtension.h"
#include "luaPaint.h"
#include "luaSchedule.h"
#include "luaTransport.h"
#include "luaTransportState.h"
#include "ContextState.h"
#include "HeldNotes.h"
#include "PresetContexts.h"
#include "MidiOutput.h"
#include "MidiOwner.h"
#include "System.h"
#ifdef ANTON_HOST
#include "luaMidi.h"
#endif

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>

bool (*patternTimedOutput)(uint8_t tag) = nullptr;
uint32_t (*patternOutputPeriodUs)(uint8_t tag) = nullptr;
bool (*patternSendAt)(uint8_t tag,
                      MidiInterface::Type interface,
                      uint8_t port,
                      const uint8_t *bytes,
                      uint8_t length,
                      uint64_t micros64,
                      double beats,
                      uint32_t gen) = nullptr;
uint32_t (*patternNewNoteId)(void) = nullptr;
bool (*patternSendExpression)(uint8_t tag,
                              uint32_t id,
                              uint8_t kind,
                              float value,
                              uint64_t micros64) = nullptr;

namespace
{
    constexpr uint8_t MaxPatterns = 64;
    constexpr uint8_t MaxPerContext = 16;
    constexpr uint8_t MaxSteps = 64;
    constexpr size_t MaxEvents = 1024;
    /* with the timed output: how far ahead the notes go out (the longest
     * stall of the firmware thread they ride out, with the JACK period's
     * own slack: 12-30 ms measured while presets load) */
    constexpr uint32_t LookaheadUs = 30000;
    /* how far past the last clock pulse the main loop has taken in the
     * steps are made: the pulses are taken in by the main loop, which a
     * script or a preset's load holds up while the engine's interrupt runs
     * on; a clock that stops for good stops the steps after these */
    constexpr double HoldPulses = 6;
    /* without it: how far ahead the steps are made into events (they are
     * sent when due) */
    constexpr uint32_t AheadUs = 2000;
    /* on the host's transport (transport_hostAnchor): how far past the
     * latest position it gave the steps are made (one that stops coming,
     * a server gone, makes no more after this) */
    constexpr uint32_t PredictUs = 250000;
    /* a note made more than half a step after its time is not played */
    constexpr double SkipLateSteps = 0.5;
    constexpr const char *MetaName = "Pattern";

    /* a step's expression (docs/mpe-plan.md A6): per kind (pitch, pressure,
     * timbre) a value at the note's start (one point) or a curve over the
     * note (2-4 points spread evenly from its start to its end, linear
     * between); pitch in hundredths of a semitone, the others in 1/10000 */
    constexpr uint8_t ExprKinds = 3;
    constexpr uint8_t MaxExprPoints = 4;
    /* a curve's samples: one every this long at least, at most this many */
    constexpr double ExprSampleUs = 10000;
    constexpr uint8_t MaxExprSamples = 16;
    const char *const ExprNames[ExprKinds] = { "pitch", "pressure", "timbre" };

    struct Step {
        uint8_t note = 60;
        uint8_t velocity = 100;
        bool active = false;
        bool tie = false;
        uint8_t ratchet = 1;
        float gate = 0.5f;
        float probability = 1.0f;
        float offset = 0; /* micro timing, in steps (-0.5 .. 0.5) */
        uint8_t exprPoints[ExprKinds] = { 0, 0, 0 };
        int16_t expr[ExprKinds][MaxExprPoints] = {};
        /* the note its notes are made from (the host's note id: the arp
         * generator's held note, a script's; docs/note-ids-plan.md N2), 0:
         * the pattern's parent */
        uint32_t parent = 0;
        /* (API 27) the parent's expressions its notes take live (the
         * host's audio thread: MidiOwner.h MidiNoteMeta::follow's bits),
         * 0xFF: the pattern's; and the part of them, < 0: the pattern's */
        uint8_t follow = 0xFF;
        float amount = -1;
        /* its own parent's note ended (pattern_parentEnded): a rest until
         * the step is set again (an arpeggiator's step of a note let go,
         * until the script fills the steps again) */
        bool parentGone = false;
    };

    struct Pattern {
        bool used = false;
        PresetContext *owner = nullptr;
        uint32_t id = 0;
        Step steps[MaxSteps];
        uint8_t length = 16;
        double stepBeats = 0.25;
        float swing = 0;
        uint8_t channel = 1;
        uint8_t interfaceMask = 0x07;
        uint8_t port = 0;
        int8_t transpose = 0;
        int8_t octave = 0;
        bool mute = false;
        bool playing = true;
        uint32_t seed = 1;
        /* the steps' defaults (a step table without them) */
        uint8_t note = 60;
        uint8_t velocity = 100;
        float gate = 0.5f;
        /* the note its notes are made from (a held note's id that triggered
         * or transposed it: docs/note-ids-plan.md N2), 0 none; a step's own
         * comes first */
        uint32_t parent = 0;
        /* (API 27) the parent's expressions its notes take live (a step's
         * own first), the part of them */
        uint8_t follow = 0;
        float amount = 1.0f;
        /* (API 27) free running: steps a second from its start, not the
         * transport (0: the transport); its line (the interrupt's): at
         * freeAtUs it is at freeBeats */
        double rate = 0;
        uint64_t freeAtUs = 0;
        double freeBeats = 0;
        /* the interrupt's */
        bool synced = false;
        bool fromEpoch = false;
        uint32_t epoch = 0;
        /* on the host's transport: its generation last seen (0: none yet),
         * and whether the pattern plays by it (else by the clock pulses) */
        uint32_t hostGen = 0;
        bool anchored = false;
        int64_t nextStep = 0;      /* the next step (since beat 0) to make */
        double floorBeats = 0;     /* no onset before (a roll's start) */
        double lastOnsetBeats = 0; /* the onsets stay in step order */
        int16_t carried = -1;      /* a tied note, its off not made yet */
        int8_t carriedFrom = -1;
        uint32_t sounding[4] = {};
        int8_t soundingStep[128];
        /* the sounding notes' ids (the host's: patternNewNoteId) */
        uint32_t soundingId[128];
        /* the main loop's */
        int onStep = LUA_NOREF;
        int64_t reported = INT64_MIN;
    };

    enum : uint8_t { KindOff = 0, KindOn = 1, KindLegatoOff = 2, KindExpr = 3 };

    struct Event {
        uint64_t us;
        uint32_t seq;
        uint8_t pattern;
        uint8_t kind;
        uint8_t note;
        uint8_t velocity;
        uint8_t channel;
        int8_t step;
        /* a note on's step (since beat 0) and its ratchet (0 the step's
         * onset); -1 for the others */
        int32_t k;
        uint8_t sub;
        /* on the host's transport: its beat and the transport's generation
         * it was made in (the host places it by them); gen 0: none */
        double beats;
        uint32_t gen;
        /* KindExpr: the expression for the note sounding (1-3) and its value */
        uint8_t exprKind;
        float exprValue;
        /* KindOn: the note it is made from (0 none), the parent's
         * expressions it follows and the part (API 27) */
        uint32_t parent;
        uint8_t follow;
        float amount;
    };

    Pattern patterns[MaxPatterns];
    uint32_t lastId = 0;
    Event events[MaxEvents];
    size_t eventCount = 0;
    uint32_t eventSeq = 0;
    /* the timed output's stamps never go back (a client's ring is in time
     * order) */
    uint64_t lastStampUs = 0;

    /* the figures */
    volatile uint64_t notesOn = 0;
    volatile uint64_t notesOff = 0;
    volatile uint64_t droppedEvents = 0;
    volatile uint64_t skippedSteps = 0;
    volatile uint64_t lateNotes = 0;
    volatile uint32_t lateMaxUs = 0;
    volatile uint64_t timedNotes = 0;
    volatile uint64_t exprSent = 0;
    /* note ons with a parent; parents let go as their note ended */
    volatile uint64_t parentNotes = 0;
    uint64_t parentsEnded = 0;
    /* steps not made, and note ons made but not sent dropped, as their
     * step's own parent had ended */
    volatile uint64_t afterParent = 0;
    /* the longest the interrupt went without running (a stall of the
     * firmware thread), since the last stats(true) */
    volatile uint32_t gapMaxUs = 0;
    uint64_t lastTickUs = 0;
    uint64_t stepCalls = 0;
    uint64_t stepErrors = 0;
    uint32_t lastErrorReport = 0;

    struct Handle {
        uint8_t index;
        uint32_t id;
    };

    /* what was sent, for modulation.noteLog() (the tests': when each went,
     * against its time): the newest 512 */
    struct Logged {
        PresetContext *owner;
        uint64_t sentUs;
        uint64_t atUs;
        uint8_t note;
        uint8_t velocity; /* 0: a note off */
        uint8_t channel;
        int8_t step;
        bool timed;
        double beats; /* on the host's transport, else -1 */
    };
    constexpr size_t MaxLogged = 512;
    Logged logged[MaxLogged];
    size_t loggedCount = 0;
    volatile uint64_t loggedLost = 0;

    void logSent(const Pattern &p, uint64_t sent, uint64_t at, uint8_t note, uint8_t velocity, uint8_t channel, int8_t step, bool timed, double beats = -1)
    {
        if (loggedCount == MaxLogged) {
            memmove(&logged[0], &logged[1], sizeof(Logged) * (MaxLogged - 1));
            loggedCount--;
            loggedLost = loggedLost + 1;
        }
        logged[loggedCount++] = { p.owner, sent, at, note, velocity, channel, step, timed, beats };
    }

    /* --- the hash: probability and the generators' randomness --- */

    double hash01(uint32_t seed, int64_t k, uint32_t salt)
    {
        uint64_t z = (uint64_t)k * 0x9E3779B97F4A7C15ull + ((uint64_t)seed << 32)
                     + (uint64_t)salt * 0xD1B54A32D192ED03ull + seed;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        z = z ^ (z >> 31);
        return ((double)(z >> 11) / 9007199254740992.0); /* 0 .. 1 */
    }

    /* --- the notes sounding --- */

    bool isSounding(const Pattern &p, uint8_t note)
    {
        return ((p.sounding[note >> 5] >> (note & 31)) & 1) != 0;
    }

    void setSounding(Pattern &p, uint8_t note, bool on, int8_t step)
    {
        const uint32_t bit = 1u << (note & 31);
        if (on) {
            p.sounding[note >> 5] |= bit;
            p.soundingStep[note] = step;
        } else {
            p.sounding[note >> 5] &= ~bit;
            p.soundingStep[note] = -1;
            p.soundingId[note] = 0;
        }
    }

    bool anySounding(const Pattern &p)
    {
        return ((p.sounding[0] | p.sounding[1] | p.sounding[2] | p.sounding[3]) != 0);
    }

    /* --- the output: interrupts masked or in the interrupt --- */

    bool timedFor(const Pattern &p)
    {
        return (patternTimedOutput && patternSendAt && p.owner
                && patternTimedOutput(contextTag(*p.owner)));
    }

    /* the timed output's period (0: none, or not timed): how long after
     * its stamp a message may still be sent and land on its frame */
    uint32_t periodFor(const Pattern &p, bool timed)
    {
        return ((timed && patternOutputPeriodUs && p.owner) ? patternOutputPeriodUs(contextTag(*p.owner)) : 0);
    }

    /* one message out of every interface of the pattern's output: at once,
     * or stamped (the timed output) */
    void sendRaw(const Pattern &p,
                 MidiMessage::Type type,
                 uint8_t channel,
                 uint8_t note,
                 uint8_t velocity,
                 bool timed,
                 uint64_t stamp,
                 double beats = -1,
                 uint32_t gen = 0,
                 uint32_t parent = 0,
                 uint8_t follow = 0,
                 float amount = 1.0f)
    {
        const uint8_t tag = contextTag(*p.owner);
        MidiOwnerScope owner(tag);
        /* the note's id (the host's): its on and its off carry it; its on
         * the note it is made from ("during the parent's life": no flag) */
        MidiSendNoteScope id(p.soundingId[note & 0x7F], parent, 0, follow, amount);
        const uint8_t mask = (p.interfaceMask == 0) ? 0x07 : p.interfaceMask;
        const uint8_t bytes[3] = { (uint8_t)((uint8_t)type | ((channel - 1) & 0x0F)),
                                   (uint8_t)(note & 0x7F),
                                   (uint8_t)(velocity & 0x7F) };
        for (uint8_t i = 0; i < 3; i++) {
            if (!(mask & (1 << i))) {
                continue;
            }
            const auto interface = (MidiInterface::Type)i;
            if (timed) {
                patternSendAt(tag, interface, p.port, bytes, 3, stamp, beats, gen);
            } else {
                MidiOutput::sendNow(interface, p.port, type, channel, note, velocity);
            }
        }
    }

    uint64_t stampFor(uint64_t us)
    {
        if (us < lastStampUs) {
            us = lastStampUs;
        }
        lastStampUs = us;
        return (us);
    }

    void removeEventAt(size_t i)
    {
        events[i] = events[eventCount - 1];
        eventCount--;
    }

    /* the pattern's events waiting for @p note's off: gone (its off is
     * sent now) */
    void dropOffs(uint8_t index, uint8_t note)
    {
        for (size_t i = 0; i < eventCount;) {
            const Event &e = events[i];
            if ((e.pattern == index) && (e.note == note) && (e.kind != KindOn)) {
                removeEventAt(i);
            } else {
                i++;
            }
        }
    }

    void noteOff(uint8_t index, uint8_t note, uint64_t now, bool timed)
    {
        Pattern &p = patterns[index];
        if (!isSounding(p, note)) {
            return;
        }
        const uint64_t stamp = timed ? stampFor(now) : now;
        sendRaw(p, MidiMessage::Type::NoteOff, p.channel, note, 0, timed, stamp);
        logSent(p, stamp, now, note, 0, p.channel, p.soundingStep[note], timed);
        setSounding(p, note, false, -1);
        notesOff = notesOff + 1;
    }

    /* every note of the pattern off now (after what went ahead), its
     * waiting events dropped, a tied note ended */
    void flush(uint8_t index, uint64_t now)
    {
        Pattern &p = patterns[index];
        for (size_t i = 0; i < eventCount;) {
            if (events[i].pattern == index) {
                removeEventAt(i);
            } else {
                i++;
            }
        }
        p.carried = -1;
        p.carriedFrom = -1;
        if (!anySounding(p)) {
            return;
        }
        const bool timed = timedFor(p);
        for (int note = 0; note < 128; note++) {
            if (isSounding(p, (uint8_t)note)) {
                noteOff(index, (uint8_t)note, now, timed);
            }
        }
    }

    /* the notes a step played (a sounding one, its tie) off now: the step
     * was edited away */
    void releaseStep(uint8_t index, int step, uint64_t now)
    {
        Pattern &p = patterns[index];
        if ((p.carried >= 0) && ((step < 0) || (p.carriedFrom == step))) {
            p.carried = -1;
            p.carriedFrom = -1;
        }
        if (!anySounding(p)) {
            return;
        }
        const bool timed = timedFor(p);
        for (int note = 0; note < 128; note++) {
            if (isSounding(p, (uint8_t)note) && ((step < 0) || (p.soundingStep[note] == step))) {
                dropOffs(index, (uint8_t)note);
                noteOff(index, (uint8_t)note, now, timed);
            }
        }
    }

    /* a step that plays something else now (another note, a rest, past
     * the length): what it played ends */
    bool changedAway(const Step &before, const Step &after)
    {
        return (before.active && (!after.active || (before.note != after.note)));
    }

    /* the steps the new data plays otherwise, their notes off now; the
     * others sound on (a knob turned on one step does not cut the rest) */
    void releaseChanged(uint8_t index, const Step *before, uint8_t beforeLength, const Step *after,
                        uint8_t afterLength, uint64_t now)
    {
        for (uint8_t i = 0; i < beforeLength; i++) {
            if ((i >= afterLength) || changedAway(before[i], after[i])) {
                releaseStep(index, i, now);
            }
        }
    }

    void emit(const Event &e, uint64_t now, bool timed)
    {
        Pattern &p = patterns[e.pattern];
        if (!p.used) {
            return;
        }
        if (e.kind == KindExpr) {
            /* a step's expression, for its note while it sounds */
            if (isSounding(p, e.note) && patternSendExpression && p.soundingId[e.note]) {
                patternSendExpression(contextTag(*p.owner), p.soundingId[e.note], e.exprKind,
                                      e.exprValue, timed ? e.us : 0);
                exprSent = exprSent + 1;
            }
            return;
        }
        if (e.kind != KindOn) {
            if (isSounding(p, e.note)) {
                const uint64_t stamp = timed ? stampFor(e.us) : now;
                sendRaw(p, MidiMessage::Type::NoteOff, e.channel, e.note, 0, timed, stamp, e.beats, e.gen);
                logSent(p, stamp, e.us, e.note, 0, e.channel, e.step, timed, e.beats);
                setSounding(p, e.note, false, -1);
                notesOff = notesOff + 1;
            }
            return;
        }
        /* the note sounding already (this pattern, or another of the
         * context's on the channel): its off first, and its own off to
         * come dropped (it would cut this one) */
        for (uint8_t q = 0; q < MaxPatterns; q++) {
            Pattern &other = patterns[q];
            if (other.used && (other.owner == p.owner) && (other.channel == e.channel)
                && (other.port == p.port) && (other.interfaceMask == p.interfaceMask)
                && isSounding(other, e.note)) {
                dropOffs(q, e.note);
                const uint64_t stamp = timed ? stampFor(e.us) : now;
                sendRaw(other, MidiMessage::Type::NoteOff, e.channel, e.note, 0, timed, stamp, e.beats, e.gen);
                logSent(other, stamp, e.us, e.note, 0, e.channel, other.soundingStep[e.note], timed, e.beats);
                setSounding(other, e.note, false, -1);
                notesOff = notesOff + 1;
            }
        }
        const uint64_t stamp = timed ? stampFor(e.us) : 0;
        p.soundingId[e.note] = patternNewNoteId ? patternNewNoteId() : 0;
        sendRaw(p, MidiMessage::Type::NoteOn, e.channel, e.note, e.velocity, timed, stamp, e.beats, e.gen, e.parent,
                e.follow, e.amount);
        logSent(p, timed ? stamp : now, e.us, e.note, e.velocity, e.channel, e.step, timed, e.beats);
        setSounding(p, e.note, true, e.step);
        notesOn = notesOn + 1;
        if (e.parent != 0) {
            parentNotes = parentNotes + 1;
        }
        if (timed) {
            timedNotes = timedNotes + 1;
        }
        /* how late it went: sent after its time (on the timed output after
         * its time and the period: it still lands on its frame when it is
         * late by less than the JACK period it goes out a period after) */
        const uint64_t due = e.us + periodFor(p, timed);
        if (now > due) {
            const uint32_t late = (uint32_t)std::min<uint64_t>(now - due, 0xFFFFFFFFu);
            if (late > lateMaxUs) {
                lateMaxUs = late;
            }
            if (late > 1000) {
                lateNotes = lateNotes + 1;
            }
        }
    }

    /* where makeStep puts its events: the table, or p:render()'s own */
    struct EventSink {
        Event *events;
        size_t *count;
        size_t capacity;
        Pattern *pattern; /* the pattern rendered (not in the table) */
    };
    EventSink tableSink = { events, &eventCount, MaxEvents, nullptr };
    EventSink *sink = &tableSink;

    Pattern &patternOf(uint8_t index)
    {
        return (sink->pattern ? *sink->pattern : patterns[index]);
    }

    Event *addEvent(uint8_t index, uint8_t kind, uint64_t us, uint8_t note, uint8_t velocity, int8_t step, double beats = -1, uint32_t gen = 0)
    {
        const Pattern &p = patternOf(index);
        if (*sink->count >= sink->capacity) {
            droppedEvents = droppedEvents + 1;
            return (nullptr);
        }
        Event &e = sink->events[(*sink->count)++];
        e.us = us;
        e.seq = eventSeq++;
        e.pattern = index;
        e.kind = kind;
        e.note = note;
        e.velocity = velocity;
        e.channel = p.channel;
        e.step = step;
        e.k = -1;
        e.sub = 0;
        e.beats = gen ? beats : -1;
        e.gen = gen;
        e.parent = 0;
        e.follow = 0;
        e.amount = 1.0f;
        e.exprKind = 0;
        e.exprValue = 0;
        return (&e);
    }

    /* --- the transport: beats and times --- */

    /* the transport as a line: at atUs it is at beats, usPerBeat on; from
     * the last clock pulse taken in and its length, or from the host's
     * transport (gen: its generation, 0 for the pulses) */
    struct Timeline {
        uint64_t atUs;
        double beats;
        double usPerBeat;
        uint32_t gen;
        /* a step is late this long after its time (the timed output's
         * period: still on its frame) */
        uint32_t slackUs;
    };

    /* the clock's: from the last clock pulse (as the lock has it, once
     * it has followed two), @p leadUs earlier (the timed output's: two
     * periods, the clock's arrival to the output's frame) */
    Timeline lineOf(const TransportPosition &t, uint32_t leadUs = 0)
    {
        const uint64_t at = (!t.awaitingClock && (t.locked >= 2)) ? t.lockedUs : t.pulseUs;
        return { at - std::min<uint64_t>(at, leadUs), (double)t.pulses / 24.0, 24.0 * (double)t.pulseLengthUs, 0, leadUs / 2 };
    }

    Timeline lineOf(const HostTransportAnchor &a, uint32_t slackUs = 0)
    {
        return { a.atUs, a.beats, 1.0 / a.beatsPerUs, a.gen, slackUs };
    }

    /* an input time (a clock's arrival) on the output's line */
    uint64_t onOutput(uint64_t us, uint32_t leadUs)
    {
        return (us - std::min<uint64_t>(us, leadUs));
    }

    double beatsAt(const Timeline &l, uint64_t us)
    {
        return (l.beats + (double)(int64_t)(us - l.atUs) / l.usPerBeat);
    }

    uint64_t timeAt(const Timeline &l, double beats)
    {
        return ((uint64_t)((int64_t)l.atUs + (int64_t)llround((beats - l.beats) * l.usPerBeat)));
    }

    double swingOf(const Pattern &p, int64_t k)
    {
        return ((k & 1) ? p.swing : 0.0);
    }

    /* the step's onset in beats: its place, swing, micro timing */
    double onsetBeats(const Pattern &p, int64_t k)
    {
        const Step &s = p.steps[(size_t)(((k % p.length) + p.length) % p.length)];
        double b = ((double)k + swingOf(p, k) + s.offset) * p.stepBeats;
        b = std::max(b, p.floorBeats);
        return (std::max(b, p.lastOnsetBeats));
    }

    int clampNote(int note)
    {
        return ((note < 0 || note > 127) ? -1 : note);
    }

    /* a step's expression value at fraction f (0..1) of its note */
    float exprAt(const Step &s, uint8_t kind, double f)
    {
        const uint8_t n = s.exprPoints[kind];
        const double scale = (kind == 0) ? 100.0 : 10000.0;
        if (n <= 1) {
            return ((float)(s.expr[kind][0] / scale));
        }
        const double x = std::max(0.0, std::min(1.0, f)) * (n - 1);
        const int a = std::min((int)x, n - 2);
        const double frac = x - a;
        return ((float)((s.expr[kind][a] * (1 - frac) + s.expr[kind][a + 1] * frac) / scale));
    }

    /* the step's expressions for its note from @p atB to @p endB: a value at
     * the start, a curve sampled over the note (the last sample before its
     * end: its off goes first at one time) */
    void addExpressions(uint8_t index, const Step &s, uint8_t note, int8_t step, double atB, double endB,
                        const Timeline &t)
    {
        for (uint8_t kind = 0; kind < ExprKinds; kind++) {
            const uint8_t n = s.exprPoints[kind];
            if (n == 0) {
                continue;
            }
            uint8_t samples = 1;
            if (n > 1) {
                const double us = std::max(0.0, (endB - atB) * t.usPerBeat);
                samples = (uint8_t)std::max(2.0, std::min((double)MaxExprSamples, floor(us / ExprSampleUs)));
            }
            for (uint8_t j = 0; j < samples; j++) {
                const double f = (samples > 1) ? (double)j / (samples - 1) : 0.0;
                /* spread over [start, end): the last a little before the end */
                const double b = atB + (endB - atB) * ((samples > 1) ? (double)j / samples : 0.0);
                Event *e = addEvent(index, KindExpr, timeAt(t, b), note, 0, step, b, t.gen);
                if (e) {
                    e->exprKind = (uint8_t)(kind + 1);
                    e->exprValue = exprAt(s, kind, f);
                }
            }
        }
    }

    /* step k made into events, each in beats and at its time on the line
     * (on the host's transport the host places it by its beat); @p now
     * what its lateness is measured against */
    void makeStep(uint8_t index, int64_t k, const Timeline &t, uint64_t now)
    {
        Pattern &p = patternOf(index);
        const int8_t i = (int8_t)(((k % p.length) + p.length) % p.length);
        const Step s = p.steps[(size_t)i];
        const double onB = onsetBeats(p, k);
        p.lastOnsetBeats = onB;
        /* the step's length, swung: a long one then a short one */
        const double lengthB = (1.0 + ((k & 1) ? -p.swing : p.swing)) * p.stepBeats;
        const uint64_t on = timeAt(t, onB);
        const double stepUs = std::max(1.0, lengthB * t.usPerBeat);
        /* a millisecond, the shortest note */
        const double msB = 1000.0 / t.usPerBeat;
        const int note = clampNote((int)s.note + p.transpose + 12 * p.octave);
        bool plays = s.active && !p.mute && (note >= 0);
        if (plays && s.parentGone) {
            /* made from a note that has ended: not made */
            plays = false;
            afterParent = afterParent + 1;
        }
        if (plays && (s.probability < 1.0f)) {
            plays = hash01(p.seed, k, 1) < (double)s.probability;
        }
        /* too late to play (a stall longer than half a step): skipped */
        if (plays && (now > on + t.slackUs) && ((double)(now - on - t.slackUs) > SkipLateSteps * stepUs)) {
            plays = false;
            skippedSteps = skippedSteps + 1;
        }
        /* a tied note from the step before: carried on through this step
         * when it plays the same note once, else ended at this onset,
         * after this step's note on (legato) */
        if (p.carried >= 0) {
            const uint8_t carried = (uint8_t)p.carried;
            p.carried = -1;
            p.carriedFrom = -1;
            if (plays && (note == carried) && (s.ratchet <= 1)) {
                if (s.tie) {
                    p.carried = carried;
                    p.carriedFrom = i;
                } else {
                    const double offB = onB + std::max(msB, (double)s.gate * lengthB);
                    addEvent(index, KindOff, timeAt(t, offB), carried, 0, i, offB, t.gen);
                }
                if (!sink->pattern && isSounding(p, carried)) {
                    p.soundingStep[carried] = i;
                }
                return;
            }
            const double legatoB = std::max(onB, p.floorBeats);
            addEvent(index, KindLegatoOff, timeAt(t, legatoB), carried, 0, i, legatoB, t.gen);
        }
        if (!plays) {
            return;
        }
        const uint8_t ratchets = std::max<uint8_t>(1, std::min<uint8_t>(4, s.ratchet));
        const double subB = lengthB / ratchets;
        for (uint8_t r = 0; r < ratchets; r++) {
            const double atB = onB + subB * r;
            Event *e = addEvent(index, KindOn, timeAt(t, atB), (uint8_t)note, s.velocity, i, atB, t.gen);
            if (e) {
                e->k = (int32_t)k;
                e->sub = r;
                /* made from the step's note, else the pattern's; its
                 * expressions followed as the step says, else the
                 * pattern */
                e->parent = s.parent ? s.parent : p.parent;
                e->follow = (s.follow != 0xFF) ? s.follow : p.follow;
                e->amount = (s.amount >= 0) ? s.amount : p.amount;
            }
            double endB = atB + subB;
            if ((r == ratchets - 1) && s.tie) {
                p.carried = (int16_t)note;
                p.carriedFrom = i;
            } else {
                const double offB = atB + std::min(subB, std::max(msB, (double)s.gate * subB));
                addEvent(index, KindOff, timeAt(t, offB), (uint8_t)note, 0, i, offB, t.gen);
                endB = offB;
            }
            addExpressions(index, s, (uint8_t)note, i, atB, endB, t);
        }
    }

    /* where to start: from a roll's start (the position the Start,
     * Continue or Song Position set: the step there plays, late if the
     * message was handled late), or from now (the next step) */
    void resync(Pattern &p, const TransportPosition &t, uint64_t now)
    {
        const double sb = p.stepBeats;
        if (p.fromEpoch) {
            p.floorBeats = t.epochBeats;
            p.nextStep = (int64_t)ceil(t.epochBeats / sb - 1e-9);
        } else {
            /* where the transport is: at most a pulse past the last one
             * taken in (as transport_beatsAt has it) */
            const uint64_t at = std::min(now, t.pulseUs + (uint64_t)t.pulseLengthUs);
            const double b = t.awaitingClock ? (double)t.pulses / 24.0 : beatsAt(lineOf(t), at);
            p.floorBeats = b;
            p.nextStep = (int64_t)floor(b / sb + 1e-9) + 1;
        }
        p.lastOnsetBeats = p.floorBeats;
        p.synced = true;
        p.fromEpoch = false;
    }

    bool earlier(const Event &a, const Event &b);

    void dropOns(uint8_t index)
    {
        for (size_t i = 0; i < eventCount;) {
            if ((events[i].pattern == index) && (events[i].kind == KindOn)) {
                removeEventAt(i);
            } else {
                i++;
            }
        }
    }

    /* the pattern's events due before a new position (a Start, Continue,
     * Stop or Song Position, or the host transport's start, stop or
     * relocation: arrived at epochUs, the last clock before it at
     * epochPulseUs) sent now, in time order: their pulse came first, so
     * they play whenever the interrupt got to them; the note ons after it
     * dropped (made for the old place) */
    void sendBeforeEpoch(uint8_t index, uint64_t epochUs, uint64_t epochPulseUs, uint64_t now, bool timed)
    {
        Event due[64];
        size_t n = 0;
        for (size_t i = 0; i < eventCount;) {
            const Event &e = events[i];
            if ((e.pattern == index) && (n < 64) && ((e.us < epochUs) || (e.us <= epochPulseUs))) {
                due[n++] = e;
                removeEventAt(i);
            } else {
                i++;
            }
        }
        std::sort(due, due + n, earlier);
        for (size_t i = 0; i < n; i++) {
            emit(due[i], now, timed);
        }
        dropOns(index);
    }

    /* the interrupt's part for a pattern on the host's transport (S2): the
     * steps made from its position, predicted ahead, each at the time (and
     * with the beat) the transport reaches it, not from the clock pulses
     * (which come later: through the firmware's input and main loop) */
    void advanceAnchored(uint8_t index, uint64_t now, bool timed, const HostTransportAnchor &a)
    {
        Pattern &p = patterns[index];
        if (!p.anchored) {
            /* from the pulses to the host's transport: from the next step */
            p.anchored = true;
            p.synced = false;
            p.fromEpoch = false;
            dropOns(index);
        }
        if (a.gen != p.hostGen) {
            /* a start, stop or relocation: what was made for the old
             * place does not play, what was due before it does (the host
             * drops the note ons it has for after it); the roll's start
             * plays its step (a pattern that saw no position before: from
             * the next step) */
            const bool seen = p.hostGen != 0;
            p.hostGen = a.gen;
            p.synced = false;
            p.fromEpoch = seen;
            if (seen) {
                sendBeforeEpoch(index, a.genUs, 0, now, timed);
            }
            if (p.carried >= 0) {
                addEvent(index, KindOff, now, (uint8_t)p.carried, 0, p.carriedFrom);
                p.carried = -1;
                p.carriedFrom = -1;
            }
            if (!a.rolling) {
                flush(index, now);
            }
        }
        if (!a.rolling || !p.playing) {
            return;
        }
        const Timeline line = lineOf(a, periodFor(p, timed));
        if (!p.synced) {
            const double sb = p.stepBeats;
            if (p.fromEpoch) {
                p.floorBeats = a.genBeats;
                p.nextStep = (int64_t)ceil(a.genBeats / sb - 1e-9);
            } else {
                const double b = beatsAt(line, now);
                p.floorBeats = b;
                p.nextStep = (int64_t)floor(b / sb + 1e-9) + 1;
            }
            p.lastOnsetBeats = p.floorBeats;
            p.synced = true;
            p.fromEpoch = false;
        }
        /* how far: the lookahead, not far past the latest position */
        const uint64_t ahead = timed ? LookaheadUs : AheadUs;
        const uint64_t until = std::min(now + ahead, a.atUs + PredictUs);
        const double horizon = beatsAt(line, until);
        for (int made = 0; (made < 64) && (onsetBeats(p, p.nextStep) <= horizon); made++) {
            makeStep(index, p.nextStep, line, now);
            p.nextStep++;
        }
    }

    /* (API 27) a free-running pattern's line: at freeAtUs at freeBeats, a
     * step every 1 / rate seconds */
    Timeline freeLine(const Pattern &p, uint32_t slackUs = 0)
    {
        return { p.freeAtUs, p.freeBeats, 1e6 / (p.rate * p.stepBeats), 0, slackUs };
    }

    /* the interrupt's part for a free-running pattern (rate): its steps
     * from its start (step 1 at once), a step every 1 / rate seconds, the
     * transport not looked at */
    void advanceFree(uint8_t index, uint64_t now, bool timed)
    {
        Pattern &p = patterns[index];
        if (!p.playing) {
            return;
        }
        if (!p.synced) {
            p.freeAtUs = now;
            p.freeBeats = 0;
            p.nextStep = 0;
            p.floorBeats = 0;
            p.lastOnsetBeats = 0;
            p.synced = true;
            p.fromEpoch = false;
        }
        const Timeline line = freeLine(p, periodFor(p, timed));
        const uint64_t ahead = timed ? LookaheadUs : AheadUs;
        const double horizon = beatsAt(line, now + ahead);
        for (int made = 0; (made < 64) && (onsetBeats(p, p.nextStep) <= horizon); made++) {
            makeStep(index, p.nextStep, line, now);
            p.nextStep++;
        }
    }

    /* the interrupt's part for one pattern: the steps coming up made.
     * @p catchUpAt (not 0): from the follower, before the position moves
     * on at that time (pattern_beforeEpoch): the steps up to it made, the
     * ones on the last clock and those whose onset comes before it, as the
     * interrupt would have made them had it run in between */
    void advance(uint8_t index, uint64_t now, bool timed, uint64_t catchUpAt = 0)
    {
        Pattern &p = patterns[index];
        PresetContext &context = *p.owner;
        if (context.suspended) {
            if (anySounding(p) || (p.carried >= 0)) {
                flush(index, now);
            }
            p.synced = false;
            return;
        }
        if (p.rate > 0) {
            /* free running (no transport: no catch-up either) */
            if (catchUpAt == 0) {
                advanceFree(index, now, timed);
            }
            return;
        }
        HostTransportAnchor anchor;
        if (transport_hostAnchor(context, anchor)) {
            /* the follower's catch-up is the pulses' (the host's position
             * needs none) */
            if (catchUpAt == 0) {
                advanceAnchored(index, now, timed, anchor);
            }
            return;
        }
        TransportPosition t;
        transport_position(context, t, true);
        /* the clock's arrivals two periods after the frames the timed
         * output puts a note at */
        const uint32_t lead = 2 * periodFor(p, timed);
        if (p.anchored) {
            /* from the host's transport to the pulses: from the next step */
            p.anchored = false;
            p.hostGen = 0;
            p.synced = false;
            p.fromEpoch = false;
            p.epoch = t.epoch;
            dropOns(index);
        }
        if (t.epoch != p.epoch) {
            p.epoch = t.epoch;
            p.synced = false;
            p.fromEpoch = true;
            /* a new place: what was made for the old one does not play,
             * what was due before it does */
            /* the last clock before it: its arrival, or its time as the
             * lock had it (the steps on it were made at that) */
            const uint64_t lastPulse = std::max(t.epochPulseUs, t.epochLockedUs);
            sendBeforeEpoch(index, onOutput(t.epochUs, lead), lastPulse ? onOutput(lastPulse, lead) : 0, now, timed);
            if (p.carried >= 0) {
                addEvent(index, KindOff, now, (uint8_t)p.carried, 0, p.carriedFrom);
                p.carried = -1;
                p.carriedFrom = -1;
            }
            if (!t.rolling) {
                flush(index, now);
            }
        }
        if (!t.rolling || !p.playing || (t.pulseLengthUs <= 0)) {
            return;
        }
        if (!p.synced) {
            resync(p, t, now);
        }
        const Timeline line = lineOf(t, lead);
        if (catchUpAt != 0) {
            /* up to the last clock (while waiting for the first after Start
             * or Continue: the position itself), and the onsets before the
             * new message (at most a pulse on, as the Stop's position);
             * late measured against the last clock's arrival, not against
             * when the main loop got to it */
            const double last = (double)t.pulses / 24.0;
            const double at = t.awaitingClock
                                  ? last
                                  : std::min(beatsAt(line, onOutput(std::max(catchUpAt, t.pulseUs), lead)), (double)(t.pulses + 1) / 24.0);
            auto due = [&](double onB) { return ((onB <= last + 1e-9) || (onB < at - 1e-9)); };
            /* a step made ahead from the clock before (its time a pulse's
             * length after it) whose pulse came earlier than that: its note
             * on moved to its time by the last pulse, before the message
             * (else it would count as after it, and be dropped) */
            for (size_t i = 0; i < eventCount; i++) {
                Event &e = events[i];
                if ((e.pattern == index) && (e.kind == KindOn) && (e.k >= 0) && (e.sub == 0)) {
                    const Step &s = p.steps[(size_t)(((e.k % p.length) + p.length) % p.length)];
                    const double onB = std::max(((double)e.k + swingOf(p, e.k) + s.offset) * p.stepBeats, p.floorBeats);
                    if (due(onB)) {
                        e.us = std::min(e.us, timeAt(line, onB));
                    }
                }
            }
            for (int made = 0; made < 64; made++) {
                if (!due(onsetBeats(p, p.nextStep))) {
                    break;
                }
                makeStep(index, p.nextStep, line, onOutput(t.pulseUs, lead));
                p.nextStep++;
            }
            return;
        }
        /* how far: the lookahead, but not far past the last pulse (a clock
         * that stops holds there): HoldPulses on, or the lead and 20 ms
         * when that is longer (a fast clock) */
        const uint64_t ahead = timed ? LookaheadUs : AheadUs;
        const uint64_t hold = std::max((uint64_t)(HoldPulses * t.pulseLengthUs), (uint64_t)lead + 20000);
        const uint64_t heldAt = onOutput(t.pulseUs + hold, lead);
        const uint64_t until = std::min(now, heldAt) + ahead;
        /* waiting for the first Clock after Start or Continue: the
         * position itself (its step plays now, the next ones wait for the
         * clock) */
        const double horizon = t.awaitingClock ? (double)t.pulses / 24.0 : beatsAt(line, until);
        for (int made = 0; (made < 64) && (onsetBeats(p, p.nextStep) <= horizon); made++) {
            makeStep(index, p.nextStep, line, now);
            p.nextStep++;
        }
    }

    bool earlier(const Event &a, const Event &b)
    {
        if (a.us != b.us) {
            return (a.us < b.us);
        }
        if (a.kind != b.kind) {
            return (a.kind < b.kind);
        }
        return ((int32_t)(a.seq - b.seq) < 0);
    }

    /* the events due (on the timed output: within the lookahead), sent in
     * time order */
    void sendDue(uint64_t now, const bool *timedOf)
    {
        for (int pass = 0; pass < 8; pass++) {
            Event due[64];
            size_t n = 0;
            for (size_t i = 0; (i < eventCount) && (n < 64);) {
                const Event &e = events[i];
                const uint64_t until = now + (timedOf[e.pattern] ? LookaheadUs : 0);
                if (e.us <= until) {
                    due[n++] = e;
                    removeEventAt(i);
                } else {
                    i++;
                }
            }
            if (n == 0) {
                return;
            }
            std::sort(due, due + n, earlier);
            for (size_t i = 0; i < n; i++) {
                emit(due[i], now, timedOf[due[i].pattern]);
            }
        }
    }

    /* --- the Lua side --- */

    Pattern *fromHandle(lua_State *L, int index, uint8_t *slot = nullptr)
    {
        Handle *h = static_cast<Handle *>(luaL_checkudata(L, index, MetaName));
        if (h->index >= MaxPatterns) {
            return (nullptr);
        }
        Pattern &p = patterns[h->index];
        if (!p.used || (p.id != h->id) || (p.owner != &ctx(L))) {
            return (nullptr);
        }
        if (slot) {
            *slot = h->index;
        }
        return (&p);
    }

    double numberField(lua_State *L, int index, const char *key, double low, double high, bool &found)
    {
        lua_getfield(L, index, key);
        found = !lua_isnil(L, -1);
        double v = 0;
        if (found) {
            if (!lua_isnumber(L, -1)) {
                luaL_error(L, "failed: %s must be a number", key);
            }
            v = lua_tonumber(L, -1);
            if (!(v >= low && v <= high)) {
                char text[96];
                snprintf(text, sizeof text, "failed: %s %g is out of range (%g-%g)", key, v, low, high);
                lua_pop(L, 1);
                luaL_error(L, "%s", text);
            }
        }
        lua_pop(L, 1);
        return (v);
    }

    bool optNumber(lua_State *L, int index, const char *key, double &out, double low, double high)
    {
        bool found = false;
        const double v = numberField(L, index, key, low, high, found);
        if (found) {
            out = v;
        }
        return (found);
    }

    /* the first of two names present */
    bool optNumber2(lua_State *L, int index, const char *key, const char *alias, double &out, double low, double high)
    {
        return (optNumber(L, index, key, out, low, high) || optNumber(L, index, alias, out, low, high));
    }

    bool optBoolean(lua_State *L, int index, const char *key, bool &out)
    {
        lua_getfield(L, index, key);
        const bool found = !lua_isnil(L, -1);
        if (found) {
            out = lua_toboolean(L, -1);
        }
        lua_pop(L, 1);
        return (found);
    }

    /* "1/16", "1/8T" (triplet), "1/4." (dotted), "1/1" .. "1/64", or beats */
    double parseDivision(lua_State *L, int index)
    {
        if (lua_type(L, index) == LUA_TNUMBER) {
            const double beats = lua_tonumber(L, index);
            luaL_argcheck(L, beats >= 0.03125 && beats <= 16, 1, "failed: division out of range (0.03125-16 beats)");
            return (beats);
        }
        const char *text = luaL_checkstring(L, index);
        /* the denominator a whole number: "%lf" would take "4." of "1/4."
         * as 4.0, losing the dot */
        double n = 0;
        int d = 0;
        char rest[8] = "";
        /* (the number in the C locale, whatever the host's: luaconf.h) */
        char *after = (char *)text;
        n = anton_lua_str2number(text, &after, 0);
        if ((after == text) || (sscanf(after, "/%d%7s", &d, rest) < 1) || (n <= 0) || (d <= 0)) {
            luaL_error(L, "failed: division: \"1/16\", \"1/8T\", \"1/4.\" or beats");
        }
        double beats = 4.0 * n / d;
        if ((strcmp(rest, "T") == 0) || (strcmp(rest, "t") == 0)) {
            beats *= 2.0 / 3.0;
        } else if (strcmp(rest, ".") == 0) {
            beats *= 1.5;
        } else if (rest[0] != '\0') {
            luaL_error(L, "failed: division: unknown suffix \"%s\"", rest);
        }
        luaL_argcheck(L, beats >= 0.03125 && beats <= 16, 1, "failed: division out of range");
        return (beats);
    }

    /* 0 .. 0.75 of a step, or "NN%" as drum machines give it: 50% is
     * straight, 75% the off-beat half a step late, 87.5% at most */
    float parseSwing(lua_State *L, int index)
    {
        if (lua_type(L, index) == LUA_TSTRING) {
            double percent = 0;
            char sign = 0;
            const char *given = lua_tostring(L, index);
            char *after = (char *)given;
            percent = anton_lua_str2number(given, &after, 0); /* (C locale: luaconf.h) */
            sign = *after;
            if ((after == given) || (sign != '%')
                || (percent < 50) || (percent > 87.5)) {
                luaL_error(L, "failed: swing: 0 .. 0.75, or \"50%%\" .. \"87.5%%\"");
            }
            return ((float)((percent - 50.0) / 50.0 * 1.0));
        }
        const double v = luaL_checknumber(L, index);
        if (!(v >= 0 && v <= 0.75)) {
            char text[80];
            snprintf(text, sizeof text, "failed: swing %g is out of range (0-0.75)", v);
            luaL_error(L, "%s", text);
        }
        return ((float)v);
    }

    struct Defaults {
        uint8_t note;
        uint8_t velocity;
        float gate;
    };

    /* one step's data at @p index: a table, a note number (played),
     * false (a rest). @p fresh: the fields left out are the defaults (else
     * they stay as they are) */
    /* a step's pitch ("bend" too), pressure, timbre: a number (its value at
     * the note's start) or 1-4 numbers (a curve over the note); false: none */
    void readExpressions(lua_State *L, int index, Step &s)
    {
        index = lua_absindex(L, index);
        for (uint8_t kind = 0; kind < ExprKinds; kind++) {
            const char *name = ExprNames[kind];
            lua_getfield(L, index, name);
            if (lua_isnil(L, -1) && (kind == 0)) {
                lua_pop(L, 1);
                lua_getfield(L, index, "bend");
                name = "bend";
            }
            const double lo = (kind == 0) ? -48 : 0;
            const double hi = (kind == 0) ? 48 : 1;
            const double scale = (kind == 0) ? 100.0 : 10000.0;
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                continue;
            }
            if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) {
                s.exprPoints[kind] = 0;
                lua_pop(L, 1);
                continue;
            }
            double values[MaxExprPoints];
            uint8_t n = 0;
            if (lua_type(L, -1) == LUA_TNUMBER) {
                values[n++] = lua_tonumber(L, -1);
            } else if (lua_istable(L, -1)) {
                const lua_Integer count = (lua_Integer)lua_rawlen(L, -1);
                if ((count < 1) || (count > MaxExprPoints)) {
                    luaL_error(L, "failed: a step's %s curve has 1-%d points", name, (int)MaxExprPoints);
                }
                for (lua_Integer j = 1; j <= count; j++) {
                    lua_rawgeti(L, -1, j);
                    if (lua_type(L, -1) != LUA_TNUMBER) {
                        luaL_error(L, "failed: a step's %s curve is numbers", name);
                    }
                    values[n++] = lua_tonumber(L, -1);
                    lua_pop(L, 1);
                }
            } else {
                luaL_error(L, "failed: a step's %s is a number or a curve {a, b, ...}", name);
            }
            for (uint8_t j = 0; j < n; j++) {
                if ((values[j] < lo) || (values[j] > hi)) {
                    luaL_error(L, "failed: %s %f is out of range %f .. %f", name, values[j], lo, hi);
                }
                s.expr[kind][j] = (int16_t)lround(values[j] * scale);
            }
            s.exprPoints[kind] = n;
            lua_pop(L, 1);
        }
    }

    /* parent = a note's id (0 or false: none) */
    void readParent(lua_State *L, int index, uint32_t &parent)
    {
        lua_getfield(L, index, "parent");
        if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) {
            parent = 0;
        } else if (!lua_isnil(L, -1)) {
            if (!lua_isinteger(L, -1)) {
                luaL_error(L, "failed: parent is a note's id (or false)");
            }
            const lua_Integer id = lua_tointeger(L, -1);
            if ((id < 0) || (id > 0x7FFFFFFF)) {
                luaL_error(L, "failed: parent %d is not a note's id", (int)id);
            }
            parent = (uint32_t)id;
        }
        lua_pop(L, 1);
    }

    /* (API 27) follow = true | false | {"pitch", "pressure", "timbre"},
     * amount = 0..1: into follow (the bits) and amount when given */
    void readFollow(lua_State *L, int index, uint8_t &follow, float &amount)
    {
        index = lua_absindex(L, index);
        lua_getfield(L, index, "follow");
        if (!lua_isnil(L, -1)) {
#ifdef ANTON_HOST
            follow = midi_followMask(L, -1, "failed");
#else
            follow = 0;
#endif
        }
        lua_pop(L, 1);
        double v;
        if (optNumber(L, index, "amount", v, 0, 1)) {
            amount = (float)v;
        }
    }

    void readStep(lua_State *L, int index, Step &s, const Defaults &d, bool fresh)
    {
        index = lua_absindex(L, index);
        /* (set again: it plays) */
        s.parentGone = false;
        if (fresh) {
            s = Step();
            s.note = d.note;
            s.velocity = d.velocity;
            s.gate = d.gate;
        }
        if (lua_isboolean(L, index)) {
            s.active = lua_toboolean(L, index);
            return;
        }
        if (lua_type(L, index) == LUA_TNUMBER) {
            const lua_Integer note = lua_tointeger(L, index);
            if ((note < 0) || (note > 127)) {
                luaL_error(L, "failed: a step's note must be 0-127");
            }
            s.note = (uint8_t)note;
            s.active = true;
            return;
        }
        if (!lua_istable(L, index)) {
            luaL_error(L, "failed: a step is a table, a note number or false");
        }
        double v;
        bool activeGiven = false;
        if (optNumber(L, index, "note", v, 0, 127)) {
            s.note = (uint8_t)v;
            s.active = true;
        }
        if (optNumber2(L, index, "velocity", "vel", v, 0, 127)) {
            s.velocity = (uint8_t)v;
        }
        if (optNumber(L, index, "gate", v, 0, 1)) {
            s.gate = (float)v;
        }
        if (optNumber2(L, index, "probability", "prob", v, 0, 1)) {
            s.probability = (float)v;
        }
        if (optNumber(L, index, "ratchet", v, 1, 4)) {
            s.ratchet = (uint8_t)v;
        }
        if (optNumber(L, index, "offset", v, -0.5, 0.5)) {
            s.offset = (float)v;
        }
        optBoolean(L, index, "tie", s.tie);
        readParent(L, index, s.parent);
        readFollow(L, index, s.follow, s.amount);
        readExpressions(L, index, s);
        activeGiven = optBoolean(L, index, "active", s.active);
        if (fresh && !activeGiven) {
            /* a table in a pattern's data plays unless it says not to */
            s.active = true;
        }
        if (s.velocity == 0) {
            s.active = activeGiven ? s.active : false;
        }
    }

    /* a dense array of steps at @p index into @p into: the count read */
    int readSteps(lua_State *L, int index, Step *into, const Defaults &d)
    {
        index = lua_absindex(L, index);
        const lua_Integer n = (lua_Integer)lua_rawlen(L, index);
        if (n > MaxSteps) {
            luaL_error(L, "failed: at most %d steps", (int)MaxSteps);
        }
        for (lua_Integer i = 1; i <= n; i++) {
            lua_rawgeti(L, index, i);
            if (lua_isnil(L, -1)) {
                into[i - 1] = Step();
                into[i - 1].note = d.note;
                into[i - 1].velocity = d.velocity;
                into[i - 1].gate = d.gate;
            } else {
                readStep(L, -1, into[i - 1], d, true);
            }
            lua_pop(L, 1);
        }
        return ((int)n);
    }

    /* the output: device = id, or target = {device = id} or {port = 0|1,
     * interface = MIDI_IO|USB_DEV|USB_HOST|nil (all)} */
    void readOutput(lua_State *L, int index, PresetContext &context, Pattern &p, bool &channelGiven)
    {
        int device = -1;
        lua_getfield(L, index, "device");
        if (!lua_isnil(L, -1)) {
            device = luaLE_checkDeviceId(L, lua_gettop(L));
        }
        lua_pop(L, 1);
        lua_getfield(L, index, "target");
        if (!lua_isnil(L, -1)) {
            if (!lua_istable(L, -1)) {
                luaL_error(L, "failed: target is {device = id} or {port = 0|1 [, interface = ]}");
            }
            const int target = lua_gettop(L);
            lua_getfield(L, target, "device");
            if (!lua_isnil(L, -1)) {
                device = luaLE_checkDeviceId(L, lua_gettop(L));
            }
            lua_pop(L, 1);
            lua_getfield(L, target, "port");
            if (!lua_isnil(L, -1)) {
                const lua_Integer port = luaL_checkinteger(L, -1);
                if ((port < 0) || (port > 1)) {
                    luaL_error(L, "failed: target port is PORT_1 or PORT_2");
                }
                p.port = (uint8_t)port;
                p.interfaceMask = 0x07;
                lua_getfield(L, target, "interface");
                if (!lua_isnil(L, -1)) {
                    const lua_Integer interface = luaL_checkinteger(L, -1);
                    if ((interface < 0) || (interface > 3)) {
                        luaL_error(L, "failed: target interface is MIDI_IO, USB_DEV, USB_HOST or ALL_INTERFACES");
                    }
                    p.interfaceMask = (interface == 3) ? 0x07 : (uint8_t)(1 << interface);
                }
                lua_pop(L, 1);
            } else if (device < 0) {
                luaL_error(L, "failed: target is {device = id} or {port = 0|1 [, interface = ]}");
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        if (device >= 0) {
            if (!context.preset || !context.preset->getDevice((uint8_t)device).isValid()) {
                luaL_error(L, "failed: no device %d in the preset", device);
            }
            const Device &d = context.preset->getDevice((uint8_t)device);
            p.interfaceMask = d.getInterfaceMask();
            p.port = d.getPort();
            if (!channelGiven) {
                p.channel = d.getChannel();
            }
        }
    }

    /* the pattern's options (the constructor's and set{}'s) into @p p:
     * raises before anything is changed (@p p is a copy) */
    void readOptions(lua_State *L, int index, PresetContext &context, Pattern &p)
    {
        double v;
        if (optNumber(L, index, "note", v, 0, 127)) {
            p.note = (uint8_t)v;
        }
        if (optNumber2(L, index, "velocity", "vel", v, 1, 127)) {
            p.velocity = (uint8_t)v;
        }
        if (optNumber(L, index, "gate", v, 0, 1)) {
            p.gate = (float)v;
        }
        const Defaults d = { p.note, p.velocity, p.gate };
        lua_getfield(L, index, "division");
        if (!lua_isnil(L, -1)) {
            p.stepBeats = parseDivision(L, lua_gettop(L));
        }
        lua_pop(L, 1);
        lua_getfield(L, index, "swing");
        if (!lua_isnil(L, -1)) {
            p.swing = parseSwing(L, lua_gettop(L));
        }
        lua_pop(L, 1);
        bool channelGiven = false;
        if (optNumber(L, index, "channel", v, 1, 16)) {
            p.channel = (uint8_t)v;
            channelGiven = true;
        }
        readOutput(L, index, context, p, channelGiven);
        if (optNumber(L, index, "transpose", v, -127, 127)) {
            p.transpose = (int8_t)v;
        }
        if (optNumber(L, index, "octave", v, -10, 10)) {
            p.octave = (int8_t)v;
        }
        optBoolean(L, index, "mute", p.mute);
        optBoolean(L, index, "playing", p.playing);
        readParent(L, index, p.parent);
        readFollow(L, index, p.follow, p.amount);
        lua_getfield(L, index, "rate");
        if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) {
            p.rate = 0;
        } else if (!lua_isnil(L, -1)) {
            const lua_Number r = luaL_checknumber(L, -1);
            if (!(r >= 0.1 && r <= 100)) {
                char text[80];
                snprintf(text, sizeof text, "failed: rate %g is out of range (0.1-100 steps a second)", (double)r);
                luaL_error(L, "%s", text);
            }
            p.rate = r;
        }
        lua_pop(L, 1);
        if (optNumber(L, index, "seed", v, 0, 4294967295.0)) {
            p.seed = (uint32_t)v;
        }
        lua_getfield(L, index, "steps");
        if (lua_istable(L, -1)) {
            Step data[MaxSteps];
            const int n = readSteps(L, -1, data, d);
            if (n < 1) {
                luaL_error(L, "failed: steps takes 1 to %d steps", (int)MaxSteps);
            }
            for (int i = 0; i < n; i++) {
                p.steps[i] = data[i];
            }
            p.length = (uint8_t)n;
        } else if (!lua_isnil(L, -1)) {
            const lua_Number n = luaL_checknumber(L, -1);
            if (!(n >= 1 && n <= MaxSteps) || (n != floor(n))) {
                char text[80];
                snprintf(text, sizeof text, "failed: steps %g is out of range (1-%d)", (double)n, (int)MaxSteps);
                luaL_error(L, "%s", text);
            }
            p.length = (uint8_t)n;
        }
        lua_pop(L, 1);
        /* sparse: { {step = 1, note = 36, ...}, ... } */
        lua_getfield(L, index, "notes");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TTABLE);
            const int list = lua_gettop(L);
            const lua_Integer n = (lua_Integer)lua_rawlen(L, list);
            for (lua_Integer i = 1; i <= n; i++) {
                lua_rawgeti(L, list, i);
                if (!lua_istable(L, -1)) {
                    luaL_error(L, "failed: notes[%d] is a table with step =", (int)i);
                }
                bool found = false;
                const double step = numberField(L, lua_gettop(L), "step", 1, MaxSteps, found);
                if (!found) {
                    luaL_error(L, "failed: notes[%d] has no step", (int)i);
                }
                readStep(L, -1, p.steps[(int)step - 1], d, true);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        lua_getfield(L, index, "onStep");
        if (!lua_isnil(L, -1) && !lua_isfunction(L, -1) && !(lua_isboolean(L, -1) && !lua_toboolean(L, -1))) {
            luaL_error(L, "failed: onStep is a function (or false)");
        }
        lua_pop(L, 1);
    }

    /* the onStep reference: the option's function (or false: none) */
    void takeOnStep(lua_State *L, int index, Pattern &p)
    {
        lua_getfield(L, index, "onStep");
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            return;
        }
        if (p.onStep != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, p.onStep);
            p.onStep = LUA_NOREF;
        }
        if (lua_isfunction(L, -1)) {
            p.onStep = luaL_ref(L, LUA_REGISTRYINDEX);
            return;
        }
        lua_pop(L, 1);
    }

    void pushHandle(lua_State *L, uint8_t index, uint32_t id)
    {
        Handle *h = static_cast<Handle *>(lua_newuserdata(L, sizeof(Handle)));
        h->index = index;
        h->id = id;
        luaL_setmetatable(L, MetaName);
    }

    void freePattern(lua_State *L, uint8_t index)
    {
        Pattern &p = patterns[index];
        const int ref = p.onStep;
        __disable_irq();
        flush(index, transport_micros64(true));
        p.used = false;
        p.onStep = LUA_NOREF;
        __enable_irq();
        if ((ref != LUA_NOREF) && L) {
            luaL_unref(L, LUA_REGISTRYINDEX, ref);
        }
        p.owner = nullptr;
    }

    int modulation_pattern(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "modulation.pattern");
        luaL_checktype(L, 1, LUA_TTABLE);
        PresetContext &context = ctx(L);
        uint8_t own = 0;
        int slot = -1;
        for (uint8_t i = 0; i < MaxPatterns; i++) {
            if (patterns[i].used && (patterns[i].owner == &context)) {
                own++;
            } else if (!patterns[i].used && (slot < 0)) {
                slot = i;
            }
        }
        if ((own >= MaxPerContext) || (slot < 0)) {
            return (luaL_error(L, "failed: too many patterns (%d a preset, %d in all)", (int)MaxPerContext, (int)MaxPatterns));
        }
        static Pattern scratch;
        scratch = Pattern();
        scratch.owner = &context;
        memset(scratch.soundingStep, -1, sizeof scratch.soundingStep);
        readOptions(L, 1, context, scratch);
        TransportPosition t;
        transport_position(context, t);
        scratch.epoch = t.epoch;
        /* on the host's transport: its generation now (a pattern made
         * while it rolls starts at the next step, one made while it stands
         * plays the step a start puts it at) */
        HostTransportAnchor anchor;
        if (transport_hostAnchor(context, anchor)) {
            scratch.hostGen = anchor.gen;
            scratch.anchored = true;
        }
        scratch.synced = false;
        scratch.fromEpoch = false;
        scratch.id = ++lastId;
        scratch.used = true;
        Pattern &p = patterns[slot];
        __disable_irq();
        p = scratch;
        __enable_irq();
        takeOnStep(L, 1, p);
        pushHandle(L, (uint8_t)slot, p.id);
        return (1);
    }

    /* --- the generators --- */

    void pushStep(lua_State *L, int note, int velocity, double gate, uint32_t parent = 0,
                  int follow = -1, double amount = -1)
    {
        lua_createtable(L, 0, 7);
        if (parent != 0) {
            lua_pushinteger(L, (lua_Integer)parent);
            lua_setfield(L, -2, "parent");
        }
#ifdef ANTON_HOST
        if (follow >= 0) {
            midi_pushFollow(L, (uint8_t)follow);
            lua_setfield(L, -2, "follow");
        }
#endif
        if (amount >= 0) {
            lua_pushnumber(L, amount);
            lua_setfield(L, -2, "amount");
        }
        if (note >= 0) {
            lua_pushinteger(L, note);
            lua_setfield(L, -2, "note");
        }
        if (velocity >= 0) {
            lua_pushinteger(L, velocity);
            lua_setfield(L, -2, "velocity");
        }
        if (gate >= 0) {
            lua_pushnumber(L, gate);
            lua_setfield(L, -2, "gate");
        }
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "active");
    }

    int optInt(lua_State *L, int index, const char *key, int fallback, int low, int high)
    {
        double v = fallback;
        optNumber(L, index, key, v, low, high);
        return ((int)v);
    }

    /* Bjorklund: hits as evenly over the steps as they go (E(3, 8) is
     * x..x..x.), rotated right by rotate steps */
    int modulation_euclid(lua_State *L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        const int steps = optInt(L, 1, "steps", 16, 1, MaxSteps);
        const int hits = optInt(L, 1, "hits", 4, 0, steps);
        const int rotate = optInt(L, 1, "rotate", 0, -MaxSteps, MaxSteps);
        const int note = optInt(L, 1, "note", -1, -1, 127);
        const int velocity = optInt(L, 1, "velocity", -1, -1, 127);
        double gate = -1;
        optNumber(L, 1, "gate", gate, 0, 1);
        /* the groups: each a run of bits, merged pairwise */
        uint8_t pattern[MaxSteps] = {};
        if (hits > 0) {
            uint64_t groups[MaxSteps];
            uint8_t lengths[MaxSteps];
            int a = hits, b = steps - hits;
            for (int i = 0; i < a; i++) {
                groups[i] = 1;
                lengths[i] = 1;
            }
            for (int i = 0; i < b; i++) {
                groups[a + i] = 0;
                lengths[a + i] = 1;
            }
            while (b > 1) {
                const int m = std::min(a, b);
                for (int i = 0; i < m; i++) {
                    groups[i] = (groups[i] << lengths[a + i]) | groups[a + i];
                    lengths[i] = (uint8_t)(lengths[i] + lengths[a + i]);
                }
                int rest;
                if (a > b) {
                    /* the a's left over become the b's */
                    rest = a - m;
                    for (int i = 0; i < rest; i++) {
                        groups[m + i] = groups[m + i];
                        lengths[m + i] = lengths[m + i];
                    }
                } else {
                    rest = b - m;
                    for (int i = 0; i < rest; i++) {
                        groups[m + i] = groups[a + m + i];
                        lengths[m + i] = lengths[a + m + i];
                    }
                }
                a = m;
                b = rest;
            }
            int at = 0;
            for (int i = 0; i < a + b; i++) {
                for (int bit = lengths[i] - 1; bit >= 0; bit--) {
                    pattern[at++] = (uint8_t)((groups[i] >> bit) & 1);
                }
            }
        }
        lua_createtable(L, steps, 0);
        for (int i = 0; i < steps; i++) {
            const int from = (((i - rotate) % steps) + steps) % steps;
            if (pattern[from]) {
                pushStep(L, note, velocity, gate);
            } else {
                lua_pushboolean(L, 0);
            }
            lua_rawseti(L, -2, i + 1);
        }
        return (1);
    }

    /* a list of notes at the field notes (or note), into @p out */
    int readNoteList(lua_State *L, int index, uint8_t *out, int capacity)
    {
        int n = 0;
        lua_getfield(L, index, "notes");
        if (lua_istable(L, -1)) {
            const lua_Integer count = (lua_Integer)lua_rawlen(L, -1);
            for (lua_Integer i = 1; (i <= count) && (n < capacity); i++) {
                lua_rawgeti(L, -1, i);
                const lua_Integer note = luaL_checkinteger(L, -1);
                if ((note < 0) || (note > 127)) {
                    luaL_error(L, "failed: notes[%d] must be 0-127", (int)i);
                }
                out[n++] = (uint8_t)note;
                lua_pop(L, 1);
            }
        } else if (!lua_isnil(L, -1)) {
            luaL_error(L, "failed: notes is a list of note numbers");
        }
        lua_pop(L, 1);
        if (n == 0) {
            const int note = optInt(L, index, "note", -1, -1, 127);
            if (note >= 0) {
                out[n++] = (uint8_t)note;
            }
        }
        return (n);
    }

    void readVelocityRange(lua_State *L, int index, int &low, int &high)
    {
        lua_getfield(L, index, "velocity");
        if (lua_istable(L, -1)) {
            lua_rawgeti(L, -1, 1);
            lua_rawgeti(L, -2, 2);
            low = (int)luaL_checkinteger(L, -2);
            high = (int)luaL_checkinteger(L, -1);
            lua_pop(L, 2);
        } else if (!lua_isnil(L, -1)) {
            low = high = (int)luaL_checkinteger(L, -1);
        }
        lua_pop(L, 1);
        if (low > high) {
            std::swap(low, high);
        }
        if ((low < 1) || (high > 127)) {
            luaL_error(L, "failed: velocity must be 1-127");
        }
    }

    /* each step a hit with probability density, its note one of notes and
     * its velocity within the range, all from the seed */
    int modulation_random(lua_State *L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        const int steps = optInt(L, 1, "steps", 16, 1, MaxSteps);
        double density = 0.5;
        optNumber(L, 1, "density", density, 0, 1);
        double seed = 1;
        optNumber(L, 1, "seed", seed, 0, 4294967295.0);
        double gate = -1;
        optNumber(L, 1, "gate", gate, 0, 1);
        uint8_t notes[128];
        const int count = readNoteList(L, 1, notes, 128);
        int low = 100, high = 100;
        bool velocityGiven = false;
        lua_getfield(L, 1, "velocity");
        velocityGiven = !lua_isnil(L, -1);
        lua_pop(L, 1);
        readVelocityRange(L, 1, low, high);
        lua_createtable(L, steps, 0);
        for (int i = 0; i < steps; i++) {
            if (hash01((uint32_t)seed, i, 11) < density) {
                const int note = (count > 0) ? notes[std::min(count - 1, (int)(hash01((uint32_t)seed, i, 12) * count))] : -1;
                const int velocity = velocityGiven ? low + std::min(high - low, (int)(hash01((uint32_t)seed, i, 13) * (high - low + 1))) : -1;
                pushStep(L, note, velocity, gate);
            } else {
                lua_pushboolean(L, 0);
            }
            lua_rawseti(L, -2, i + 1);
        }
        return (1);
    }

    /* the notes held on the preset's input (the order they were pressed),
     * or notes = {...}: up, down, updown, downup, random (shuffled by the
     * seed), order, over octaves */
    int modulation_arp(lua_State *L)
    {
        if (lua_isnoneornil(L, 1)) {
            lua_newtable(L);
            lua_replace(L, 1);
        }
        luaL_checktype(L, 1, LUA_TTABLE);
        const int octaves = optInt(L, 1, "octaves", 1, 1, 4);
        double gate = 0.5;
        optNumber(L, 1, "gate", gate, 0, 1);
        double seed = 1;
        optNumber(L, 1, "seed", seed, 0, 4294967295.0);
        const int channel = optInt(L, 1, "channel", 0, 0, 16);
        int fixedVelocity = optInt(L, 1, "velocity", -1, -1, 127);
        /* (API 27) its steps follow their held notes' expressions: all
         * three by default */
        uint8_t follow = 0x0E;
        float amount = 1.0f;
        readFollow(L, 1, follow, amount);
        lua_getfield(L, 1, "mode");
        const char *mode = lua_isnil(L, -1) ? "up" : luaL_checkstring(L, -1);
        lua_pop(L, 1);
        enum { Up, Down, UpDown, DownUp, Random, Order } kind;
        if (strcmp(mode, "up") == 0) {
            kind = Up;
        } else if (strcmp(mode, "down") == 0) {
            kind = Down;
        } else if (strcmp(mode, "updown") == 0) {
            kind = UpDown;
        } else if (strcmp(mode, "downup") == 0) {
            kind = DownUp;
        } else if (strcmp(mode, "random") == 0) {
            kind = Random;
        } else if (strcmp(mode, "order") == 0) {
            kind = Order;
        } else {
            return (luaL_error(L, "failed: mode is up, down, updown, downup, random or order"));
        }
        uint8_t notes[128];
        uint8_t velocities[128];
        /* the held note each comes from (its id: the steps' parent) */
        uint32_t ids[128];
        int n = readNoteList(L, 1, notes, 128);
        for (int i = 0; i < n; i++) {
            velocities[i] = 100;
            ids[i] = 0;
        }
        if (n == 0) {
            /* the held notes, each number once (the first press of it) */
            const HeldNotes &held = schedule_heldNotes(L);
            for (uint8_t i = 0; (i < held.size()) && (n < 128); i++) {
                const HeldNotes::Note &h = held.at(i);
                if ((channel != 0) && (h.channel != channel)) {
                    continue;
                }
                bool seen = false;
                for (int j = 0; j < n; j++) {
                    seen = seen || (notes[j] == h.note);
                }
                if (!seen) {
                    notes[n] = h.note;
                    velocities[n] = h.velocity;
                    ids[n] = h.id;
                    n++;
                }
            }
        }
        /* the base order */
        int order[128];
        for (int i = 0; i < n; i++) {
            order[i] = i;
        }
        if (kind != Order && kind != Random) {
            std::stable_sort(order, order + n, [&](int a, int b) { return notes[a] < notes[b]; });
        }
        /* over the octaves, upwards */
        int line[512];
        int count = 0;
        for (int o = 0; o < octaves; o++) {
            for (int i = 0; i < n; i++) {
                const int note = notes[order[i]] + 12 * o;
                if (note <= 127) {
                    line[count++] = order[i] | (o << 8);
                }
            }
        }
        auto noteOf = [&](int entry) { return notes[entry & 0xFF] + 12 * (entry >> 8); };
        int out[1024];
        int length = 0;
        switch (kind) {
            case Up:
            case Order:
                for (int i = 0; i < count; i++) {
                    out[length++] = line[i];
                }
                break;
            case Down:
                for (int i = count - 1; i >= 0; i--) {
                    out[length++] = line[i];
                }
                break;
            case UpDown:
                for (int i = 0; i < count; i++) {
                    out[length++] = line[i];
                }
                for (int i = count - 2; i >= 1; i--) {
                    out[length++] = line[i];
                }
                break;
            case DownUp:
                for (int i = count - 1; i >= 0; i--) {
                    out[length++] = line[i];
                }
                for (int i = 1; i < count - 1; i++) {
                    out[length++] = line[i];
                }
                break;
            case Random:
                for (int i = 0; i < count; i++) {
                    out[length++] = line[i];
                }
                for (int i = length - 1; i > 0; i--) {
                    const int j = std::min(i, (int)(hash01((uint32_t)seed, i, 21) * (i + 1)));
                    std::swap(out[i], out[j]);
                }
                break;
        }
        length = std::min(length, (int)MaxSteps);
        lua_createtable(L, length, 0);
        for (int i = 0; i < length; i++) {
            const int velocity = (fixedVelocity >= 0) ? fixedVelocity : velocities[out[i] & 0xFF];
            const uint32_t parent = ids[out[i] & 0xFF];
            pushStep(L, noteOf(out[i]), std::max(1, velocity), gate, parent, parent ? follow : -1,
                     parent ? amount : -1);
            lua_rawseti(L, -2, i + 1);
        }
        return (1);
    }

    double msOf(uint64_t us)
    {
        return ((double)(uint32_t)(us / 1000) + (double)(us % 1000) / 1000.0);
    }

    /* the notes the preset's patterns sent since the last call (the newest
     * 512 of every preset's): {t = when it went, at = its time (ms, the
     * schedule.now() clock), note, velocity (0: off), channel, step,
     * timed}; the second answer, how many were lost (overwritten) */
    int modulation_noteLog(lua_State *L)
    {
        PresetContext *context = &ctx(L);
        static Logged mine[MaxLogged];
        size_t n = 0;
        __disable_irq();
        size_t kept = 0;
        for (size_t i = 0; i < loggedCount; i++) {
            if (logged[i].owner == context) {
                mine[n++] = logged[i];
            } else {
                logged[kept++] = logged[i];
            }
        }
        loggedCount = kept;
        const uint64_t lost = loggedLost;
        __enable_irq();
        lua_createtable(L, (int)n, 0);
        for (size_t i = 0; i < n; i++) {
            const Logged &e = mine[i];
            lua_createtable(L, 0, 7);
            lua_pushnumber(L, msOf(e.sentUs));
            lua_setfield(L, -2, "t");
            lua_pushnumber(L, msOf(e.atUs));
            lua_setfield(L, -2, "at");
            lua_pushinteger(L, e.note);
            lua_setfield(L, -2, "note");
            lua_pushinteger(L, e.velocity);
            lua_setfield(L, -2, "velocity");
            lua_pushinteger(L, e.channel);
            lua_setfield(L, -2, "channel");
            lua_pushinteger(L, e.step + 1);
            lua_setfield(L, -2, "step");
            lua_pushboolean(L, e.timed);
            lua_setfield(L, -2, "timed");
            if (e.beats >= 0) {
                lua_pushnumber(L, e.beats);
                lua_setfield(L, -2, "beat");
            }
            lua_rawseti(L, -2, (lua_Integer)i + 1);
        }
        lua_pushinteger(L, (lua_Integer)lost);
        return (2);
    }

    /* --- the methods --- */

    const Defaults defaultsOf(const Pattern &p)
    {
        return { p.note, p.velocity, p.gate };
    }

    int p_set(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "pattern:set");
        uint8_t index = 0;
        Pattern *p = fromHandle(L, 1, &index);
        luaL_checktype(L, 2, LUA_TTABLE);
        if (!p) {
            lua_pushboolean(L, 0);
            return (1);
        }
        PresetContext &context = ctx(L);
        lua_getfield(L, 2, "step");
        const bool oneStep = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (oneStep) {
            bool found = false;
            const int step = (int)numberField(L, 2, "step", 1, MaxSteps, found);
            Step s = p->steps[step - 1];
            readStep(L, 2, s, defaultsOf(*p), false);
            __disable_irq();
            const Step before = p->steps[step - 1];
            p->steps[step - 1] = s;
            /* a note it played that it plays no more: off now */
            if (changedAway(before, s)) {
                releaseStep(index, step - 1, transport_micros64(true));
            }
            __enable_irq();
            lua_pushboolean(L, 1);
            return (1);
        }
        static Pattern copy;
        copy = *p;
        readOptions(L, 2, context, copy);
        lua_getfield(L, 2, "steps");
        const bool newData = lua_istable(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 2, "notes");
        const bool newNotes = !lua_isnil(L, -1);
        lua_pop(L, 1);
        const uint64_t now = transport_micros64();
        __disable_irq();
        const bool outputChanged = (copy.channel != p->channel) || (copy.port != p->port)
                                   || (copy.interfaceMask != p->interfaceMask);
        const bool muted = copy.mute && !p->mute;
        const bool stopped = !copy.playing && p->playing;
        const bool started = copy.playing && !p->playing;
        const bool regrid = (copy.stepBeats != p->stepBeats) || (copy.swing != p->swing)
                            || ((copy.rate > 0) != (p->rate > 0));
        /* free running, a new rate (or division): on from the next step at
         * the time it was due (the steps made ahead before it stay) */
        const bool retime = (copy.rate > 0) && (p->rate > 0) && p->synced && !started
                            && ((copy.rate != p->rate) || (copy.stepBeats != p->stepBeats))
                            && (copy.swing == p->swing);
        const bool shorter = copy.length < p->length;
        if (outputChanged || muted || stopped) {
            flush(index, now);
        } else if (newData || newNotes || shorter) {
            releaseChanged(index, p->steps, p->length, copy.steps, copy.length, now);
        }
        /* what the interrupt keeps: kept */
        copy.synced = p->synced && (!regrid || retime) && !started;
        copy.fromEpoch = false;
        copy.epoch = p->epoch;
        copy.nextStep = p->nextStep;
        copy.floorBeats = p->floorBeats;
        copy.lastOnsetBeats = p->lastOnsetBeats;
        copy.carried = p->carried;
        copy.carriedFrom = p->carriedFrom;
        memcpy(copy.sounding, p->sounding, sizeof copy.sounding);
        memcpy(copy.soundingStep, p->soundingStep, sizeof copy.soundingStep);
        copy.freeAtUs = p->freeAtUs;
        copy.freeBeats = p->freeBeats;
        if (retime) {
            const double nextB = onsetBeats(*p, p->nextStep);
            uint64_t at = timeAt(freeLine(*p), nextB);
            at = std::max(at, now);
            copy.freeAtUs = at;
            copy.freeBeats = (double)copy.nextStep * copy.stepBeats;
            copy.floorBeats = copy.freeBeats;
            copy.lastOnsetBeats = copy.freeBeats;
        } else if (regrid) {
            dropOns(index);
        }
        *p = copy;
        __enable_irq();
        takeOnStep(L, 2, *p);
        lua_pushboolean(L, 1);
        return (1);
    }

    int p_fill(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "pattern:fill");
        uint8_t index = 0;
        Pattern *p = fromHandle(L, 1, &index);
        luaL_checktype(L, 2, LUA_TTABLE);
        if (!p) {
            lua_pushboolean(L, 0);
            return (1);
        }
        Step data[MaxSteps];
        const int n = readSteps(L, 2, data, defaultsOf(*p));
        static Step after[MaxSteps];
        uint8_t afterLength = p->length;
        memcpy(after, p->steps, sizeof after);
        if (n == 0) {
            for (auto &s : after) {
                s.active = false;
            }
        } else {
            for (int i = 0; i < n; i++) {
                after[i] = data[i];
            }
            afterLength = (uint8_t)n;
        }
        __disable_irq();
        releaseChanged(index, p->steps, p->length, after, afterLength, transport_micros64(true));
        memcpy(p->steps, after, sizeof after);
        p->length = afterLength;
        __enable_irq();
        lua_pushboolean(L, 1);
        return (1);
    }

    int p_clear(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "pattern:clear");
        uint8_t index = 0;
        Pattern *p = fromHandle(L, 1, &index);
        if (!p) {
            lua_pushboolean(L, 0);
            return (1);
        }
        __disable_irq();
        releaseStep(index, -1, transport_micros64(true));
        for (auto &s : p->steps) {
            s = Step();
            s.note = p->note;
            s.velocity = p->velocity;
            s.gate = p->gate;
        }
        __enable_irq();
        lua_pushboolean(L, 1);
        return (1);
    }

    int p_start(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "pattern:start");
        Pattern *p = fromHandle(L, 1);
        if (p) {
            __disable_irq();
            if (!p->playing) {
                p->playing = true;
                p->synced = false;
                p->fromEpoch = false;
            }
            __enable_irq();
        }
        lua_pushboolean(L, p != nullptr);
        return (1);
    }

    int p_stop(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "pattern:stop");
        uint8_t index = 0;
        Pattern *p = fromHandle(L, 1, &index);
        if (p) {
            __disable_irq();
            p->playing = false;
            p->synced = false;
            flush(index, transport_micros64(true));
            __enable_irq();
        }
        lua_pushboolean(L, p != nullptr);
        return (1);
    }

    int p_remove(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "pattern:remove");
        uint8_t index = 0;
        Pattern *p = fromHandle(L, 1, &index);
        if (p) {
            freePattern(L, index);
        }
        lua_pushboolean(L, p != nullptr);
        return (1);
    }

    int p_isPlaying(lua_State *L)
    {
        Pattern *p = fromHandle(L, 1);
        lua_pushboolean(L, p && p->playing);
        return (1);
    }

    /* where the transport the pattern plays by is now: the host's
     * position (what the engine makes its steps from), else the clock's */
    double beatsNow(const PresetContext &context, bool *rolling)
    {
        HostTransportAnchor anchor;
        if (transport_hostAnchor(context, anchor)) {
            if (rolling) {
                *rolling = anchor.rolling;
            }
            if (!anchor.rolling) {
                /* stopped: where it stopped */
                return (anchor.beats);
            }
            return (beatsAt(lineOf(anchor), transport_micros64()));
        }
        return (transport_beatsAt(context, transport_micros64(), rolling, nullptr));
    }

    /* where the pattern is now: a free-running one's own line (rolling
     * while it plays), else the transport's */
    double patternBeatsNow(const Pattern &p, bool *rolling)
    {
        if (p.rate > 0) {
            if (rolling) {
                *rolling = p.playing && p.synced;
            }
            return (p.synced ? beatsAt(freeLine(p), transport_micros64()) : 0.0);
        }
        return (beatsNow(*p.owner, rolling));
    }

    /* the step the transport is at (1-based), the bar (1-based, 4/4) and
     * the beats */
    int p_position(lua_State *L)
    {
        Pattern *p = fromHandle(L, 1);
        if (!p) {
            lua_pushnil(L);
            return (1);
        }
        const double beats = patternBeatsNow(*p, nullptr);
        const int64_t k = (int64_t)floor(beats / p->stepBeats + 1e-9);
        lua_pushinteger(L, (lua_Integer)(((k % p->length) + p->length) % p->length) + 1);
        lua_pushinteger(L, (lua_Integer)floor(beats / 4.0 + 1e-9) + 1);
        lua_pushnumber(L, beats);
        return (3);
    }

    /* the events of steps from .. from + count - 1 (steps since the
     * transport's beat 0, from 0) as the engine would make them on a
     * transport rolling from beat 0 at bpm (120): {beat, note, velocity
     * (0: off), step} in time order. The tests' window on the step logic
     * (probability, ratchets, micro timing, swing, ties, transpose) */
    int p_render(lua_State *L)
    {
        Pattern *p = fromHandle(L, 1);
        const lua_Integer from = luaL_checkinteger(L, 2);
        const lua_Integer count = luaL_checkinteger(L, 3);
        const double bpm = luaL_optnumber(L, 4, 120);
        luaL_argcheck(L, from >= 0 && from < (1ll << 40), 2, "failed: from 0 ..");
        luaL_argcheck(L, count >= 0 && count <= 1024, 3, "failed: count 0-1024");
        luaL_argcheck(L, bpm >= 1 && bpm <= 1000, 4, "failed: bpm 1-1000");
        if (!p) {
            lua_pushnil(L);
            return (1);
        }
        static Pattern copy;
        static Event rendered[4096];
        size_t renderedCount = 0;
        copy = *p;
        copy.carried = -1;
        copy.carriedFrom = -1;
        copy.floorBeats = 0;
        copy.lastOnsetBeats = 0;
        TransportPosition t;
        t.rolling = true;
        t.pulses = 0;
        t.pulseLengthUs = (float)(60000000.0 / (24.0 * bpm));
        constexpr uint64_t base = 1000000000000ull;
        t.pulseUs = base;
        EventSink mine = { rendered, &renderedCount, 4096, &copy };
        sink = &mine;
        const Timeline line = lineOf(t);
        for (lua_Integer k = from; k < from + count; k++) {
            makeStep(0, k, line, 0);
        }
        if (copy.carried >= 0) {
            /* a tie past the end: off at the end */
            addEvent(0, KindOff, timeAt(line, (double)(from + count) * copy.stepBeats), (uint8_t)copy.carried, 0, copy.carriedFrom);
        }
        sink = &tableSink;
        std::stable_sort(rendered, rendered + renderedCount, [](const Event &a, const Event &b) {
            if (a.us != b.us) {
                return (a.us < b.us);
            }
            return (a.kind < b.kind);
        });
        const double beatUs = 60000000.0 / bpm;
        lua_createtable(L, (int)renderedCount, 0);
        for (size_t i = 0; i < renderedCount; i++) {
            const Event &e = rendered[i];
            lua_createtable(L, 0, 4);
            lua_pushnumber(L, (double)(int64_t)(e.us - base) / beatUs);
            lua_setfield(L, -2, "beat");
            lua_pushinteger(L, e.note);
            lua_setfield(L, -2, "note");
            lua_pushinteger(L, (e.kind == KindOn) ? e.velocity : 0);
            lua_setfield(L, -2, "velocity");
            lua_pushinteger(L, e.step + 1);
            lua_setfield(L, -2, "step");
            if ((e.kind == KindOn) && (e.parent != 0)) {
                lua_pushinteger(L, (lua_Integer)e.parent);
                lua_setfield(L, -2, "parent");
            }
            if (e.kind == KindExpr) {
                /* a step's expression for its note: its kind and value */
                lua_pushstring(L, ExprNames[(e.exprKind - 1) % ExprKinds]);
                lua_setfield(L, -2, "expression");
                lua_pushnumber(L, e.exprValue);
                lua_setfield(L, -2, "value");
            }
            lua_rawseti(L, -2, (lua_Integer)i + 1);
        }
        return (1);
    }

    void pushStepTable(lua_State *L, const Step &s)
    {
        lua_createtable(L, 0, 8);
        lua_pushinteger(L, s.note);
        lua_setfield(L, -2, "note");
        lua_pushinteger(L, s.velocity);
        lua_setfield(L, -2, "velocity");
        lua_pushnumber(L, s.gate);
        lua_setfield(L, -2, "gate");
        lua_pushnumber(L, s.probability);
        lua_setfield(L, -2, "probability");
        lua_pushinteger(L, s.ratchet);
        lua_setfield(L, -2, "ratchet");
        lua_pushnumber(L, s.offset);
        lua_setfield(L, -2, "offset");
        lua_pushboolean(L, s.tie);
        lua_setfield(L, -2, "tie");
        lua_pushboolean(L, s.active);
        lua_setfield(L, -2, "active");
        if (s.parent != 0) {
            lua_pushinteger(L, (lua_Integer)s.parent);
            lua_setfield(L, -2, "parent");
        }
#ifdef ANTON_HOST
        if (s.follow != 0xFF) {
            midi_pushFollow(L, s.follow);
            lua_setfield(L, -2, "follow");
        }
#endif
        if (s.amount >= 0) {
            lua_pushnumber(L, s.amount);
            lua_setfield(L, -2, "amount");
        }
        /* its expressions: a value, or the curve's points */
        for (uint8_t kind = 0; kind < ExprKinds; kind++) {
            const uint8_t n = s.exprPoints[kind];
            if (n == 0) {
                continue;
            }
            const double scale = (kind == 0) ? 100.0 : 10000.0;
            if (n == 1) {
                lua_pushnumber(L, s.expr[kind][0] / scale);
            } else {
                lua_createtable(L, n, 0);
                for (uint8_t j = 0; j < n; j++) {
                    lua_pushnumber(L, s.expr[kind][j] / scale);
                    lua_rawseti(L, -2, j + 1);
                }
            }
            lua_setfield(L, -2, ExprNames[kind]);
        }
    }

    int p_get(lua_State *L)
    {
        Pattern *p = fromHandle(L, 1);
        if (!p) {
            lua_pushnil(L);
            return (1);
        }
        if (!lua_isnoneornil(L, 2)) {
            const lua_Integer step = luaL_checkinteger(L, 2);
            luaL_argcheck(L, step >= 1 && step <= MaxSteps, 2, "failed: step 1-64");
            pushStepTable(L, p->steps[step - 1]);
            return (1);
        }
        lua_createtable(L, 0, 16);
        lua_pushinteger(L, p->length);
        lua_setfield(L, -2, "steps");
        lua_pushnumber(L, p->stepBeats);
        lua_setfield(L, -2, "division");
        lua_pushnumber(L, p->swing);
        lua_setfield(L, -2, "swing");
        lua_pushinteger(L, p->channel);
        lua_setfield(L, -2, "channel");
        lua_pushinteger(L, p->port);
        lua_setfield(L, -2, "port");
        lua_pushinteger(L, p->interfaceMask);
        lua_setfield(L, -2, "interfaces");
        lua_pushinteger(L, p->transpose);
        lua_setfield(L, -2, "transpose");
        lua_pushinteger(L, p->octave);
        lua_setfield(L, -2, "octave");
        lua_pushboolean(L, p->mute);
        lua_setfield(L, -2, "mute");
        lua_pushboolean(L, p->playing);
        lua_setfield(L, -2, "playing");
        lua_pushinteger(L, (lua_Integer)p->seed);
        lua_setfield(L, -2, "seed");
        lua_pushinteger(L, p->note);
        lua_setfield(L, -2, "note");
        lua_pushinteger(L, p->velocity);
        lua_setfield(L, -2, "velocity");
        lua_pushnumber(L, p->gate);
        lua_setfield(L, -2, "gate");
        if (p->parent != 0) {
            lua_pushinteger(L, (lua_Integer)p->parent);
            lua_setfield(L, -2, "parent");
        }
#ifdef ANTON_HOST
        midi_pushFollow(L, p->follow);
        lua_setfield(L, -2, "follow");
#endif
        lua_pushnumber(L, p->amount);
        lua_setfield(L, -2, "amount");
        if (p->rate > 0) {
            lua_pushnumber(L, p->rate);
        } else {
            lua_pushboolean(L, 0);
        }
        lua_setfield(L, -2, "rate");
        int sounding = 0;
        for (int n = 0; n < 128; n++) {
            sounding += isSounding(*p, (uint8_t)n) ? 1 : 0;
        }
        lua_pushinteger(L, sounding);
        lua_setfield(L, -2, "sounding");
        lua_createtable(L, p->length, 0);
        for (int i = 0; i < p->length; i++) {
            pushStepTable(L, p->steps[i]);
            lua_rawseti(L, -2, i + 1);
        }
        lua_setfield(L, -2, "data");
        return (1);
    }

    int p_tostring(lua_State *L)
    {
        Pattern *p = fromHandle(L, 1);
        if (!p) {
            lua_pushstring(L, "Pattern (removed)");
        } else {
            lua_pushfstring(L, "Pattern %d steps%s", (int)p->length, p->playing ? "" : " (stopped)");
        }
        return (1);
    }

    const luaL_Reg methods[] = { { "set", p_set },
                                 { "fill", p_fill },
                                 { "clear", p_clear },
                                 { "start", p_start },
                                 { "stop", p_stop },
                                 { "remove", p_remove },
                                 { "isPlaying", p_isPlaying },
                                 { "position", p_position },
                                 { "get", p_get },
                                 { "render", p_render },
                                 { nullptr, nullptr } };

    const luaL_Reg functions[] = { { "pattern", modulation_pattern },
                                   { "euclid", modulation_euclid },
                                   { "random", modulation_random },
                                   { "arp", modulation_arp },
                                   { "noteLog", modulation_noteLog },
                                   { nullptr, nullptr } };
} // namespace

void pattern_beforeEpoch(PresetContext &context, uint64_t atUs)
{
    const uint64_t now = transport_micros64(true);
    for (uint8_t i = 0; i < MaxPatterns; i++) {
        Pattern &p = patterns[i];
        if (p.used && (p.owner == &context)) {
            advance(i, now, timedFor(p), atUs);
        }
    }
}

void pattern_register(lua_State *L)
{
    transportBeforeEpoch = pattern_beforeEpoch;
    if (luaL_newmetatable(L, MetaName)) {
        luaL_newlib(L, methods);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, p_tostring);
        lua_setfield(L, -2, "__tostring");
    }
    lua_pop(L, 1);
    luaL_setfuncs(L, functions, 0);
    lua_pushinteger(L, LookaheadUs / 1000);
    lua_setfield(L, -2, "LOOKAHEAD");
}

void pattern_tick(uint64_t now)
{
    if ((lastTickUs != 0) && (now > lastTickUs)) {
        const uint64_t gap = now - lastTickUs;
        if (gap > gapMaxUs) {
            gapMaxUs = (uint32_t)std::min<uint64_t>(gap, 0xFFFFFFFFu);
        }
    }
    lastTickUs = now;
    bool timedOf[MaxPatterns];
    bool any = false;
    for (uint8_t i = 0; i < MaxPatterns; i++) {
        Pattern &p = patterns[i];
        timedOf[i] = false;
        if (!p.used || !p.owner) {
            continue;
        }
        any = true;
        timedOf[i] = timedFor(p);
        advance(i, now, timedOf[i]);
    }
    if (any || (eventCount > 0)) {
        sendDue(now, timedOf);
    }
}

void pattern_run(void)
{
    const uint32_t nowMs = millis();
    const auto &contexts = presetContexts().all();
    for (uint8_t index = 0; index < MaxPatterns; index++) {
        Pattern &p = patterns[index];
        if (!p.used || (p.onStep == LUA_NOREF) || !p.playing || !p.owner || p.owner->suspended
            || !p.owner->L
            || (std::find(contexts.begin(), contexts.end(), p.owner) == contexts.end())) {
            continue;
        }
        bool rolling = false;
        const double beats = patternBeatsNow(p, &rolling);
        if (!rolling) {
            continue;
        }
        const int64_t k = (int64_t)floor(beats / p.stepBeats + 1e-9);
        if (k == p.reported) {
            continue;
        }
        p.reported = k;
        const uint32_t id = p.id;
        lua_State *L = p.owner->L;
        LuaStackGuard guard(L);
        lua_rawgeti(L, LUA_REGISTRYINDEX, p.onStep);
        if (!lua_isfunction(L, -1)) {
            continue;
        }
        lua_pushinteger(L, (lua_Integer)(((k % p.length) + p.length) % p.length) + 1);
        lua_pushinteger(L, (lua_Integer)floor(beats / 4.0 + 1e-9) + 1);
        stepCalls++;
        if (lua_pcall(L, 2, 0, 0) != LUA_OK) {
            stepErrors++;
            if ((lastErrorReport == 0) || ((nowMs - lastErrorReport) >= 2000)) {
                lastErrorReport = nowMs;
                System::logger.write(LOG_LUA, "pattern onStep: error: %s", lua_tostring(L, -1));
            }
        }
        (void)id;
    }
}

void pattern_reset(PresetContext &context)
{
    for (uint8_t i = 0; i < MaxPatterns; i++) {
        if (patterns[i].used && (patterns[i].owner == &context)) {
            freePattern(context.L, i);
        }
    }
    /* its log: the context's memory may be reused */
    __disable_irq();
    size_t kept = 0;
    for (size_t i = 0; i < loggedCount; i++) {
        if (logged[i].owner != &context) {
            logged[kept++] = logged[i];
        }
    }
    loggedCount = kept;
    __enable_irq();
}

int pattern_removeAll(lua_State *L)
{
    PresetContext &context = ctx(L);
    int removed = 0;
    for (uint8_t i = 0; i < MaxPatterns; i++) {
        if (patterns[i].used && (patterns[i].owner == &context)) {
            freePattern(L, i);
            removed++;
        }
    }
    return (removed);
}

void pattern_onMidi(PresetContext &context,
                    uint8_t channel,
                    MidiMessage::Type type,
                    uint8_t data1,
                    uint8_t data2)
{
    (void)data2;
    if ((type != MidiMessage::Type::ControlChange)
        || !((data1 == 120) || ((data1 >= 123) && (data1 <= 127)))) {
        return;
    }
    const uint64_t now = transport_micros64();
    __disable_irq();
    for (uint8_t i = 0; i < MaxPatterns; i++) {
        Pattern &p = patterns[i];
        if (p.used && (p.owner == &context) && (p.channel == channel)) {
            /* its sounding notes off; the next steps play */
            for (size_t e = 0; e < eventCount;) {
                if ((events[e].pattern == i) && (events[e].kind != KindOn)) {
                    removeEventAt(e);
                } else {
                    e++;
                }
            }
            p.carried = -1;
            p.carriedFrom = -1;
            const bool timed = timedFor(p);
            for (int note = 0; note < 128; note++) {
                if (isSounding(p, (uint8_t)note)) {
                    noteOff(i, (uint8_t)note, now, timed);
                }
            }
            /* the notes made but not sent yet would sound on: not played */
            dropOns(i);
        }
    }
    __enable_irq();
}

void pattern_parentEnded(PresetContext &context, uint32_t id)
{
    if (id == 0) {
        return;
    }
    __disable_irq();
    /* the notes made from a step's own parent and not sent yet: not
     * played (the step's own parent ends its notes; a pattern's parent
     * leaves them playing on without one, below) */
    for (size_t e = 0; e < eventCount;) {
        const auto &ev = events[e];
        const Pattern &p = patterns[ev.pattern];
        if ((ev.kind == KindOn) && (ev.parent == id) && (p.owner == &context) && (ev.step >= 0)
            && (ev.step < MaxSteps) && (p.steps[ev.step].parent == id)) {
            removeEventAt(e);
            afterParent = afterParent + 1;
        } else {
            e++;
        }
    }
    for (Pattern &p : patterns) {
        if (!p.used || (p.owner != &context)) {
            continue;
        }
        if (p.parent == id) {
            p.parent = 0;
            parentsEnded++;
        }
        for (Step &s : p.steps) {
            if (s.parent == id) {
                s.parent = 0;
                /* (its steps from now on not made) */
                s.parentGone = true;
                parentsEnded++;
            }
        }
    }
    /* the notes made and not sent yet: none from it either */
    for (size_t e = 0; e < eventCount; e++) {
        if ((events[e].kind == KindOn) && (events[e].parent == id)
            && (patterns[events[e].pattern].owner == &context)) {
            events[e].parent = 0;
        }
    }
    __enable_irq();
}

void pattern_stats(lua_State *L)
{
    PresetContext &context = ctx(L);
    int own = 0, all = 0, sounding = 0;
    for (const Pattern &p : patterns) {
        if (!p.used) {
            continue;
        }
        all++;
        if (p.owner == &context) {
            own++;
            for (int n = 0; n < 128; n++) {
                sounding += isSounding(p, (uint8_t)n) ? 1 : 0;
            }
        }
    }
    lua_pushinteger(L, own);
    lua_setfield(L, -2, "patterns");
    lua_pushinteger(L, all);
    lua_setfield(L, -2, "allPatterns");
    lua_pushinteger(L, sounding);
    lua_setfield(L, -2, "sounding");
    lua_pushinteger(L, (lua_Integer)notesOn);
    lua_setfield(L, -2, "notes");
    lua_pushinteger(L, (lua_Integer)notesOff);
    lua_setfield(L, -2, "noteOffs");
    lua_pushinteger(L, (lua_Integer)timedNotes);
    lua_setfield(L, -2, "timedNotes");
    lua_pushinteger(L, (lua_Integer)exprSent);
    lua_setfield(L, -2, "expressions");
    lua_pushinteger(L, (lua_Integer)parentNotes);
    lua_setfield(L, -2, "parents");
    lua_pushinteger(L, (lua_Integer)parentsEnded);
    lua_setfield(L, -2, "parentsEnded");
    lua_pushinteger(L, (lua_Integer)afterParent);
    lua_setfield(L, -2, "afterParent");
    lua_pushinteger(L, (lua_Integer)lateMaxUs);
    lua_setfield(L, -2, "lateUs");
    lua_pushinteger(L, (lua_Integer)lateNotes);
    lua_setfield(L, -2, "lateNotes");
    lua_pushinteger(L, (lua_Integer)gapMaxUs);
    lua_setfield(L, -2, "gapUs");
    lua_pushinteger(L, (lua_Integer)skippedSteps);
    lua_setfield(L, -2, "skipped");
    lua_pushinteger(L, (lua_Integer)droppedEvents);
    lua_setfield(L, -2, "droppedEvents");
    lua_pushinteger(L, (lua_Integer)stepErrors);
    lua_setfield(L, -2, "stepErrors");
}

void pattern_resetLate(void)
{
    lateMaxUs = 0;
    gapMaxUs = 0;
}

size_t pattern_describe(char *buffer, size_t size)
{
    int active = 0;
    for (const Pattern &p : patterns) {
        active += p.used ? 1 : 0;
    }
    const int n = snprintf(buffer,
                           size,
                           "\"patterns\":%d,\"notes\":%llu,\"noteOffs\":%llu,\"timedNotes\":%llu,"
                           "\"lateUs\":%lu,\"gapUs\":%lu,\"lateNotes\":%llu,\"skippedSteps\":%llu,"
                           "\"droppedEvents\":%llu,\"expressions\":%llu,\"parents\":%llu,"
                           "\"parentsEnded\":%llu,\"afterParent\":%llu",
                           active,
                           (unsigned long long)notesOn,
                           (unsigned long long)notesOff,
                           (unsigned long long)timedNotes,
                           (unsigned long)lateMaxUs,
                           (unsigned long)gapMaxUs,
                           (unsigned long long)lateNotes,
                           (unsigned long long)skippedSteps,
                           (unsigned long long)droppedEvents,
                           (unsigned long long)exprSent,
                           (unsigned long long)parentNotes,
                           (unsigned long long)parentsEnded,
                           (unsigned long long)afterParent);
    return ((n < 0) ? 0 : std::min((size_t)n, size - 1));
}
