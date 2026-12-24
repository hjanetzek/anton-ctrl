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
 * @file luaModulation.cpp
 *
 * @brief The modulation engine. See luaModulation.h and docs/modulation.md.
 *
 * Two halves, as the MIDI clock has them:
 *
 * - the interrupt (modulation_tick, from runMidiClock every 250 us): on
 *   each millisecond of the grid, every running modulation's value at that
 *   exact time - computed from the time (a phase anchored when the rate
 *   last changed, or the transport's position), so when the interrupt runs
 *   late the values are still the waveform's at their stamps - and its
 *   targets driven: a parameter's MIDI message sent when its value changed
 *   and its output interval has passed (MidiOutput::sendNow, as midi.at's
 *   held messages are; with the host's timed output made ahead to the MIDI
 *   horizon instead, stamped, revised by the events that change it:
 *   docs/native-timing-plan.md T2), a pipe's sample out to the host
 *   (ANTON_HOST). It
 *   reads what the main loop writes with interrupts masked, allocates
 *   nothing and calls no Lua.
 * - the main loop (modulation_run, from the scheduler task): the
 *   parameters' stored values (the base a modulation moves around) read
 *   from the map, the pipes' latest samples to the firmware's own
 *   subscribers (at most 100 a second: their functions are Lua), the Lua
 *   functions of the callback targets (at their low rate).
 *
 * Fixed tables: 64 modulations for every context together, 16 a context,
 * four targets each. A table shape's or a step sequence's points (up to
 * 256) are allocated when Lua sets them, on the main loop.
 */

#include "luaModulation.h"
#include "luaContext.h"
#include "luaExtension.h"
#include "luaPaint.h"
#include "luaPipe.h"
#include "luaPattern.h"
#include "luaMidi.h"
#include "luaTransport.h"
#include "ContextState.h"
#include "ParameterMap.h"
#include "PresetContexts.h"
#include "MidiInterface.h"
#include "MidiOutput.h"
#include "MidiOwner.h"
#include "System.h"

#ifdef ANTON_HOST
/* the host's lane lookahead (host/core/runtime.h): how far ahead of its
 * time each sample of a pipe target is published (us, 0: none), and a
 * generation renewed to have every lane published ahead revised */
uint32_t hostLaneLookaheadUs(void);
uint32_t hostLaneReviseGen(void);
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <new>

/* the host's (docs/mpe-plan.md A6; nullptr on the unit): an expression for
 * every note the context with tag sounds, how many; the notes sent with an
 * id so far (a new note gets the target's value) */
int (*modulationSendExpressionAll)(uint8_t tag, uint8_t kind, float value, uint64_t micros64) = nullptr;
uint64_t (*modulationNotesOut)(void) = nullptr;
/* the host's (API 26): an expression for the note id wherever it sounds or
 * last sounded (its ports, its source's tag), stamped (micros64 not 0: made
 * ahead with the target's key and revision) or at once; how many ports */
int (*modulationSendExpressionTo)(uint32_t id, uint8_t kind, float value, uint64_t micros64,
                                  uint16_t key, uint32_t rev) = nullptr;

namespace
{
    constexpr uint32_t TickUs = 1000; /* the rate: 1 kHz */
    constexpr uint8_t MaxModulations = 64;
    constexpr uint8_t MaxPerContext = 16;
    constexpr uint8_t MaxTargets = 4;
    constexpr uint16_t MaxPoints = 256;
    constexpr size_t MaxPipeName = 31;
    /* the output targets ({output = N}): anton.lv2's four CV outputs */
    constexpr uint8_t MaxOutputs = 4;
    /* a parameter's MIDI out, at most this often by default: JACK and USB
     * take it; on the unit the DIN ports share 31,250 baud */
#ifdef ANTON_HOST
    constexpr float DefaultOutputHz = 200;
#else
    constexpr float DefaultOutputHz = 100;
#endif
    constexpr float MaxOutputHz = 1000;
    /* a pipe's samples to the firmware's own subscribers (Lua functions) */
    constexpr uint32_t LocalPipeIntervalMs = 10;
    /* the callback targets: Lua, so slow */
    constexpr float DefaultCallbackHz = 20;
    constexpr float MaxCallbackHz = 100;
    constexpr const char *MetaName = "Modulation";
    /* the lane lookahead (ANTON_HOST, docs/lane-lookahead-plan.md): at
     * most this far ahead (the host's cap too) */
    constexpr uint32_t MaxLookaheadUs = 100000;
    /* a synced lane made ahead from the transport's predicted position:
     * how far past the latest position given (the host's transport: as
     * the patterns, luaPattern.cpp PredictUs) or the last clock pulse
     * (HoldPulses, at least 20 ms) its samples are made */
    constexpr uint32_t PredictUs = 250000;
    constexpr double HoldPulses = 6;
    /* and how far the prediction may move (a tempo change, a clock's
     * drift) before what was published is revised */
    constexpr double DriftUs = 500;
    /* a MIDI clock is lost when no pulse came for two pulses' length and
     * this much more (the main loop takes the pulses in: its own delays
     * under a preset's load) */
    constexpr double ClockLostSlackUs = 10000;
    /* per-note modulations (API 26, docs/modulation.md "Per-note
     * modulation"): the voices of one (a note each), the per-note
     * modulations at once (their voices' keys of the made-ahead messages:
     * 257 + pool * 16 + voice, after the targets' 1-256), the last sends a
     * voice's target keeps (a revision goes on from the last it keeps) */
    constexpr uint8_t MaxVoices = 16;
    constexpr uint8_t MaxPerNote = 16;
    constexpr uint16_t VoiceKeyBase = 1 + MaxModulations * MaxTargets;
    constexpr uint8_t VoiceSentKept = 4;
    /* a note's values start a tick after its note on's time (a note placed
     * by its beat on the host's transport may land a few frames after the
     * time it was made for: its expression must not come first) */
    constexpr uint32_t PlaceMarginUs = 1000;
    /* the notes the contexts sent (their times: the expression targets
     * made ahead send to the notes sounding at each time), kept 2 s after
     * their off */
    constexpr uint16_t MaxNoteLines = 256;
    constexpr uint64_t NoteLineKeepUs = 2000000;

    enum class Kind : uint8_t { lfo, envelope, steps };
    /* the notes a per-note modulation follows: those that reach its
     * context (and the thru forwards), those it sends, or both */
    enum NotesFollowed : uint8_t { NotesIn = 1, NotesOut = 2, NotesBoth = 3 };
    enum class Shape : uint8_t {
        sine,
        triangle,
        sawUp,
        sawDown,
        square,
        sampleHold,
        smoothRandom,
        table
    };
    enum class TargetKind : uint8_t { none, pipe, parameter, callback, expression };

    struct Target {
        TargetKind kind = TargetKind::none;
        /* pipe */
        int16_t pipeIndex = -1;
        lua_Integer pipeHandle = 0;
        /* an output target ({output = N}): N 1-4 (its pipe "outN"), 0 a
         * plain pipe; outputs 1-2 bipolar (-1..1), 3-4 unipolar (0..1) */
        uint8_t output = 0;
        uint32_t localSamples = 0;
        uint32_t localMs = 0;
        /* parameter: the message, the device's route, the range */
        uint8_t deviceId = 0;
        Message::Type type = Message::Type::cc7;
        uint16_t number = 0;
        uint8_t interfaceMask = 0;
        uint8_t port = 0;
        uint8_t channel = 1;
        bool lsbFirst = false;
        bool resetRpn = false;
        bool absolute = false; /* mode "set": min + value * range */
        int32_t min = 0;
        int32_t max = 127;
        volatile int32_t base = 0;
        uint32_t intervalUs = 0;
        uint64_t lastSentUs = 0;
        int32_t lastSent = -1;
        /* made ahead (the host's timed output, T2): the last grid time made
         * (0: none), the revision its messages carry, the base they were
         * made from, and the last sends (time, value; the newest last) so
         * that a revision goes on from the last one it keeps */
        uint64_t aheadUs = 0;
        uint32_t aheadRev = 0;
        int32_t aheadBase = 0;
        static constexpr uint8_t SentKept = 8;
        uint64_t sentUs[SentKept] = {};
        int32_t sentValue[SentKept] = {};
        uint8_t sentCount = 0;
        /* expression ({expression = kind}, the host's: docs/mpe-plan.md A6):
         * the kind (1 pitch, 2 pressure, 3 timbre), pitch's range in
         * semitones, the value last sent and the notes out then */
        uint8_t exprKind = 0;
        float exprRange = 2;
        float exprLast = -1000;
        uint64_t exprNotes = 0;
        /* made ahead (API 26): the values of the last sends (sentUs their
         * times) */
        float exprSent[SentKept] = {};
        /* callback */
        int ref = LUA_NOREF;
        uint32_t intervalMs = 50;
        uint32_t callMs = 0;
        uint32_t calledSamples = 0;
    };

    /* what Lua sets; the interrupt reads it (written with interrupts
     * masked) */
    struct Params {
        Shape shape = Shape::sine;
        double rateHz = 1.0;
        double syncBeats = 0; /* > 0: synced, beats a cycle (a step) */
        double phase = 0;
        float depth = 1;
        float offset = 0;
        float width = 0.5f;
        bool bipolar = true;
        float glide = 0;
        uint32_t seed = 1;
        /* the envelope's, in seconds; sustain < 0: AD */
        float attack = 0.01f;
        float decay = 0.3f;
        float sustain = -1;
        float release = 0.3f;
        /* how much the trigger's velocity scales the peak: 0 none, 1 the
         * whole of it (velocity = true) */
        float velocity = 0;
        /* the envelope's notes: one held on keeps it going (no new attack),
         * the last one's note off releases it */
        bool legato = false;
    };

    /* the transport the context follows as a line (the lookahead's synced
     * samples): at atUs it is at beats, usPerBeat on; key changes with
     * every start, stop and relocation (eventUs: when) */
    struct SyncLine {
        bool rolling = false;
        uint64_t atUs = 0;
        double beats = 0;
        double usPerBeat = 0; /* 0: holds at beats */
        uint32_t key = 0;
        uint64_t eventUs = 0;
        uint64_t holdUntilUs = UINT64_MAX; /* rolling: made up to here */
        uint64_t lostAfterUs = 0; /* a MIDI clock rolling: lost after this, no pulse came (0: n/a) */

        double beatsAt(uint64_t us) const
        {
            if (usPerBeat <= 0) {
                return (beats);
            }
            if (!rolling && (us < atUs)) {
                return (beats);
            }
            return (beats + (double)(int64_t)(us - atUs) / usPerBeat);
        }
    };

    /* a note's own modulation (a per-note envelope's or LFO's voice): from
     * its note on (startUs: the envelope's trigger, the LFO's phase origin)
     * to its release's end; its values sent to its note only, from when
     * its note on went out (placedUs) */
    struct Voice {
        bool used = false;
        bool fromOut = false; /* a note the context sent (else one in) */
        bool released = false;
        uint8_t key = 0;
        uint8_t channel = 0; /* 0-15 */
        uint8_t velocity = 0;
        uint32_t id = 0;
        uint32_t seq = 0;
        float peak = 1;
        uint64_t startUs = 0;
        uint64_t placedUs = 0; /* 0: not out yet */
        uint64_t releaseUs = 0;
        float releaseLevel = 0;
        uint64_t endUs = UINT64_MAX; /* its last value's time */
        /* made ahead: the last grid time made (0: none yet), its key's
         * revision, a revision asked for (from that time, 0: none) */
        uint64_t madeUs = 0;
        uint32_t rev = 0;
        volatile uint64_t reviseFromUs = 0;
        /* per target: the value last sent (-1000: none) and when, the last
         * sends kept */
        float last[MaxTargets];
        uint64_t lastUs[MaxTargets];
        uint8_t sentCount[MaxTargets];
        uint64_t sentUs[MaxTargets][VoiceSentKept];
        float sentValue[MaxTargets][VoiceSentKept];
    };

    struct VoicePool {
        Voice voices[MaxVoices];
        uint32_t seq = 0;
    };

    struct Modulation {
        bool used = false;
        PresetContext *owner = nullptr;
        uint32_t id = 0;
        Kind kind = Kind::lfo;
        Params p;
        /* the free-running phase: anchorPhase cycles at anchorUs */
        uint64_t anchorUs = 0;
        double anchorPhase = 0;
        /* the envelope */
        bool triggered = false;
        bool released = false;
        uint64_t triggerUs = 0;
        uint64_t releaseUs = 0;
        float startLevel = 0;
        float releaseLevel = 0;
        float peak = 1;
        int16_t note = -2; /* -2: no note trigger, -1: any note */
        uint8_t noteChannel = 0;
        int16_t heldNote = -1;
        /* the id of the note that triggered it last (the host's, 0 none:
         * docs/note-ids-plan.md N2): only that note's off releases it */
        uint32_t heldNoteId = 0;
        /* the note numbers held that trigger it (its channel's, or any
         * channel's: a number counts once), a bit each */
        uint32_t heldNotes[4] = {};
        /* a table shape's or the steps' values */
        float *points = nullptr;
        uint16_t count = 0;
        /* the latest sample (the interrupt's) and its generator's value
         * (an output target's is made from it) */
        volatile float value = 0;
        volatile float generated = 0;
        volatile uint64_t valueUs = 0;
        volatile uint32_t samples = 0;
        /* the lookahead (ANTON_HOST): the last time on the grid published
         * to the lanes' ring (0: none); a revision the main loop asked
         * for (a parameter change, a trigger, a release: from that time on
         * the grid, 0: none; written with interrupts masked); a synced
         * one's line at its last revision */
        uint64_t publishedUs = 0;
        volatile uint64_t reviseFromUs = 0;
        /* the same for the parameter targets made ahead (T2), and the
         * transport's key they were made on (a synced one) */
        volatile uint64_t paramReviseFromUs = 0;
        /* and for the expression targets made ahead (API 26): these and
         * the context's notes sent (the notes they go to) */
        volatile uint64_t exprReviseFromUs = 0;
        uint32_t paramLineKey = 0;
        bool lineKnown = false;
        SyncLine line;
        bool clockLost = false;
        Target targets[MaxTargets];
        uint8_t targetCount = 0;
        /* per note (API 26): the notes followed, the voices (allocated at
         * the making, the main loop's), their keys' pool (0-15) */
        bool perNote = false;
        uint8_t notesFollowed = NotesIn;
        VoicePool *pool = nullptr;
        int8_t poolIndex = -1;
    };

    Modulation modulations[MaxModulations];
    /* the voices' key pools in use, a bit each */
    uint16_t poolsUsed = 0;
    /* the notes the contexts sent, with their times (the source's tag; on
     * and off on transport_micros64's clock, off UINT64_MAX while it
     * sounds) */
    struct NoteLine {
        bool used = false;
        uint8_t tag = 0;
        uint8_t channel = 0; /* 0-15 */
        uint8_t key = 0;
        uint32_t id = 0;
        uint32_t seq = 0;
        uint64_t onUs = 0;
        uint64_t offUs = UINT64_MAX;
    };
    NoteLine noteLines[MaxNoteLines];
    uint32_t noteLineSeq = 0;
    /* the per-note figures: voices started, released, stolen (the pool
     * full), freed (after their release); values sent to a voice's note,
     * of them to no note (none sounding with its id), held back by the
     * rate; the expression targets' values made ahead, their revisions */
    volatile uint64_t voicesStarted = 0;
    volatile uint64_t voicesReleased = 0;
    volatile uint64_t voicesStolen = 0;
    volatile uint64_t voicesFreed = 0;
    volatile uint64_t voiceValues = 0;
    volatile uint64_t voiceUnmatched = 0;
    volatile uint64_t voiceRevisions = 0;
    volatile uint64_t exprAhead = 0;
    volatile uint64_t exprRevisions = 0;
    uint32_t lastId = 0;
    uint64_t nextTickUs = 0;
    /* the figures */
    volatile uint64_t totalSamples = 0;
    volatile uint64_t missedTicks = 0;
    volatile uint64_t sentMessages = 0;
    volatile uint64_t coalescedSamples = 0;
    volatile uint64_t droppedMessages = 0;
    /* the lookahead's: samples published ahead, revisions (markers) */
    volatile uint64_t aheadSamples = 0;
    volatile uint64_t revisions = 0;
    /* the samples published again by revisions (the ring's cost of them) */
    volatile uint64_t revisedRecords = 0;
    /* synced lanes held for a MIDI clock that stopped without a Stop */
    volatile uint64_t clockLosses = 0;
    /* the parameter targets made ahead (T2): message groups made, groups
     * held back by the output rate, revisions */
    volatile uint64_t aheadSent = 0;
    volatile uint64_t aheadRevisions = 0;
    uint32_t reviseGenSeen = 0;
    uint64_t callbacksRun = 0;
    uint64_t callbackErrors = 0;

    struct Handle {
        uint8_t index;
        uint32_t id;
    };

    /* the first time on the grid at or after @p us */
    uint64_t gridCeil(uint64_t us)
    {
        return ((us + TickUs - 1) / TickUs * TickUs);
    }

    /* --- the generators: pure functions of the parameters and the time --- */

    float hashUnit(uint32_t seed, int64_t k)
    {
        uint64_t z = (uint64_t)k * 0x9E3779B97F4A7C15ull + ((uint64_t)seed << 32) + seed;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        z = z ^ (z >> 31);
        return ((float)((double)(z >> 40) / 8388608.0 - 1.0)); /* -1 .. 1 */
    }

    /* cycles (steps) since the phase's origin at @p us, the phase offset
     * included */
    double cyclesAt(const Modulation &m, uint64_t us, bool inInterrupt, const SyncLine *line = nullptr)
    {
        double cycles;
        if (m.p.syncBeats > 0) {
            /* the lookahead's samples: from the predicted line */
            const double beats = line ? line->beatsAt(us)
                                      : transport_beatsAt(*m.owner, us, nullptr, nullptr, inInterrupt);
            cycles = beats / m.p.syncBeats;
        } else {
            const double seconds = ((double)(int64_t)(us - m.anchorUs)) / 1000000.0;
            cycles = m.anchorPhase + m.p.rateHz * seconds;
        }
        return (cycles + m.p.phase);
    }

    /* the free-running phase now, without the offset (a new anchor) */
    double freePhaseAt(const Modulation &m, uint64_t us)
    {
        const double seconds = ((double)(int64_t)(us - m.anchorUs)) / 1000000.0;
        return (m.anchorPhase + m.p.rateHz * seconds);
    }

    float lfoShape(const Modulation &m, double cycles)
    {
        const double whole = floor(cycles);
        const float f = (float)(cycles - whole);
        const float w = m.p.width;

        switch (m.p.shape) {
            case Shape::sine:
                return (sinf(f * 6.28318530718f));
            case Shape::triangle:
                return ((f < w) ? (-1.0f + 2.0f * f / w) : (1.0f - 2.0f * (f - w) / (1.0f - w)));
            case Shape::sawUp:
                return (2.0f * f - 1.0f);
            case Shape::sawDown:
                return (1.0f - 2.0f * f);
            case Shape::square:
                return ((f < w) ? 1.0f : -1.0f);
            case Shape::sampleHold: {
                const float b = hashUnit(m.p.seed, (int64_t)whole);
                /* glide: the first part of each cycle eased (a half cosine)
                 * from the value before */
                if ((m.p.glide > 0) && (f < m.p.glide)) {
                    const float a = hashUnit(m.p.seed, (int64_t)whole - 1);
                    return (a + (b - a) * (1.0f - cosf(f / m.p.glide * 3.14159265359f)) * 0.5f);
                }
                return (b);
            }
            case Shape::smoothRandom: {
                const float a = hashUnit(m.p.seed, (int64_t)whole);
                const float b = hashUnit(m.p.seed, (int64_t)whole + 1);
                return (a + (b - a) * (1.0f - cosf(f * 3.14159265359f)) * 0.5f);
            }
            case Shape::table: {
                if (!m.points || (m.count == 0)) {
                    return (0);
                }
                const float x = f * m.count;
                uint16_t i = (uint16_t)x;
                if (i >= m.count) {
                    i = (uint16_t)(m.count - 1);
                }
                const float a = m.points[i];
                const float b = m.points[(i + 1) % m.count];
                return (a + (b - a) * (x - (float)i));
            }
        }
        return (0);
    }

    float stepsValue(const Modulation &m, double steps)
    {
        if (!m.points || (m.count == 0)) {
            return (0);
        }
        const double whole = floor(steps);
        const float f = (float)(steps - whole);
        const int64_t n = m.count;
        const int64_t k = (int64_t)whole;
        const uint16_t i = (uint16_t)(((k % n) + n) % n);
        const float v = m.points[i];
        if ((m.p.glide > 0) && (f < m.p.glide)) {
            const float previous = m.points[(i + m.count - 1) % m.count];
            return (previous + (v - previous) * (f / m.p.glide));
        }
        return (v);
    }

    /* an envelope's level (0 .. 1, before the velocity) at @p us: triggered
     * at triggerUs from startLevel, released (when it was) at releaseUs
     * from releaseLevel; the mono envelope's and each voice's */
    float envelopeLevelAt(const Params &p, bool triggered, uint64_t triggerUs, float startLevel,
                          bool released, uint64_t releaseUs, float releaseLevel, uint64_t us)
    {
        if (!triggered) {
            return (0);
        }
        if (us < triggerUs) {
            return (startLevel);
        }
        const bool adsr = (p.sustain >= 0);
        const float target = adsr ? p.sustain : 0.0f;
        double e = (double)(us - triggerUs) / 1000000.0;
        float level;
        /* the attack: from where it was to 1 at the slope 1 / attack */
        const double rise = (p.attack > 0) ? p.attack * (1.0 - startLevel) : 0.0;
        if (e < rise) {
            level = (float)(startLevel + e / p.attack);
        } else {
            e -= rise;
            if ((p.decay > 0) && (e < p.decay)) {
                level = (float)(1.0 - (1.0 - target) * e / p.decay);
            } else {
                level = target;
            }
        }
        if (adsr && released && (us >= releaseUs)) {
            const double r = (double)(us - releaseUs) / 1000000.0;
            if ((p.release > 0) && (r < p.release)) {
                level = (float)(releaseLevel * (1.0 - r / p.release));
            } else {
                level = 0;
            }
        }
        return (level);
    }

    float envelopeLevel(const Modulation &m, uint64_t us)
    {
        return (envelopeLevelAt(m.p, m.triggered, m.triggerUs, m.startLevel, m.released, m.releaseUs,
                                m.releaseLevel, us));
    }

    /* a voice's envelope level (from 0 at its note on) */
    float voiceLevel(const Params &p, const Voice &v, uint64_t us)
    {
        return (envelopeLevelAt(p, true, v.startUs, 0.0f, v.released, v.releaseUs, v.releaseLevel, us));
    }

    /* the generator's value at @p us (an LFO's and an envelope's by
     * bipolar, the steps' values) */
    float generate(const Modulation &m, uint64_t us, bool inInterrupt, const SyncLine *line = nullptr)
    {
        float g = 0;
        switch (m.kind) {
            case Kind::lfo:
                g = lfoShape(m, cyclesAt(m, us, inInterrupt, line));
                if (!m.p.bipolar) {
                    g = (g + 1.0f) * 0.5f;
                }
                break;
            case Kind::envelope:
                g = envelopeLevel(m, us) * m.peak;
                if (m.p.bipolar) {
                    g = 2.0f * g - 1.0f;
                }
                break;
            case Kind::steps:
                g = stepsValue(m, cyclesAt(m, us, inInterrupt, line));
                break;
        }
        return (g);
    }

    /* the modulation's output at @p us: offset + depth * the generator */
    float evaluate(const Modulation &m, uint64_t us, bool inInterrupt, const SyncLine *line = nullptr)
    {
        return (m.p.offset + m.p.depth * generate(m, us, inInterrupt, line));
    }

    /* a voice's generator value at @p us: the LFO's from its note's start
     * (its phase 0 there), the envelope's from its note on, the velocity
     * scaling its peak */
    float voiceGenerate(const Modulation &m, const Voice &v, uint64_t us)
    {
        float g = 0;
        if (m.kind == Kind::lfo) {
            const double seconds = ((double)(int64_t)(us - v.startUs)) / 1000000.0;
            g = lfoShape(m, m.p.rateHz * seconds + m.p.phase);
            if (!m.p.bipolar) {
                g = (g + 1.0f) * 0.5f;
            }
        } else {
            g = voiceLevel(m.p, v, us) * v.peak;
            if (m.p.bipolar) {
                g = 2.0f * g - 1.0f;
            }
        }
        return (g);
    }

    /* an expression target's value of the generator's @p g: pitch -1..1
     * times the range in semitones (a unipolar generator mapped there),
     * pressure and timbre 0..1 (a bipolar one mapped there), offset +
     * depth * g, held to the kind's range */
    float expressionValue(const Modulation &m, const Target &t, float g)
    {
        if (t.exprKind == 1) {
            if ((m.kind != Kind::steps) && !m.p.bipolar) {
                g = 2.0f * g - 1.0f;
            }
            const float v = (m.p.offset + m.p.depth * g) * t.exprRange;
            return (std::max(-96.0f, std::min(96.0f, v)));
        }
        if ((m.kind != Kind::steps) && m.p.bipolar) {
            g = (g + 1.0f) * 0.5f;
        }
        return (std::max(0.0f, std::min(1.0f, m.p.offset + m.p.depth * g)));
    }

    /* the smallest change sent: 0.005 semitones, a 254th of pressure and
     * timbre */
    float expressionStep(const Target &t)
    {
        return ((t.exprKind == 1) ? 0.005f : (1.0f / 254.0f));
    }

    bool outputBipolar(uint8_t output)
    {
        return (output <= 2);
    }

    /* what a pipe target gets of the generator's value @p g: a plain pipe
     * the output (offset + depth * g); an output target the same with the
     * output's polarity for bipolar (an LFO's or an envelope's generator
     * mapped from 0..1 to -1..1 or back; the steps' values as they are),
     * held to the output's range */
    float targetValue(const Modulation &m, const Target &t, float g)
    {
        if (t.output == 0) {
            return (m.p.offset + m.p.depth * g);
        }
        const bool bipolar = outputBipolar(t.output);
        if ((m.kind != Kind::steps) && (m.p.bipolar != bipolar)) {
            g = bipolar ? 2.0f * g - 1.0f : (g + 1.0f) * 0.5f;
        }
        const float v = m.p.offset + m.p.depth * g;
        const float lo = bipolar ? -1.0f : 0.0f;
        return ((v < lo) ? lo : (v > 1.0f) ? 1.0f : v);
    }

    /* --- the targets, from the interrupt --- */

    bool sendSequence(MidiInterface::Type interface, const Target &t, int32_t midi)
    {
        const uint8_t ch = t.channel;
        const uint8_t port = t.port;
        const uint8_t msb = (uint8_t)((midi >> 7) & 0x7F);
        const uint8_t lsb = (uint8_t)(midi & 0x7F);
        const MidiMessage::Type cc = MidiMessage::Type::ControlChange;
        size_t bytes = 3;

        switch (t.type) {
            case Message::Type::cc14:
                bytes = 6;
                break;
            case Message::Type::nrpn:
                bytes = t.resetRpn ? 18 : 12;
                break;
            case Message::Type::rpn:
                bytes = 18;
                break;
            default:
                break;
        }
        /* the DIN line takes the whole sequence or none of it */
        if ((interface == MidiInterface::Type::MidiIo)
            && !MidiOutput::canSend(interface, port, bytes)) {
            return (false);
        }
        switch (t.type) {
            case Message::Type::cc7:
                MidiOutput::sendNow(interface, port, cc, ch, (uint8_t)t.number, lsb);
                break;
            case Message::Type::cc14:
                if (t.lsbFirst) {
                    MidiOutput::sendNow(interface, port, cc, ch, (uint8_t)(t.number + 32), msb);
                    MidiOutput::sendNow(interface, port, cc, ch, (uint8_t)t.number, lsb);
                } else {
                    MidiOutput::sendNow(interface, port, cc, ch, (uint8_t)t.number, msb);
                    MidiOutput::sendNow(interface, port, cc, ch, (uint8_t)(t.number + 32), lsb);
                }
                break;
            case Message::Type::nrpn:
                /* as MidiOutput::sendNrpn sends it */
                MidiOutput::sendNow(interface, port, cc, ch, 99, (uint8_t)(t.number >> 7));
                MidiOutput::sendNow(interface, port, cc, ch, 98, (uint8_t)(t.number & 0x7F));
                if (t.lsbFirst) {
                    MidiOutput::sendNow(interface, port, cc, ch, 38, msb);
                    MidiOutput::sendNow(interface, port, cc, ch, 6, lsb);
                } else {
                    MidiOutput::sendNow(interface, port, cc, ch, 6, msb);
                    MidiOutput::sendNow(interface, port, cc, ch, 38, lsb);
                }
                if (t.resetRpn) {
                    MidiOutput::sendNow(interface, port, cc, ch, 101, 127);
                    MidiOutput::sendNow(interface, port, cc, ch, 100, 127);
                }
                break;
            case Message::Type::rpn:
                MidiOutput::sendNow(interface, port, cc, ch, 101, (uint8_t)(t.number >> 7));
                MidiOutput::sendNow(interface, port, cc, ch, 100, (uint8_t)(t.number & 0x7F));
                MidiOutput::sendNow(interface, port, cc, ch, 6, msb);
                MidiOutput::sendNow(interface, port, cc, ch, 38, lsb);
                MidiOutput::sendNow(interface, port, cc, ch, 101, 127);
                MidiOutput::sendNow(interface, port, cc, ch, 100, 127);
                break;
            case Message::Type::pitchbend:
                MidiOutput::sendNow(interface, port, MidiMessage::Type::PitchBend, ch, lsb, msb);
                break;
            case Message::Type::atchannel:
                MidiOutput::sendNow(interface, port, MidiMessage::Type::AfterTouchChannel, ch, lsb, 0);
                break;
            case Message::Type::atpoly:
                MidiOutput::sendNow(
                    interface, port, MidiMessage::Type::AfterTouchPoly, ch, (uint8_t)t.number, lsb);
                break;
            default:
                break;
        }
        return (true);
    }

    /* an expression target: the generator's value @p g as the kind has it
     * (pitch: -1..1 times the range in semitones; pressure, timbre: 0..1,
     * a bipolar generator mapped there), to the context's sounding notes
     * when it changed (at most every interval) or a note came */
    void driveExpression(const Modulation &m, Target &t, float g, uint64_t us)
    {
        if (!modulationSendExpressionAll) {
            return;
        }
        const float v = expressionValue(m, t, g);
        const uint64_t notes = modulationNotesOut ? modulationNotesOut() : 0;
        const float step = expressionStep(t);
        const bool changed = fabsf(v - t.exprLast) >= step;
        if (!changed && (notes == t.exprNotes)) {
            return;
        }
        if (changed && (t.exprLast > -1000) && ((us - t.lastSentUs) < t.intervalUs)
            && (notes == t.exprNotes)) {
            return;
        }
        modulationSendExpressionAll(contextTag(*m.owner), t.exprKind, v, 0);
        t.exprLast = v;
        t.exprNotes = notes;
        t.lastSentUs = us;
    }

    void driveParameter(const Modulation &m, Target &t, float value, uint64_t us)
    {
        const int32_t span = t.max - t.min;
        const int32_t from = t.absolute ? t.min : t.base;
        int32_t midi = from + (int32_t)lroundf(value * (float)span);
        midi = std::max(t.min, std::min(t.max, midi));

        if (midi == t.lastSent) {
            return;
        }
        /* latest value wins: what changes inside the interval waits for
         * its end, and only the value then goes */
        if ((t.lastSent >= 0) && ((us - t.lastSentUs) < t.intervalUs)) {
            coalescedSamples = coalescedSamples + 1;
            return;
        }
        MidiOwnerScope sender(contextTag(*m.owner));
        bool sent = false;
        bool refused = false;
        if ((t.interfaceMask == 0) || (t.interfaceMask == 0x07)) {
            for (const auto interface : MidiInterface::allInterfaceTypes) {
                const bool ok = sendSequence(interface, t, midi);
                sent = sent || ok;
                refused = refused || !ok;
            }
        } else {
            for (uint8_t i = 0; i < 3; i++) {
                if (t.interfaceMask & (1 << i)) {
                    const bool ok = sendSequence((MidiInterface::Type)i, t, midi);
                    sent = sent || ok;
                    refused = refused || !ok;
                }
            }
        }
        if (refused) {
            droppedMessages = droppedMessages + 1;
        }
        if (sent) {
            t.lastSent = midi;
            t.lastSentUs = us;
            sentMessages = sentMessages + 1;
        }
    }

    bool running(const Modulation &m)
    {
        return (m.used && m.owner && !m.owner->suspended);
    }

    /* --- the parameter targets made ahead (ANTON_HOST's timed output;
     * docs/native-timing-plan.md T2) ---
     *
     * With a MIDI horizon for its context (luaMidi.h midiAheadHorizonUs: a
     * JACK client or a host-I/O port) a parameter target's messages are
     * made at each tick for the grid times up to the tick plus the
     * horizon, from the modulation's value at each (a function of the
     * time, as the lanes' samples), each group (a 14-bit pair, an NRPN)
     * stamped with its grid time: the host places them at their frames, so
     * a stall of the firmware thread shorter than the horizon moves none.
     * The output rate holds as before (at most one group per interval, on
     * the stamps). An event that changes what was made (a parameter
     * change, a trigger, a release, the base the user moves, the
     * transport of a synced one) revises the target: what was made from
     * its time on is void (midiAheadRevise; the host drops what it has not
     * placed) and made again. A stop, a suspension or the end voids what
     * is still ahead. */

    uint16_t aheadKeyOf(const Modulation &m, uint8_t target)
    {
        return ((uint16_t)(1 + (&m - modulations) * MaxTargets + target));
    }

    /* the messages of a parameter's value (as sendSequence sends them): up
     * to six of 1-3 bytes; their count */
    uint8_t sequenceBytes(const Target &t, int32_t midi, uint8_t bytes[6][3], uint8_t lengths[6])
    {
        const uint8_t ch = (uint8_t)((t.channel - 1) & 0x0F);
        const uint8_t msb = (uint8_t)((midi >> 7) & 0x7F);
        const uint8_t lsb = (uint8_t)(midi & 0x7F);
        uint8_t n = 0;
        auto cc = [&](uint8_t number, uint8_t value) {
            bytes[n][0] = (uint8_t)(0xB0 | ch);
            bytes[n][1] = (uint8_t)(number & 0x7F);
            bytes[n][2] = (uint8_t)(value & 0x7F);
            lengths[n] = 3;
            n++;
        };
        switch (t.type) {
            case Message::Type::cc7:
                cc((uint8_t)t.number, lsb);
                break;
            case Message::Type::cc14:
                if (t.lsbFirst) {
                    cc((uint8_t)(t.number + 32), msb);
                    cc((uint8_t)t.number, lsb);
                } else {
                    cc((uint8_t)t.number, msb);
                    cc((uint8_t)(t.number + 32), lsb);
                }
                break;
            case Message::Type::nrpn:
                cc(99, (uint8_t)(t.number >> 7));
                cc(98, (uint8_t)(t.number & 0x7F));
                if (t.lsbFirst) {
                    cc(38, msb);
                    cc(6, lsb);
                } else {
                    cc(6, msb);
                    cc(38, lsb);
                }
                if (t.resetRpn) {
                    cc(101, 127);
                    cc(100, 127);
                }
                break;
            case Message::Type::rpn:
                cc(101, (uint8_t)(t.number >> 7));
                cc(100, (uint8_t)(t.number & 0x7F));
                cc(6, msb);
                cc(38, lsb);
                cc(101, 127);
                cc(100, 127);
                break;
            case Message::Type::pitchbend:
                bytes[n][0] = (uint8_t)(0xE0 | ch);
                bytes[n][1] = lsb;
                bytes[n][2] = msb;
                lengths[n++] = 3;
                break;
            case Message::Type::atchannel:
                bytes[n][0] = (uint8_t)(0xD0 | ch);
                bytes[n][1] = lsb;
                lengths[n++] = 2;
                break;
            case Message::Type::atpoly:
                bytes[n][0] = (uint8_t)(0xA0 | ch);
                bytes[n][1] = (uint8_t)(t.number & 0x7F);
                bytes[n][2] = lsb;
                lengths[n++] = 3;
                break;
            default:
                break;
        }
        return (n);
    }

    /* what was made ahead for target @p i from @p fromUs on void (a
     * revision), the coalescing put back to the last send it keeps; and
     * made again from there at the next make */
    void reviseAhead(Modulation &m, uint8_t i, uint64_t fromUs)
    {
        Target &t = m.targets[i];
        if ((t.aheadUs == 0) || (t.aheadUs < fromUs) || !midiAheadRevise) {
            return;
        }
        t.aheadRev = midiAheadRevise(aheadKeyOf(m, i), fromUs);
        aheadRevisions = aheadRevisions + 1;
        t.aheadUs = fromUs - TickUs;
        while ((t.sentCount > 0) && (t.sentUs[t.sentCount - 1] >= fromUs)) {
            t.sentCount--;
        }
        if (t.sentCount > 0) {
            t.lastSent = t.sentValue[t.sentCount - 1];
            t.lastSentUs = t.sentUs[t.sentCount - 1];
        } else {
            t.lastSent = -1;
            t.lastSentUs = 0;
        }
    }

    /* the end of a target's messages made ahead: from @p fromUs nothing
     * (a stop, a suspension, the end; the horizon gone) */
    void endAhead(Modulation &m, uint8_t i, uint64_t fromUs)
    {
        Target &t = m.targets[i];
        if (t.aheadUs != 0) {
            reviseAhead(m, i, fromUs);
        }
        t.aheadUs = 0;
        t.sentCount = 0;
    }

    void noteSent(Target &t, uint64_t us, int32_t midi)
    {
        if (t.sentCount == Target::SentKept) {
            for (uint8_t k = 1; k < Target::SentKept; k++) {
                t.sentUs[k - 1] = t.sentUs[k];
                t.sentValue[k - 1] = t.sentValue[k];
            }
            t.sentCount--;
        }
        t.sentUs[t.sentCount] = us;
        t.sentValue[t.sentCount] = midi;
        t.sentCount++;
        t.lastSent = midi;
        t.lastSentUs = us;
    }

    /* the interrupt's: target @p i's messages made up to @p tick plus
     * @p horizon, revised first from @p reviseFrom (0: none) */
    void driveAhead(Modulation &m, uint8_t i, uint64_t tick, uint32_t horizon, uint64_t reviseFrom)
    {
        Target &t = m.targets[i];
        const uint16_t key = aheadKeyOf(m, i);
        const int32_t base = t.base;
        if (t.aheadUs == 0) {
            /* a start (or after the horizon was gone): the key's revision
             * now, the coalescing afresh */
            t.aheadRev = midiAheadRevision ? midiAheadRevision(key) : 0;
            t.aheadBase = base;
            t.sentCount = 0;
            t.lastSent = -1;
            t.lastSentUs = 0;
        } else {
            if (base != t.aheadBase) {
                /* the user (or the preset) moved the parameter: from now */
                t.aheadBase = base;
                reviseFrom = (reviseFrom == 0) ? tick : std::min(reviseFrom, tick);
            }
            if (reviseFrom != 0) {
                reviseAhead(m, i, std::max(reviseFrom, tick));
            }
        }
        const uint8_t tag = contextTag(*m.owner);
        const uint64_t end = tick + (uint64_t)(horizon / TickUs) * TickUs;
        const uint64_t start = std::max(t.aheadUs + TickUs, tick);
        const int32_t span = t.max - t.min;
        uint8_t bytes[6][3];
        uint8_t lengths[6];
        for (uint64_t g = start; g <= end; g += TickUs) {
            t.aheadUs = g;
            const float value = evaluate(m, g, true);
            const int32_t from = t.absolute ? t.min : base;
            int32_t midi = from + (int32_t)lroundf(value * (float)span);
            midi = std::max(t.min, std::min(t.max, midi));
            if (midi == t.lastSent) {
                continue;
            }
            if ((t.lastSent >= 0) && ((g - t.lastSentUs) < t.intervalUs)) {
                coalescedSamples = coalescedSamples + 1;
                continue;
            }
            const uint8_t n = sequenceBytes(t, midi, bytes, lengths);
            const bool all = (t.interfaceMask == 0) || (t.interfaceMask == 0x07);
            for (uint8_t k = 0; k < 3; k++) {
                if (!all && !(t.interfaceMask & (1 << k))) {
                    continue;
                }
                for (uint8_t j = 0; j < n; j++) {
                    midiAheadSend(tag, (MidiInterface::Type)k, t.port, bytes[j], lengths[j], g, key,
                                  t.aheadRev);
                }
            }
            noteSent(t, g, midi);
            aheadSent = aheadSent + 1;
            sentMessages = sentMessages + 1;
        }
    }

    uint32_t aheadHorizon(const Modulation &m)
    {
        return ((midiAheadHorizonUs && midiAheadSend) ? midiAheadHorizonUs(contextTag(*m.owner)) : 0);
    }

    /* --- the expression targets made ahead (API 26) ---
     *
     * As the parameter targets: with a MIDI horizon for its context, a
     * modulation's {expression = kind} values are made at each tick for the
     * grid times up to the tick plus the horizon, each sent stamped with its
     * grid time (the host places it at its frame) under the target's key
     * (a mono one's) or the voice's (a per-note one's), revised by the
     * events that change it. A value goes only to a note whose note on
     * went out at or before it (a tick after: PlaceMarginUs), so that it
     * never comes before its note. */

    /* the notes the contexts sent, at their times (modulation_noteOut) */
    bool noteLineSounds(const NoteLine &n, uint8_t tag, uint64_t us)
    {
        return (n.used && (n.tag == tag) && (us >= gridCeil(n.onUs + PlaceMarginUs)) && (us < n.offUs));
    }

    NoteLine *noteLineOf(uint32_t id)
    {
        NoteLine *best = nullptr;
        for (NoteLine &n : noteLines) {
            if (n.used && (n.id == id) && (!best || (int32_t)(n.seq - best->seq) > 0)) {
                best = &n;
            }
        }
        return (best);
    }

    void exprSentAhead(Target &t, uint64_t us, float v)
    {
        if (t.sentCount == Target::SentKept) {
            for (uint8_t k = 1; k < Target::SentKept; k++) {
                t.sentUs[k - 1] = t.sentUs[k];
                t.exprSent[k - 1] = t.exprSent[k];
            }
            t.sentCount--;
        }
        t.sentUs[t.sentCount] = us;
        t.exprSent[t.sentCount] = v;
        t.sentCount++;
        t.exprLast = v;
        t.lastSentUs = us;
    }

    /* what a mono expression target made from @p fromUs on void, made
     * again from there */
    void reviseExprAhead(Modulation &m, uint8_t i, uint64_t fromUs)
    {
        Target &t = m.targets[i];
        if ((t.aheadUs == 0) || (t.aheadUs < fromUs) || !midiAheadRevise) {
            return;
        }
        t.aheadRev = midiAheadRevise(aheadKeyOf(m, i), fromUs);
        exprRevisions = exprRevisions + 1;
        t.aheadUs = fromUs - TickUs;
        while ((t.sentCount > 0) && (t.sentUs[t.sentCount - 1] >= fromUs)) {
            t.sentCount--;
        }
        if (t.sentCount > 0) {
            t.exprLast = t.exprSent[t.sentCount - 1];
            t.lastSentUs = t.sentUs[t.sentCount - 1];
        } else {
            t.exprLast = -1000;
            t.lastSentUs = 0;
        }
    }

    void endExprAhead(Modulation &m, uint8_t i, uint64_t fromUs)
    {
        Target &t = m.targets[i];
        if (t.aheadUs != 0) {
            reviseExprAhead(m, i, fromUs);
        }
        t.aheadUs = 0;
        t.sentCount = 0;
        t.exprLast = -1000;
    }

    /* the interrupt's: a mono expression target's values up to @p tick
     * plus @p horizon to every note the context sounds at each time: when
     * the value moved (a step) and the target's interval has passed, and a
     * note's first value at its first time */
    void driveExprAhead(Modulation &m, uint8_t i, uint64_t tick, uint32_t horizon, uint64_t reviseFrom)
    {
        Target &t = m.targets[i];
        const uint16_t key = aheadKeyOf(m, i);
        if (t.aheadUs == 0) {
            t.aheadRev = midiAheadRevision ? midiAheadRevision(key) : 0;
            t.sentCount = 0;
            t.exprLast = -1000;
            t.lastSentUs = 0;
        } else if (reviseFrom != 0) {
            reviseExprAhead(m, i, std::max(reviseFrom, tick));
        }
        const uint8_t tag = contextTag(*m.owner);
        const uint64_t end = tick + (uint64_t)(horizon / TickUs) * TickUs;
        const uint64_t start = std::max(t.aheadUs + TickUs, tick);
        const float step = expressionStep(t);
        for (uint64_t g = start; g <= end; g += TickUs) {
            t.aheadUs = g;
            const float v = expressionValue(m, t, generate(m, g, true));
            const bool changed = fabsf(v - t.exprLast) >= step;
            bool due = changed;
            if (changed && (t.exprLast > -1000) && ((g - t.lastSentUs) < t.intervalUs)) {
                due = false;
                coalescedSamples = coalescedSamples + 1;
            }
            for (const NoteLine &n : noteLines) {
                if (!noteLineSounds(n, tag, g)) {
                    continue;
                }
                /* (its first time: the value as it is) */
                if (due || (g == gridCeil(n.onUs + PlaceMarginUs))) {
                    if (modulationSendExpressionTo
                        && (modulationSendExpressionTo(n.id, t.exprKind, v, g, key, t.aheadRev) > 0)) {
                        exprAhead = exprAhead + 1;
                    }
                }
            }
            if (due) {
                exprSentAhead(t, g, v);
            }
        }
    }

    /* --- the voices (per-note modulations, API 26) --- */

    uint16_t voiceKey(const Modulation &m, uint8_t v)
    {
        return ((uint16_t)(VoiceKeyBase + m.poolIndex * MaxVoices + v));
    }

    void voiceSent(Voice &v, uint8_t i, uint64_t us, float value)
    {
        if (v.sentCount[i] == VoiceSentKept) {
            for (uint8_t k = 1; k < VoiceSentKept; k++) {
                v.sentUs[i][k - 1] = v.sentUs[i][k];
                v.sentValue[i][k - 1] = v.sentValue[i][k];
            }
            v.sentCount[i]--;
        }
        v.sentUs[i][v.sentCount[i]] = us;
        v.sentValue[i][v.sentCount[i]] = value;
        v.sentCount[i]++;
        v.last[i] = value;
        v.lastUs[i] = us;
    }

    /* what voice @p k made from @p fromUs on void (its key revised), made
     * again from there */
    void reviseVoice(Modulation &m, uint8_t k, uint64_t fromUs)
    {
        Voice &v = m.pool->voices[k];
        if ((v.madeUs == 0) || (v.madeUs < fromUs) || !midiAheadRevise) {
            return;
        }
        v.rev = midiAheadRevise(voiceKey(m, k), fromUs);
        voiceRevisions = voiceRevisions + 1;
        v.madeUs = fromUs - TickUs;
        for (uint8_t i = 0; i < m.targetCount; i++) {
            while ((v.sentCount[i] > 0) && (v.sentUs[i][v.sentCount[i] - 1] >= fromUs)) {
                v.sentCount[i]--;
            }
            if (v.sentCount[i] > 0) {
                v.last[i] = v.sentValue[i][v.sentCount[i] - 1];
                v.lastUs[i] = v.sentUs[i][v.sentCount[i] - 1];
            } else {
                v.last[i] = -1000;
                v.lastUs[i] = 0;
            }
        }
    }

    /* the voice's values at grid time @p g to its note (stamped with g when
     * @p timed, else now) */
    void makeVoice(Modulation &m, uint8_t k, uint64_t g, bool timed)
    {
        Voice &v = m.pool->voices[k];
        const float gen = voiceGenerate(m, v, g);
        for (uint8_t i = 0; i < m.targetCount; i++) {
            const Target &t = m.targets[i];
            if (t.kind != TargetKind::expression) {
                continue;
            }
            const float value = expressionValue(m, t, gen);
            if (fabsf(value - v.last[i]) < expressionStep(t)) {
                continue;
            }
            if ((v.last[i] > -1000) && ((g - v.lastUs[i]) < t.intervalUs)) {
                coalescedSamples = coalescedSamples + 1;
                continue;
            }
            const int ports = modulationSendExpressionTo
                                  ? modulationSendExpressionTo(v.id, t.exprKind, value, timed ? g : 0,
                                                               timed ? voiceKey(m, k) : 0, v.rev)
                                  : 0;
            if (ports > 0) {
                voiceValues = voiceValues + 1;
            } else {
                voiceUnmatched = voiceUnmatched + 1;
            }
            voiceSent(v, i, g, value);
        }
    }

    /* the voice's last time on the grid (it is freed after it) */
    uint64_t voiceEndGrid(const Voice &v)
    {
        return ((v.endUs == UINT64_MAX) ? UINT64_MAX : gridCeil(v.endUs));
    }

    /* the interrupt's: each voice's values to its note, made ahead up to
     * @p tick plus @p horizon (0: the tick's, at once), from its note on's
     * time out; a voice whose release has ended freed */
    void driveVoices(Modulation &m, uint64_t tick, uint32_t horizon, bool reviseAll)
    {
        VoicePool &pool = *m.pool;
        uint64_t newest = 0;
        uint32_t newestSeq = 0;
        float newestValue = 0;
        for (uint8_t k = 0; k < MaxVoices; k++) {
            Voice &v = pool.voices[k];
            if (!v.used) {
                continue;
            }
            const uint64_t last = voiceEndGrid(v);
            if (tick > last) {
                /* its release over: nothing of it ahead any more */
                v.used = false;
                voicesFreed = voicesFreed + 1;
                continue;
            }
            if ((newest == 0) || ((int32_t)(v.seq - newestSeq) > 0)) {
                newest = 1;
                newestSeq = v.seq;
                newestValue = m.p.offset + m.p.depth * voiceGenerate(m, v, tick);
            }
            if (v.placedUs == 0) {
                continue; /* its note not out yet */
            }
            const uint64_t first = gridCeil(v.placedUs + PlaceMarginUs);
            if (horizon > 0) {
                if (v.madeUs == 0) {
                    v.rev = midiAheadRevision ? midiAheadRevision(voiceKey(m, k)) : 0;
                } else {
                    uint64_t from = v.reviseFromUs;
                    if (reviseAll) {
                        from = (from == 0) ? tick : std::min(from, tick);
                    }
                    if (from != 0) {
                        reviseVoice(m, k, std::max(from, tick));
                    }
                }
                v.reviseFromUs = 0;
                const uint64_t end = std::min(tick + (uint64_t)(horizon / TickUs) * TickUs, last);
                const uint64_t start = std::max(std::max(v.madeUs + TickUs, tick), first);
                for (uint64_t g = start; g <= end; g += TickUs) {
                    makeVoice(m, k, g, true);
                    v.madeUs = g;
                }
            } else {
                if (v.madeUs != 0) {
                    /* the horizon gone: what is still ahead void, at the
                     * tick from here */
                    if (midiAheadRevise) {
                        midiAheadRevise(voiceKey(m, k), tick);
                    }
                    v.madeUs = 0;
                }
                v.reviseFromUs = 0;
                if (tick >= first) {
                    makeVoice(m, k, tick, false);
                }
            }
        }
        m.value = (newest != 0) ? newestValue : m.p.offset;
    }

    /* what every voice made ahead void from @p fromUs (a stop, a
     * suspension, the end) */
    void endVoices(Modulation &m, uint64_t fromUs)
    {
        if (!m.pool) {
            return;
        }
        for (uint8_t k = 0; k < MaxVoices; k++) {
            Voice &v = m.pool->voices[k];
            if (v.madeUs != 0) {
                if (midiAheadRevise && (v.madeUs >= fromUs)) {
                    midiAheadRevise(voiceKey(m, k), fromUs);
                }
                v.madeUs = 0;
            }
        }
    }

    /* when a voice's values end: an LFO's at its note's off, an ADSR's at
     * its release's end, an AD's after its decay (whatever the note does) */
    uint64_t voiceEndOf(const Modulation &m, const Voice &v)
    {
        if (m.kind == Kind::envelope && (m.p.sustain < 0)) {
            return (v.startUs + (uint64_t)llround(((double)m.p.attack + m.p.decay) * 1e6));
        }
        if (!v.released) {
            return (UINT64_MAX);
        }
        if (m.kind == Kind::lfo) {
            return (v.releaseUs);
        }
        return (v.releaseUs + (uint64_t)llround((double)m.p.release * 1e6));
    }

    Voice *voiceOf(Modulation &m, uint32_t id)
    {
        if (!m.pool || (id == 0)) {
            return (nullptr);
        }
        for (Voice &v : m.pool->voices) {
            if (v.used && (v.id == id)) {
                return (&v);
            }
        }
        return (nullptr);
    }

    /* whether a note of channel (1-16) and key starts a voice of @p m (its
     * note and channel filters) */
    bool voiceFilter(const Modulation &m, uint8_t channel, uint8_t key)
    {
        return (((m.noteChannel == 0) || (m.noteChannel == channel)) && ((m.note < 0) || (m.note == key)));
    }

    /* a voice for note @p id from @p startUs (its note on's time; placed:
     * when it went out, 0 not yet): a free one, else the oldest released,
     * else the oldest (stolen: what it made ahead void) */
    void startVoice(Modulation &m, uint32_t id, uint8_t channel, uint8_t key, uint8_t velocity,
                    uint64_t startUs, uint64_t placedUs, bool fromOut)
    {
        if (!m.pool || (id == 0) || voiceOf(m, id)) {
            return;
        }
        const uint64_t now = transport_micros64();
        __disable_irq();
        VoicePool &pool = *m.pool;
        int slot = -1, released = -1, oldest = -1;
        for (uint8_t k = 0; k < MaxVoices; k++) {
            const Voice &v = pool.voices[k];
            if (!v.used) {
                slot = k;
                break;
            }
            if (v.released && ((released < 0) || ((int32_t)(v.seq - pool.voices[released].seq) < 0))) {
                released = k;
            }
            if ((oldest < 0) || ((int32_t)(v.seq - pool.voices[oldest].seq) < 0)) {
                oldest = k;
            }
        }
        if (slot < 0) {
            slot = (released >= 0) ? released : oldest;
            Voice &old = pool.voices[slot];
            if ((old.madeUs != 0) && midiAheadRevise && (old.madeUs >= gridCeil(now))) {
                midiAheadRevise(voiceKey(m, (uint8_t)slot), gridCeil(now));
            }
            voicesStolen = voicesStolen + 1;
        }
        Voice &v = pool.voices[slot];
        v = Voice();
        v.used = true;
        v.fromOut = fromOut;
        v.id = id;
        v.seq = ++pool.seq;
        v.channel = (uint8_t)((channel - 1) & 0x0F);
        v.key = key & 0x7F;
        v.velocity = velocity;
        v.peak = 1.0f - m.p.velocity + m.p.velocity * (velocity / 127.0f);
        v.startUs = startUs;
        v.placedUs = placedUs;
        for (uint8_t i = 0; i < MaxTargets; i++) {
            v.last[i] = -1000;
        }
        v.endUs = voiceEndOf(m, v);
        voicesStarted = voicesStarted + 1;
        __enable_irq();
    }

    /* its note off at @p atUs: the release from where it is then; what was
     * made from then on made again */
    void releaseVoice(Modulation &m, Voice &v, uint64_t atUs)
    {
        if (v.released) {
            return;
        }
        __disable_irq();
        v.releaseLevel = voiceLevel(m.p, v, atUs);
        v.releaseUs = atUs;
        v.released = true;
        v.endUs = std::min(v.endUs, voiceEndOf(m, v));
        const uint64_t from = gridCeil(atUs);
        if ((v.reviseFromUs == 0) || (from < v.reviseFromUs)) {
            v.reviseFromUs = from;
        }
        voicesReleased = voicesReleased + 1;
        __enable_irq();
    }

    /* a mono expression target's notes changed at @p us: what it made
     * from then on made again */
    void askExprRevision(Modulation &m, uint64_t us)
    {
        const uint64_t from = gridCeil(us);
        __disable_irq();
        if ((m.exprReviseFromUs == 0) || (from < m.exprReviseFromUs)) {
            m.exprReviseFromUs = from;
        }
        __enable_irq();
    }

    bool hasExpression(const Modulation &m)
    {
        for (uint8_t i = 0; i < m.targetCount; i++) {
            if (m.targets[i].kind == TargetKind::expression) {
                return (true);
            }
        }
        return (false);
    }

    /* --- the lane lookahead (ANTON_HOST; docs/lane-lookahead-plan.md) ---
     *
     * While the host asks for a lookahead (hostLaneLookaheadUs), each
     * running modulation's pipe targets get their samples ahead of their
     * time: at each tick the grid times up to the tick plus the lookahead
     * not published yet (at a modulation's start, or after a stall, from
     * the tick: the past stays missing). The latest-value table and the
     * firmware's own subscribers keep the value at the tick
     * (pipe_sampleOut). An event that changes what was published (a
     * parameter change, a trigger, a release, a stop, the transport of a
     * synced one) is a revision: a marker from its time (the first grid
     * time not reached), then the samples again from there. Without a
     * lookahead the samples go at their tick, as before. */

    bool hasPipe(const Modulation &m)
    {
        for (uint8_t i = 0; i < m.targetCount; i++) {
            if (m.targets[i].kind == TargetKind::pipe) {
                return (true);
            }
        }
        return (false);
    }

    uint32_t lookaheadUs(void)
    {
#ifdef ANTON_HOST
        return (std::min(hostLaneLookaheadUs(), MaxLookaheadUs));
#else
        return (0);
#endif
    }

    /* a marker from @p fromUs on each pipe target (the lane changes there:
     * new samples follow, or none: a stop) */
    void markLanes(Modulation &m, uint64_t fromUs)
    {
        for (uint8_t i = 0; i < m.targetCount; i++) {
            const Target &t = m.targets[i];
            if (t.kind == TargetKind::pipe) {
                pipe_recordOut(*m.owner, t.pipeIndex, t.pipeHandle, 0, (uint32_t)fromUs, true);
            }
        }
        revisions = revisions + 1;
    }

    /* the main loop's events: what was published from the next grid time
     * on is revised at the next tick (interrupts masked by the caller, or
     * here) */
    void askRevision(Modulation &m, uint64_t now, bool masked)
    {
        const uint64_t from = gridCeil(now);
        if (!masked) {
            __disable_irq();
        }
        if ((m.reviseFromUs == 0) || (from < m.reviseFromUs)) {
            m.reviseFromUs = from;
        }
        if ((m.paramReviseFromUs == 0) || (from < m.paramReviseFromUs)) {
            m.paramReviseFromUs = from;
        }
        if ((m.exprReviseFromUs == 0) || (from < m.exprReviseFromUs)) {
            m.exprReviseFromUs = from;
        }
        if (m.pool) {
            /* every voice: from the next grid time */
            for (Voice &v : m.pool->voices) {
                if (v.used && ((v.reviseFromUs == 0) || (from < v.reviseFromUs))) {
                    v.reviseFromUs = from;
                }
            }
        }
        if (!masked) {
            __enable_irq();
        }
    }

    /* the transport the context follows as a line, for the samples made
     * ahead: the host's transport (its anchor: a position at a time and
     * the tempo, ahead of the clock pulses), else the pulses counted (as
     * the lock has the last one) at the clock's tempo; stopped, where it
     * stopped run on at the last tempo (as transport_beatsAt) */
    SyncLine lineOf(const PresetContext &context)
    {
        SyncLine l;
        TransportPosition p;
        transport_position(context, p, true);
        HostTransportAnchor a;
        if (transport_hostAnchor(context, a)) {
            l.key = 0x80000000u | a.gen;
            l.eventUs = a.genUs;
            if (a.rolling) {
                l.rolling = true;
                l.atUs = a.atUs;
                l.beats = a.beats;
                l.usPerBeat = 1.0 / a.beatsPerUs;
                l.holdUntilUs = a.atUs + PredictUs;
                return (l);
            }
        } else {
            l.key = p.epoch & 0x7FFFFFFFu;
            l.eventUs = p.epochUs;
            if (p.rolling) {
                l.rolling = true;
                l.beats = (double)p.pulses / 24.0;
                if (p.awaitingClock || (p.pulseLengthUs <= 0)) {
                    /* the position holds until the first clock */
                    l.atUs = p.pulseUs;
                    l.usPerBeat = 0;
                    l.holdUntilUs = UINT64_MAX;
                    return (l);
                }
                l.atUs = ((p.locked >= 2) ? p.lockedUs : p.pulseUs);
                l.usPerBeat = 24.0 * (double)p.pulseLengthUs;
                l.holdUntilUs = p.pulseUs
                                + (uint64_t)std::max(HoldPulses * (double)p.pulseLengthUs, 20000.0);
                l.lostAfterUs = p.pulseUs + (uint64_t)(2.0 * (double)p.pulseLengthUs + ClockLostSlackUs);
                return (l);
            }
        }
        l.rolling = false;
        l.atUs = p.stoppedUs;
        l.beats = p.stoppedBeats;
        l.usPerBeat = (p.pulseLengthUs > 0) ? 24.0 * (double)p.pulseLengthUs : 0;
        return (l);
    }

    /* one sample of each pipe target to the lanes' ring (@p g the
     * generator's value) */
    void recordLanes(Modulation &m, float g, uint64_t us)
    {
        for (uint8_t i = 0; i < m.targetCount; i++) {
            const Target &t = m.targets[i];
            if (t.kind == TargetKind::pipe) {
                pipe_recordOut(*m.owner, t.pipeIndex, t.pipeHandle, targetValue(m, t, g),
                               (uint32_t)us, false);
            }
        }
    }

    /* the interrupt's: the modulation's lane samples up to the tick plus
     * the lookahead, revised first where an event asked for it */
    void publishLanes(Modulation &m, uint64_t tick, uint64_t now, uint32_t ahead, bool reviseAll,
                      float generatedAtTick)
    {
        if (ahead == 0) {
            /* no lookahead: the tick's sample, as before (unless one was
             * published ahead for it while there was one) */
            m.reviseFromUs = 0;
            m.lineKnown = false;
            if (tick > m.publishedUs) {
                recordLanes(m, generatedAtTick, tick);
                m.publishedUs = tick;
            }
            return;
        }
        const bool synced = m.p.syncBeats > 0;
        SyncLine line;
        uint64_t from = 0;
        auto reviseAt = [&](uint64_t us) {
            us = std::max(us, tick);
            from = (from == 0) ? us : std::min(from, us);
        };
        if (reviseAll) {
            reviseAt(tick);
        }
        if (m.reviseFromUs != 0) {
            reviseAt(m.reviseFromUs);
            m.reviseFromUs = 0;
        }
        if (synced) {
            line = lineOf(*m.owner);
            if ((line.lostAfterUs != 0) && (tick > line.lostAfterUs)) {
                /* the MIDI clock stopped without a Stop: what was predicted
                 * past now is revoked (a marker, nothing after it: the lane
                 * holds, as after Stop) and nothing is made until a pulse
                 * comes again */
                if (!m.clockLost) {
                    m.clockLost = true;
                    clockLosses = clockLosses + 1;
                    if (m.publishedUs >= tick) {
                        markLanes(m, tick);
                    }
                    m.publishedUs = tick;
                }
                m.reviseFromUs = 0;
                return;
            }
            if (m.clockLost) {
                /* pulses again: from the tick on, on the line they give */
                m.clockLost = false;
                m.line = line;
                m.lineKnown = true;
            }
            if (m.lineKnown) {
                if (line.key != m.line.key) {
                    /* a start, stop or relocation: from when it came */
                    reviseAt(gridCeil(line.eventUs));
                } else if (m.publishedUs > tick) {
                    /* a tempo change, the clock's drift: where the last
                     * sample published is now against where it was made */
                    const double drift = fabs(line.beatsAt(m.publishedUs) - m.line.beatsAt(m.publishedUs))
                                         * std::max(line.usPerBeat, m.line.usPerBeat);
                    if (drift > DriftUs) {
                        reviseAt(tick);
                    }
                }
            }
            if ((from != 0) || !m.lineKnown) {
                m.line = line;
                m.lineKnown = true;
            }
        } else {
            m.lineKnown = false;
        }
        /* (at most one revision a tick: every event since the last tick
         * is in this one, from the earliest of their times) */
        const uint64_t prior = m.publishedUs;
        if ((from != 0) && (m.publishedUs >= from)) {
            markLanes(m, from);
            m.publishedUs = from - TickUs;
        }
        uint64_t end = tick + (uint64_t)(ahead / TickUs) * TickUs;
        if (synced && line.rolling && (line.holdUntilUs < end)) {
            /* not far past the latest position: the rest when it comes */
            end = line.holdUntilUs - (line.holdUntilUs % TickUs);
        }
        const uint64_t start = std::max(m.publishedUs + TickUs, tick);
        for (uint64_t t = start; t <= end; t += TickUs) {
            recordLanes(m, generate(m, t, true, synced ? &line : nullptr), t);
            if (t > now) {
                aheadSamples = aheadSamples + 1;
            }
            if (t <= prior) {
                revisedRecords = revisedRecords + 1;
            }
            m.publishedUs = t;
        }
    }

    /* --- the Lua side --- */

    /* the schedule.now() clock (millis(), ms) and the engine's micros64
     * count from the same origin: millis() is micros64 / 1000, modulo 2^32
     * (it wraps after 49 days). A time on that clock (with a fraction) as
     * micros64, and back */
    uint64_t usFromMs(double ms)
    {
        const uint64_t now = transport_micros64();
        const double nowMs = (double)(uint32_t)(now / 1000);
        return ((uint64_t)((int64_t)(now - now % 1000) + (int64_t)llround((ms - nowMs) * 1000.0)));
    }

    double msFromUs(uint64_t us)
    {
        return ((double)(uint32_t)(us / 1000) + (double)(us % 1000) / 1000.0);
    }

    Modulation *fromHandle(lua_State *L, int index)
    {
        Handle *h = static_cast<Handle *>(luaL_checkudata(L, index, MetaName));
        if (h->index >= MaxModulations) {
            return (nullptr);
        }
        Modulation &m = modulations[h->index];
        if (!m.used || (m.id != h->id) || (m.owner != &ctx(L))) {
            return (nullptr);
        }
        return (&m);
    }

    /* "1/4" (a quarter note: 1 beat), "1/8T", "1/4." (dotted), "2 bars",
     * a number of beats */
    double parseSync(lua_State *L, int index)
    {
        if (lua_isboolean(L, index) && !lua_toboolean(L, index)) {
            return (0);
        }
        if (lua_type(L, index) == LUA_TNUMBER) {
            const double beats = lua_tonumber(L, index);
            luaL_argcheck(L, beats >= 0 && beats <= 1024, 1, "failed: sync beats out of range (0-1024)");
            return (beats);
        }
        const char *text = luaL_checkstring(L, index);
        /* the denominator a whole number: "%lf" would take "4." of "1/4."
         * as 4.0, losing the dot (a dotted division read as straight) */
        double n = 0;
        int d = 0;
        char rest[16] = "";
        double beats = 0;
        /* (the number in the C locale, whatever the host's: luaconf.h) */
        char *after = (char *)text;
        n = anton_lua_str2number(text, &after, 0);
        const bool number = after != text;
        if (number && sscanf(after, "/%d%15s", &d, rest) >= 1) {
            luaL_argcheck(L, n > 0 && d > 0, 1, "failed: sync: a division such as \"1/4\"");
            beats = 4.0 * n / d;
        } else if (number && sscanf(after, " %15s", rest) == 1
                   && (strncmp(rest, "bar", 3) == 0)) {
            luaL_argcheck(L, n > 0, 1, "failed: sync: a number of bars such as \"2 bars\"");
            beats = 4.0 * n;
            rest[0] = '\0';
        } else {
            luaL_error(L, "failed: sync: \"1/4\", \"1/8T\", \"1/4.\", \"2 bars\" or beats");
        }
        if (strcmp(rest, "T") == 0 || strcmp(rest, "t") == 0) {
            beats *= 2.0 / 3.0;
        } else if (strcmp(rest, ".") == 0) {
            beats *= 1.5;
        } else if (rest[0] != '\0') {
            luaL_error(L, "failed: sync: unknown suffix \"%s\"", rest);
        }
        luaL_argcheck(L, beats <= 1024, 1, "failed: sync longer than 1024 beats");
        return (beats);
    }

    bool parseShape(const char *name, Shape &shape)
    {
        static const struct {
            const char *name;
            Shape shape;
        } names[] = { { "sine", Shape::sine },
                      { "triangle", Shape::triangle },
                      { "saw", Shape::sawUp },
                      { "sawup", Shape::sawUp },
                      { "ramp", Shape::sawDown },
                      { "sawdown", Shape::sawDown },
                      { "square", Shape::square },
                      { "random", Shape::sampleHold },
                      { "samplehold", Shape::sampleHold },
                      { "smooth", Shape::smoothRandom },
                      { "smoothrandom", Shape::smoothRandom },
                      { "table", Shape::table } };
        for (const auto &n : names) {
            if (strcmp(n.name, name) == 0) {
                shape = n.shape;
                return (true);
            }
        }
        return (false);
    }

    const char *shapeName(Shape shape)
    {
        switch (shape) {
            case Shape::sine:
                return ("sine");
            case Shape::triangle:
                return ("triangle");
            case Shape::sawUp:
                return ("saw");
            case Shape::sawDown:
                return ("ramp");
            case Shape::square:
                return ("square");
            case Shape::sampleHold:
                return ("random");
            case Shape::smoothRandom:
                return ("smooth");
            case Shape::table:
                return ("table");
        }
        return ("sine");
    }

    /* a number field of the options table at @p index, if present */
    bool optNumber(lua_State *L, int index, const char *key, double &out, double low, double high)
    {
        lua_getfield(L, index, key);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            return (false);
        }
        if (!lua_isnumber(L, -1)) {
            luaL_error(L, "failed: %s must be a number", key);
        }
        const double v = lua_tonumber(L, -1);
        lua_pop(L, 1);
        if (!(v >= low && v <= high)) {
            char text[96];
            snprintf(text, sizeof text, "failed: %s %g is out of range (%g-%g)", key, v, low, high);
            luaL_error(L, "%s", text);
        }
        out = v;
        return (true);
    }

    bool optBoolean(lua_State *L, int index, const char *key, bool &out)
    {
        lua_getfield(L, index, key);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            return (false);
        }
        out = lua_toboolean(L, -1);
        lua_pop(L, 1);
        return (true);
    }

    /* an array of 1..256 numbers at the field @p key: allocated */
    float *optPoints(lua_State *L, int index, const char *key, uint16_t minimum, uint16_t &count)
    {
        lua_getfield(L, index, key);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            return (nullptr);
        }
        if (!lua_istable(L, -1)) {
            luaL_error(L, "failed: %s must be a table of numbers", key);
        }
        const lua_Integer n = (lua_Integer)lua_rawlen(L, -1);
        if ((n < minimum) || (n > MaxPoints)) {
            luaL_error(L, "failed: %s takes %d to %d numbers", key, (int)minimum, (int)MaxPoints);
        }
        /* checked before anything is allocated: an error must not leak */
        for (lua_Integer i = 1; i <= n; i++) {
            lua_rawgeti(L, -1, i);
            if (!lua_isnumber(L, -1)) {
                luaL_error(L, "failed: %s[%d] is not a number", key, (int)i);
            }
            lua_pop(L, 1);
        }
        float *points = static_cast<float *>(malloc(sizeof(float) * (size_t)n));
        if (!points) {
            luaL_error(L, "failed: no memory for %s", key);
        }
        for (lua_Integer i = 1; i <= n; i++) {
            lua_rawgeti(L, -1, i);
            points[i - 1] = (float)lua_tonumber(L, -1);
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        count = (uint16_t)n;
        return (points);
    }

    /* the options both the constructors and set{} take, into @p p (and the
     * points into @p points): raises on a bad one, before anything is
     * changed */
    void readParams(lua_State *L,
                    int index,
                    Kind kind,
                    Params &p,
                    bool &rateChanged,
                    bool &started,
                    double &startMs)
    {
        double v;
        rateChanged = false;
        started = false;
        if (optNumber(L, index, "start", v, -1e12, 1e12)) {
            started = true;
            startMs = v;
        }

        lua_getfield(L, index, "shape");
        if (!lua_isnil(L, -1)) {
            if (kind != Kind::lfo) {
                luaL_error(L, "failed: shape is an LFO's");
            }
            const char *name = luaL_checkstring(L, -1);
            if (!parseShape(name, p.shape)) {
                luaL_error(L, "failed: unknown shape \"%s\"", name);
            }
        }
        lua_pop(L, 1);
        if (optNumber(L, index, "rate", v, 0.0001, 1000)) {
            p.rateHz = v;
            rateChanged = true;
        }
        lua_getfield(L, index, "sync");
        if (!lua_isnil(L, -1)) {
            p.syncBeats = parseSync(L, lua_gettop(L));
            rateChanged = true;
        }
        lua_pop(L, 1);
        if (optNumber(L, index, "phase", v, -1000, 1000)) {
            p.phase = v;
        }
        if (optNumber(L, index, "depth", v, -1e6, 1e6)) {
            p.depth = (float)v;
        }
        if (optNumber(L, index, "offset", v, -1e6, 1e6)) {
            p.offset = (float)v;
        }
        if (optNumber(L, index, "width", v, 0, 1)) {
            p.width = std::max(0.001f, std::min(0.999f, (float)v));
        }
        optBoolean(L, index, "bipolar", p.bipolar);
        if (optNumber(L, index, "glide", v, 0, 1)) {
            p.glide = (float)v;
        }
        if (optNumber(L, index, "seed", v, 0, 4294967295.0)) {
            p.seed = (uint32_t)v;
        }
        if (kind == Kind::envelope) {
            if (optNumber(L, index, "attack", v, 0, 600)) {
                p.attack = (float)v;
            }
            if (optNumber(L, index, "decay", v, 0, 600)) {
                p.decay = (float)v;
            }
            lua_getfield(L, index, "sustain");
            const bool noSustain = lua_isboolean(L, -1) && !lua_toboolean(L, -1);
            lua_pop(L, 1);
            if (noSustain) {
                p.sustain = -1;
            } else if (optNumber(L, index, "sustain", v, 0, 1)) {
                p.sustain = (float)v;
            }
            if (optNumber(L, index, "release", v, 0, 600)) {
                p.release = (float)v;
            }
            lua_getfield(L, index, "velocity");
            if (lua_isboolean(L, -1)) {
                p.velocity = lua_toboolean(L, -1) ? 1.0f : 0.0f;
            } else if (!lua_isnil(L, -1)) {
                const lua_Number amount = luaL_checknumber(L, -1);
                luaL_argcheck(L, (amount >= 0) && (amount <= 1), 1, "failed: velocity out of range (0-1)");
                p.velocity = (float)amount;
            }
            lua_pop(L, 1);
            optBoolean(L, index, "legato", p.legato);
        }
    }

    /* the range of the modulation's output declared on its pipes (the host's
     * lanes report it from the start): the generator's own range (an LFO's
     * and an envelope's by bipolar, the steps' from their values) through
     * offset + depth, as the smallest of the generator's range (0..1 for a
     * unipolar one), -1..1, or none when it fits neither */
    PipeRange outputRange(const Modulation &m)
    {
        float lo = m.p.bipolar ? -1.0f : 0.0f;
        float hi = 1.0f;
        bool unipolar = !m.p.bipolar;
        if (m.kind == Kind::steps) {
            unipolar = true;
            lo = hi = 0;
            for (uint16_t i = 0; m.points && (i < m.count); i++) {
                lo = (i == 0) ? m.points[i] : std::min(lo, m.points[i]);
                hi = (i == 0) ? m.points[i] : std::max(hi, m.points[i]);
            }
        }
        float a = m.p.offset + m.p.depth * lo;
        float b = m.p.offset + m.p.depth * hi;
        if (a > b) {
            std::swap(a, b);
        }
        constexpr float slack = 1e-6f;
        if (unipolar && (a >= -slack) && (b <= 1.0f + slack)) {
            return (PipeRange::unipolar);
        }
        if ((a >= -1.0f - slack) && (b <= 1.0f + slack)) {
            return (PipeRange::bipolar);
        }
        return (PipeRange::none);
    }

    void declareRanges(Modulation &m)
    {
        const PipeRange range = outputRange(m);
        for (uint8_t i = 0; i < m.targetCount; i++) {
            const Target &t = m.targets[i];
            if (t.kind == TargetKind::pipe) {
                pipe_declareRange(*m.owner, t.pipeIndex, t.pipeHandle,
                                  (t.output == 0)              ? range
                                  : outputBipolar(t.output) ? PipeRange::bipolar
                                                               : PipeRange::unipolar);
            }
        }
    }

    void releaseTarget(lua_State *L, Target &t)
    {
        if ((t.kind == TargetKind::callback) && (t.ref != LUA_NOREF) && L) {
            luaL_unref(L, LUA_REGISTRYINDEX, t.ref);
        }
        t = Target();
    }

    /* one target table at the top of the stack into @p t */
    /* @p outputs: whether the slot has a host's outputs ({output = N}
     * feeds them; without, an output target stays inert, TargetKind::none,
     * and its name goes to @p inertLabel when that is still empty) */
    void readTarget(lua_State *L, PresetContext &context, Target &t, const char *defaultLabel,
                    bool outputs, char *inertLabel)
    {
        const int index = lua_gettop(L);
        if (!lua_istable(L, index)) {
            luaL_error(L, "failed: a target is a table: {pipe=}, {output=}, {control=}, "
                          "{device=, type=, number=} or {fn=}");
        }
        double v;
        lua_getfield(L, index, "output");
        if (!lua_isnil(L, -1)) {
            const lua_Integer output = luaL_checkinteger(L, -1);
            if ((output < 1) || (output > (lua_Integer)MaxOutputs)) {
                luaL_error(L, "failed: output must be 1-%d", (int)MaxOutputs);
            }
            lua_pop(L, 1);
            lua_getfield(L, index, "name");
            size_t length = 0;
            const char *label = lua_isnil(L, -1) ? nullptr : luaL_checklstring(L, -1, &length);
            if (label && ((length == 0) || (length > MaxPipeName))) {
                luaL_error(L, "failed: an output's name must be 1-31 characters");
            }
            t.output = (uint8_t)output;
            if (!outputs) {
                /* no outputs of a host's (not in anton.lv2): inert; its
                 * name kept for a modulation that has no pipe of its own
                 * (readTargets) */
                if (inertLabel && !inertLabel[0]) {
                    snprintf(inertLabel, MaxPipeName + 1, "%s", label ? label : defaultLabel);
                }
                lua_pop(L, 1);
                return;
            }
            char name[8];
            snprintf(name, sizeof(name), "out%d", (int)output);
            t.kind = TargetKind::pipe;
            t.pipeIndex = pipe_acquireFor(context, name, &t.pipeHandle);
            if (t.pipeIndex < 0) {
                luaL_error(L, "failed: no free data pipe (16 in use)");
            }
            pipe_declareLabel(context, t.pipeIndex, t.pipeHandle, label ? label : defaultLabel);
            lua_pop(L, 1);
            return;
        }
        lua_pop(L, 1);
        lua_getfield(L, index, "pipe");
        if (!lua_isnil(L, -1)) {
            size_t length = 0;
            const char *name = luaL_checklstring(L, -1, &length);
            if ((length == 0) || (length > MaxPipeName)) {
                luaL_error(L, "failed: the pipe name must be 1-31 characters");
            }
            t.kind = TargetKind::pipe;
            t.pipeIndex = pipe_acquireFor(context, name, &t.pipeHandle);
            if (t.pipeIndex < 0) {
                luaL_error(L, "failed: no free data pipe (16 in use)");
            }
            lua_pop(L, 1);
            return;
        }
        lua_pop(L, 1);

        lua_getfield(L, index, "expression");
        if (!lua_isnil(L, -1)) {
            /* every note the preset plays (its patterns', its script's):
             * that expression of each, from the modulation's value */
            const char *name = luaL_checkstring(L, -1);
            const uint8_t kind = (!strcmp(name, "pitch") || !strcmp(name, "bend")) ? 1
                                 : !strcmp(name, "pressure")                       ? 2
                                 : !strcmp(name, "timbre")                         ? 3
                                                                                   : 0;
            if (kind == 0) {
                luaL_error(L, "failed: expression is \"pitch\", \"pressure\" or \"timbre\"");
            }
            lua_pop(L, 1);
            double range = 2;
            optNumber(L, index, "range", range, 0, 48);
            double hz = DefaultOutputHz;
            optNumber(L, index, "rate", hz, 0.1, MaxOutputHz);
            t.kind = TargetKind::expression;
            t.exprKind = kind;
            t.exprRange = (float)range;
            t.intervalUs = (uint32_t)lround(1000000.0 / hz);
            return;
        }
        lua_pop(L, 1);

        lua_getfield(L, index, "fn");
        if (!lua_isnil(L, -1)) {
            luaL_checktype(L, -1, LUA_TFUNCTION);
            double hz = DefaultCallbackHz;
            optNumber(L, index, "rate", hz, 0.1, MaxCallbackHz);
            t.kind = TargetKind::callback;
            t.intervalMs = (uint32_t)lround(1000.0 / hz);
            lua_pushvalue(L, -1);
            t.ref = luaL_ref(L, LUA_REGISTRYINDEX);
            lua_pop(L, 1);
            return;
        }
        lua_pop(L, 1);

        /* a parameter: by control (its value's message) or by message */
        Message message;
        bool found = false;
        lua_getfield(L, index, "control");
        if (!lua_isnil(L, -1)) {
            const lua_Integer controlId = luaL_checkinteger(L, -1);
            lua_getfield(L, index, "value");
            const char *valueId = lua_isnil(L, -1) ? "value" : luaL_checkstring(L, -1);
            lua_pop(L, 1);
            if (!context.preset || (controlId < 1) || (controlId > 1023)) {
                luaL_error(L, "failed: no control %d", (int)controlId);
            }
            const Control &control = context.preset->getControl((uint16_t)controlId);
            const ControlValue *cv = control.isValid() ? control.findValueByValueId(valueId)
                                                       : nullptr;
            if (!cv) {
                luaL_error(L, "failed: control %d has no value \"%s\"", (int)controlId, valueId);
            }
            message = cv->message;
            found = true;
        }
        lua_pop(L, 1);
        if (!found) {
            lua_getfield(L, index, "device");
            const bool byMessage = !lua_isnil(L, -1);
            lua_pop(L, 1);
            if (!byMessage) {
                luaL_error(L, "failed: a target is {pipe=}, {output=}, {control=}, {device=, "
                              "type=, number=} or {fn=}");
            }
            lua_getfield(L, index, "device");
            const int deviceId = luaLE_checkDeviceId(L, lua_gettop(L));
            lua_getfield(L, index, "type");
            const int type = luaLE_checkParameterType(L, lua_gettop(L));
            lua_getfield(L, index, "number");
            const uint16_t number =
                lua_isnil(L, -1) ? 0 : (uint16_t)luaLE_checkParameterNumber(L, lua_gettop(L));
            lua_pop(L, 3);
            LookupEntry *entry =
                context.map ? context.map->get((uint8_t)deviceId, (Message::Type)type, number)
                            : nullptr;
            if (!entry) {
                luaL_error(L,
                           "failed: no parameter device %d type %d number %d in the preset",
                           deviceId,
                           type,
                           (int)number);
            }
            message = entry->getMessage();
        }
        switch (message.getType()) {
            case Message::Type::cc7:
            case Message::Type::cc14:
            case Message::Type::nrpn:
            case Message::Type::rpn:
            case Message::Type::pitchbend:
            case Message::Type::atchannel:
            case Message::Type::atpoly:
                break;
            default:
                luaL_error(L,
                           "failed: a parameter of type %d cannot be modulated (CC, CC14, NRPN, "
                           "RPN, pitch bend, aftertouch)",
                           (int)message.getType());
        }
        const Device &device = context.preset->getDevice(message.getDeviceId());
        if (!device.isValid()) {
            luaL_error(L, "failed: the parameter's device %d does not exist", (int)message.getDeviceId());
        }
        t.kind = TargetKind::parameter;
        t.deviceId = message.getDeviceId();
        t.type = message.getType();
        t.number = message.getParameterNumber();
        t.interfaceMask = device.getInterfaceMask();
        t.port = device.getPort();
        t.channel = device.getChannel();
        t.lsbFirst = message.getLsbFirst();
        t.resetRpn = message.getResetRpn();
        t.min = message.getMidiMin();
        t.max = message.getMidiMax();
        if (t.max < t.min) {
            std::swap(t.min, t.max);
        }
        lua_getfield(L, index, "mode");
        if (!lua_isnil(L, -1)) {
            const char *mode = luaL_checkstring(L, -1);
            if (strcmp(mode, "set") == 0) {
                t.absolute = true;
            } else if (strcmp(mode, "modulate") != 0) {
                luaL_error(L, "failed: mode is \"modulate\" or \"set\"");
            }
        }
        lua_pop(L, 1);
        /* its output rate: at most this many messages a second */
        double hz = DefaultOutputHz;
        optNumber(L, index, "rate", hz, 0.1, MaxOutputHz);
        t.intervalUs = (uint32_t)lround(1000000.0 / hz);
        t.base = t.min;
        LookupEntry *entry = context.map ? context.map->get(t.deviceId, t.type, t.number) : nullptr;
        if (entry && (entry->getMidiValue() != MIDI_VALUE_DO_NOT_SEND)) {
            t.base = entry->getMidiValue();
        }
    }

    /* the targets field: one target table or an array of them */
    void readTargets(lua_State *L, int index, PresetContext &context, Modulation &m)
    {
        lua_getfield(L, index, "target");
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            return;
        }
        if (!lua_istable(L, -1)) {
            luaL_error(L, "failed: target is a table");
        }
        const int list = lua_gettop(L);
        lua_rawgeti(L, list, 1);
        const bool array = lua_istable(L, -1);
        lua_pop(L, 1);
        const lua_Integer n = array ? (lua_Integer)lua_rawlen(L, list) : 1;
        if (n > MaxTargets) {
            luaL_error(L, "failed: at most %d targets", (int)MaxTargets);
        }
        /* the outputs: anton.lv2's (the slot has a host-I/O port), asked
         * once, when the modulation is made */
        const bool outputs = pipe_outputsAvailable(context);
        char inertLabel[MaxPipeName + 1] = "";
        for (lua_Integer i = 1; i <= n; i++) {
            if (array) {
                lua_rawgeti(L, list, i);
            } else {
                lua_pushvalue(L, list);
            }
            readTarget(L,
                       context,
                       m.targets[m.targetCount],
                       (m.kind == Kind::lfo)        ? "LFO"
                       : (m.kind == Kind::envelope) ? "Envelope"
                                                    : "Steps",
                       outputs,
                       inertLabel);
            m.targetCount++;
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        if (outputs || !inertLabel[0]) {
            return;
        }
        /* outside the plugin a modulation that goes only to outputs (no
         * pipe of its own) still has its signal as a lane: one ordinary
         * pipe named after its (first) output's name */
        Target *first = nullptr;
        for (uint8_t i = 0; i < m.targetCount; i++) {
            Target &t = m.targets[i];
            if (t.kind == TargetKind::pipe) {
                return;
            }
            if (!first && (t.kind == TargetKind::none) && (t.output != 0)) {
                first = &t;
            }
        }
        if (first) {
            first->kind = TargetKind::pipe;
            first->output = 0;
            first->pipeIndex = pipe_acquireFor(context, inertLabel, &first->pipeHandle);
            if (first->pipeIndex < 0) {
                luaL_error(L, "failed: no free data pipe (16 in use)");
            }
        }
    }

    void freeModulation(lua_State *L, Modulation &m)
    {
        float *points = m.points;
        const uint64_t now = transport_micros64();
        __disable_irq();
        /* its lanes' samples published ahead end here: a marker from the
         * next grid time, nothing after it */
        if (m.owner && (m.publishedUs >= gridCeil(now))) {
            markLanes(m, gridCeil(now));
        }
        m.publishedUs = 0;
        for (uint8_t i = 0; i < m.targetCount; i++) {
            if (m.targets[i].kind == TargetKind::parameter) {
                endAhead(m, i, gridCeil(now));
            } else if ((m.targets[i].kind == TargetKind::expression) && !m.perNote) {
                endExprAhead(m, i, gridCeil(now));
            }
        }
        /* and what its voices made ahead */
        endVoices(m, gridCeil(now));
        VoicePool *pool = m.pool;
        if (m.poolIndex >= 0) {
            poolsUsed = (uint16_t)(poolsUsed & ~(1u << m.poolIndex));
        }
        m.pool = nullptr;
        m.poolIndex = -1;
        m.perNote = false;
        m.used = false;
        m.points = nullptr;
        m.count = 0;
        __enable_irq();
        for (uint8_t i = 0; i < m.targetCount; i++) {
            releaseTarget(L, m.targets[i]);
        }
        m.targetCount = 0;
        free(points);
        free(pool);
        m.owner = nullptr;
    }

    void pushHandle(lua_State *L, uint8_t index, uint32_t id)
    {
        Handle *h = static_cast<Handle *>(lua_newuserdata(L, sizeof(Handle)));
        h->index = index;
        h->id = id;
        luaL_setmetatable(L, MetaName);
    }

    /* the trigger of an envelope (its level now as the start) */
    void triggerEnvelope(Modulation &m, uint64_t now, float velocity)
    {
        const float level = envelopeLevel(m, now);
        __disable_irq();
        m.startLevel = std::min(1.0f, std::max(0.0f, level));
        m.triggerUs = now;
        m.triggered = true;
        m.released = false;
        m.peak = 1.0f - m.p.velocity + m.p.velocity * velocity;
        askRevision(m, now, true);
        __enable_irq();
    }

    bool notesHeld(const Modulation &m)
    {
        uint32_t any = 0;
        for (const uint32_t word : m.heldNotes) {
            any |= word;
        }
        return (any != 0);
    }

    void releaseEnvelope(Modulation &m, uint64_t now)
    {
        if (!m.triggered || m.released) {
            return;
        }
        const float level = envelopeLevel(m, now);
        __disable_irq();
        m.releaseLevel = level;
        m.releaseUs = now;
        m.released = true;
        askRevision(m, now, true);
        __enable_irq();
    }

    void dropScratch(lua_State *L, Modulation &scratch)
    {
        /* a target half read (its reference taken) is the one after the
         * last counted */
        const uint8_t touched = std::min<uint8_t>(MaxTargets, scratch.targetCount + 1);
        for (uint8_t i = 0; i < touched; i++) {
            releaseTarget(L, scratch.targets[i]);
        }
        scratch.targetCount = 0;
        free(scratch.points);
        scratch.points = nullptr;
    }

    /* what may raise after something was taken (a pipe, a reference, the
     * points), run protected: the scratch is given back on an error */
    int readTaken(lua_State *L)
    {
        Modulation &m = *static_cast<Modulation *>(lua_touserdata(L, 1));
        readTargets(L, 2, *m.owner, m);
        uint16_t count = 0;
        if (m.kind == Kind::lfo) {
            m.points = optPoints(L, 2, "table", 2, count);
            m.count = count;
            if (m.points) {
                m.p.shape = Shape::table;
            } else if (m.p.shape == Shape::table) {
                luaL_error(L, "failed: shape \"table\" needs table={...}");
            }
        } else if (m.kind == Kind::steps) {
            m.points = optPoints(L, 2, "values", 1, count);
            m.count = count;
            if (!m.points) {
                luaL_error(L, "failed: steps need values={...} (1-256 numbers)");
            }
        }
        return (0);
    }

    int make(lua_State *L, Kind kind, const char *api)
    {
        LUA_PAINT_PURITY(L, api);
        luaL_checktype(L, 1, LUA_TTABLE);
        PresetContext &context = ctx(L);

        uint8_t own = 0;
        int slot = -1;
        for (uint8_t i = 0; i < MaxModulations; i++) {
            if (modulations[i].used && (modulations[i].owner == &context)) {
                own++;
            } else if (!modulations[i].used && (slot < 0)) {
                slot = i;
            }
        }
        if ((own >= MaxPerContext) || (slot < 0)) {
            return (luaL_error(L,
                               "failed: too many modulations (%d a preset, %d in all)",
                               (int)MaxPerContext,
                               (int)MaxModulations));
        }

        /* read and checked into a scratch copy first: an error leaves the
         * table as it was. What only checks comes first (it may raise
         * freely), what takes something runs protected. */
        Modulation scratch;
        scratch.kind = kind;
        scratch.owner = &context;
        if (kind == Kind::envelope) {
            scratch.p.bipolar = false;
        }
        if (kind == Kind::steps) {
            scratch.p.rateHz = 4;
        }
        bool rateChanged = false;
        bool started = false;
        double startMs = 0;
        readParams(L, 1, kind, scratch.p, rateChanged, started, startMs);
        /* per note (API 26): a voice for each note followed */
        optBoolean(L, 1, "perNote", scratch.perNote);
        lua_getfield(L, 1, "notes");
        if (!lua_isnil(L, -1)) {
            const char *name = luaL_checkstring(L, -1);
            if (!scratch.perNote) {
                luaL_error(L, "failed: notes is a per-note modulation's (perNote = true)");
            }
            scratch.notesFollowed = !strcmp(name, "in")     ? NotesIn
                                    : !strcmp(name, "out")  ? NotesOut
                                    : !strcmp(name, "both") ? NotesBoth
                                                            : 0;
            if (scratch.notesFollowed == 0) {
                luaL_error(L, "failed: notes is \"in\", \"out\" or \"both\"");
            }
        }
        lua_pop(L, 1);
        if (scratch.perNote) {
            if (kind == Kind::steps) {
                luaL_error(L, "failed: per-note modulations are envelopes and LFOs");
            }
            if (scratch.p.syncBeats > 0) {
                luaL_error(L, "failed: a per-note LFO runs from each note's start (no sync)");
            }
            if (scratch.p.legato) {
                luaL_error(L, "failed: a per-note envelope has a voice a note (no legato)");
            }
            if (started) {
                luaL_error(L, "failed: a per-note modulation starts at each note (no start)");
            }
        }
        if ((kind == Kind::envelope) || scratch.perNote) {
            lua_getfield(L, 1, "note");
            if (lua_isboolean(L, -1)) {
                scratch.note = lua_toboolean(L, -1) ? -1 : -2;
            } else if (!lua_isnil(L, -1)) {
                const lua_Integer note = luaL_checkinteger(L, -1);
                luaL_argcheck(L, (note >= 0) && (note <= 127), 1, "failed: note must be 0-127 or true");
                scratch.note = (int16_t)note;
            }
            lua_pop(L, 1);
            lua_getfield(L, 1, "channel");
            if (!lua_isnil(L, -1)) {
                const lua_Integer channel = luaL_checkinteger(L, -1);
                luaL_argcheck(L, (channel >= 1) && (channel <= 16), 1, "failed: channel must be 1-16");
                scratch.noteChannel = (uint8_t)channel;
            }
            lua_pop(L, 1);
        }

        const int top = lua_gettop(L);
        lua_pushcfunction(L, readTaken);
        lua_pushlightuserdata(L, &scratch);
        lua_pushvalue(L, 1);
        if (lua_pcall(L, 2, 0, 0) != LUA_OK) {
            dropScratch(L, scratch);
            return (lua_error(L));
        }
        lua_settop(L, top);
        if (scratch.perNote) {
            /* its targets each note's expressions; its voices and their
             * keys */
            const char *refused = nullptr;
            for (uint8_t i = 0; i < scratch.targetCount; i++) {
                if (scratch.targets[i].kind != TargetKind::expression) {
                    refused = "failed: a per-note modulation's targets are {expression = kind}";
                }
            }
            int index = -1;
            for (int i = 0; (i < MaxPerNote) && !refused; i++) {
                if (!(poolsUsed & (1u << i))) {
                    index = i;
                    break;
                }
            }
            if (!refused && (index < 0)) {
                refused = "failed: too many per-note modulations (16 in all)";
            }
            VoicePool *pool = refused ? nullptr : static_cast<VoicePool *>(calloc(1, sizeof(VoicePool)));
            if (!refused && !pool) {
                refused = "failed: no memory for the voices";
            }
            if (refused) {
                dropScratch(L, scratch);
                return (luaL_error(L, "%s", refused));
            }
            new (pool) VoicePool();
            scratch.pool = pool;
            scratch.poolIndex = (int8_t)index;
            poolsUsed = (uint16_t)(poolsUsed | (1u << index));
        }

        const uint64_t now = transport_micros64();
        Modulation &m = modulations[slot];
        scratch.id = ++lastId;
        scratch.anchorUs = started ? usFromMs(startMs) : now;
        scratch.anchorPhase = 0;
        scratch.generated = generate(scratch, now, false);
        scratch.value = scratch.p.offset + scratch.p.depth * scratch.generated;
        scratch.valueUs = now;
        scratch.samples = 0;
        scratch.used = true;
        __disable_irq();
        m = scratch;
        __enable_irq();
        declareRanges(m);
        pushHandle(L, (uint8_t)slot, m.id);
        return (1);
    }

    int modulation_lfo(lua_State *L)
    {
        return (make(L, Kind::lfo, "modulation.lfo"));
    }

    int modulation_envelope(lua_State *L)
    {
        return (make(L, Kind::envelope, "modulation.envelope"));
    }

    int modulation_steps(lua_State *L)
    {
        return (make(L, Kind::steps, "modulation.steps"));
    }

    int modulation_stopAll(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "modulation.stopAll");
        PresetContext &context = ctx(L);
        int stopped = 0;
        for (Modulation &m : modulations) {
            if (m.used && (m.owner == &context)) {
                freeModulation(L, m);
                stopped++;
            }
        }
        /* and its patterns, their notes off */
        stopped += pattern_removeAll(L);
        lua_pushinteger(L, stopped);
        return (1);
    }

    int modulation_position(lua_State *L)
    {
        bool rolling = false;
        float bpm = 0;
        const double beats = transport_beatsAt(ctx(L), transport_micros64(), &rolling, &bpm);
        lua_pushnumber(L, beats);
        lua_pushboolean(L, rolling);
        lua_pushnumber(L, bpm);
        return (3);
    }

    int modulation_stats(lua_State *L)
    {
        PresetContext &context = ctx(L);
        int active = 0, own = 0;
        for (const Modulation &m : modulations) {
            active += m.used ? 1 : 0;
            own += (m.used && (m.owner == &context)) ? 1 : 0;
        }
        lua_createtable(L, 0, 32);
        lua_pushinteger(L, 1000000 / TickUs);
        lua_setfield(L, -2, "rate");
        lua_pushinteger(L, own);
        lua_setfield(L, -2, "active");
        lua_pushinteger(L, active);
        lua_setfield(L, -2, "allActive");
        lua_pushinteger(L, (lua_Integer)totalSamples);
        lua_setfield(L, -2, "samples");
        lua_pushinteger(L, (lua_Integer)missedTicks);
        lua_setfield(L, -2, "missed");
        lua_pushinteger(L, (lua_Integer)sentMessages);
        lua_setfield(L, -2, "sent");
        lua_pushinteger(L, (lua_Integer)coalescedSamples);
        lua_setfield(L, -2, "coalesced");
        lua_pushinteger(L, (lua_Integer)droppedMessages);
        lua_setfield(L, -2, "dropped");
        lua_pushinteger(L, (lua_Integer)callbackErrors);
        lua_setfield(L, -2, "errors");
        lua_pushinteger(L, (lua_Integer)aheadSamples);
        lua_setfield(L, -2, "ahead");
        lua_pushinteger(L, (lua_Integer)revisions);
        lua_setfield(L, -2, "revisions");
        lua_pushinteger(L, (lua_Integer)revisedRecords);
        lua_setfield(L, -2, "revisedRecords");
        lua_pushinteger(L, (lua_Integer)aheadSent);
        lua_setfield(L, -2, "aheadSent");
        lua_pushinteger(L, (lua_Integer)aheadRevisions);
        lua_setfield(L, -2, "aheadRevisions");
        /* API 26: the expression targets made ahead, the per-note voices */
        lua_pushinteger(L, (lua_Integer)exprAhead);
        lua_setfield(L, -2, "exprAhead");
        lua_pushinteger(L, (lua_Integer)exprRevisions);
        lua_setfield(L, -2, "exprRevisions");
        lua_pushinteger(L, (lua_Integer)voicesStarted);
        lua_setfield(L, -2, "voicesStarted");
        lua_pushinteger(L, (lua_Integer)voicesReleased);
        lua_setfield(L, -2, "voicesReleased");
        lua_pushinteger(L, (lua_Integer)voicesStolen);
        lua_setfield(L, -2, "voicesStolen");
        lua_pushinteger(L, (lua_Integer)voicesFreed);
        lua_setfield(L, -2, "voicesFreed");
        lua_pushinteger(L, (lua_Integer)voiceValues);
        lua_setfield(L, -2, "voiceValues");
        lua_pushinteger(L, (lua_Integer)voiceUnmatched);
        lua_setfield(L, -2, "voiceUnmatched");
        lua_pushinteger(L, (lua_Integer)voiceRevisions);
        lua_setfield(L, -2, "voiceRevisions");
        pattern_stats(L);
        /* stats(true): the patterns' lateUs (the most late a note went)
         * starts again from here */
        if (lua_toboolean(L, 1)) {
            pattern_resetLate();
        }
        return (1);
    }

    /* --- the methods --- */

    int m_set(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "modulation:set");
        Modulation *m = fromHandle(L, 1);
        luaL_checktype(L, 2, LUA_TTABLE);
        if (!m) {
            lua_pushboolean(L, 0);
            return (1);
        }
        lua_getfield(L, 2, "target");
        if (!lua_isnil(L, -1)) {
            return (luaL_error(L, "failed: the targets are fixed (make a new modulation)"));
        }
        lua_pop(L, 1);
        for (const char *fixed : { "perNote", "notes" }) {
            lua_getfield(L, 2, fixed);
            if (!lua_isnil(L, -1)) {
                return (luaL_error(L, "failed: %s is fixed (make a new modulation)", fixed));
            }
            lua_pop(L, 1);
        }
        Params p = m->p;
        bool rateChanged = false;
        bool started = false;
        double startMs = 0;
        readParams(L, 2, m->kind, p, rateChanged, started, startMs);
        if (m->perNote && ((p.syncBeats > 0) || p.legato || started)) {
            return (luaL_error(L, "failed: a per-note modulation takes no sync, legato or start"));
        }
        uint16_t count = 0;
        float *points = nullptr;
        if (m->kind == Kind::lfo) {
            points = optPoints(L, 2, "table", 2, count);
            if (points) {
                p.shape = Shape::table;
            } else if ((p.shape == Shape::table) && !m->points) {
                return (luaL_error(L, "failed: shape \"table\" needs table={...}"));
            }
        } else if (m->kind == Kind::steps) {
            points = optPoints(L, 2, "values", 1, count);
        }
        const uint64_t now = transport_micros64();
        /* a new rate starts from the phase it had: no jump */
        const double phase = freePhaseAt(*m, now);
        float *old = nullptr;
        const uint64_t startUs = started ? usFromMs(startMs) : 0;
        __disable_irq();
        if (started) {
            m->anchorPhase = 0;
            m->anchorUs = startUs;
        } else if (rateChanged) {
            m->anchorPhase = phase;
            m->anchorUs = now;
        }
        m->p = p;
        if (points) {
            old = m->points;
            m->points = points;
            m->count = count;
        }
        if (m->pool) {
            /* the voices' ends by the times as they are now */
            for (Voice &v : m->pool->voices) {
                if (v.used) {
                    v.endUs = voiceEndOf(*m, v);
                }
            }
        }
        askRevision(*m, now, true);
        __enable_irq();
        free(old);
        declareRanges(*m);
        lua_pushboolean(L, 1);
        return (1);
    }

    int m_stop(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "modulation:stop");
        Modulation *m = fromHandle(L, 1);
        if (m) {
            freeModulation(L, *m);
        }
        lua_pushboolean(L, m != nullptr);
        return (1);
    }

    int m_trigger(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "modulation:trigger");
        Modulation *m = fromHandle(L, 1);
        const double velocity = luaL_optnumber(L, 2, 1.0);
        if (!m) {
            lua_pushboolean(L, 0);
            return (1);
        }
        const uint64_t now = transport_micros64();
        if (m->perNote) {
            /* a voice for the note id (one the preset sent: from when it
             * went out), of channel and key (for the filters' sake none) */
            const lua_Integer id = luaL_checkinteger(L, 3);
            const NoteLine *n = noteLineOf((uint32_t)id);
            const uint8_t vel = (uint8_t)lround(std::max(0.0, std::min(1.0, velocity)) * 127.0);
            /* (its note not out yet: from when it goes out) */
            startVoice(*m, (uint32_t)id, (uint8_t)(n ? n->channel + 1 : 1), n ? n->key : 0, vel,
                       n ? n->onUs : now, n ? std::max(n->onUs, (uint64_t)1) : 0, true);
        } else if (m->kind == Kind::envelope) {
            triggerEnvelope(*m, now, (float)std::max(0.0, std::min(1.0, velocity)));
        } else {
            /* the cycle (the sequence) from its start; a synced one stays
             * on the transport */
            __disable_irq();
            m->anchorPhase = 0;
            m->anchorUs = now;
            askRevision(*m, now, true);
            __enable_irq();
        }
        lua_pushboolean(L, 1);
        return (1);
    }

    int m_release(lua_State *L)
    {
        LUA_PAINT_PURITY(L, "modulation:release");
        Modulation *m = fromHandle(L, 1);
        if (m && m->perNote) {
            /* the voice of the note id (every voice: none given) */
            const uint64_t now = transport_micros64();
            if (lua_isnoneornil(L, 2)) {
                for (Voice &v : m->pool->voices) {
                    if (v.used) {
                        releaseVoice(*m, v, now);
                    }
                }
            } else {
                Voice *v = voiceOf(*m, (uint32_t)luaL_checkinteger(L, 2));
                if (v) {
                    releaseVoice(*m, *v, now);
                }
                lua_pushboolean(L, v != nullptr);
                return (1);
            }
        } else if (m && (m->kind == Kind::envelope)) {
            releaseEnvelope(*m, transport_micros64());
        }
        lua_pushboolean(L, m != nullptr);
        return (1);
    }

    int m_value(lua_State *L)
    {
        Modulation *m = fromHandle(L, 1);
        if (!m) {
            lua_pushnil(L);
            return (1);
        }
        __disable_irq();
        const float value = m->value;
        const uint64_t at = m->valueUs;
        __enable_irq();
        lua_pushnumber(L, value);
        /* when it was computed, on the schedule.now() clock */
        lua_pushnumber(L, msFromUs(at));
        return (2);
    }

    int m_valueAt(lua_State *L)
    {
        Modulation *m = fromHandle(L, 1);
        const double ms = luaL_checknumber(L, 2);
        if (!m) {
            lua_pushnil(L);
            return (1);
        }
        if (m->perNote) {
            /* a voice's (the note id's): its output at that time, nil for
             * none */
            const Voice *v = voiceOf(*m, (uint32_t)luaL_checkinteger(L, 3));
            if (!v) {
                lua_pushnil(L);
                return (1);
            }
            lua_pushnumber(L, m->p.offset + m->p.depth * voiceGenerate(*m, *v, usFromMs(ms)));
            return (1);
        }
        lua_pushnumber(L, evaluate(*m, usFromMs(ms), false));
        return (1);
    }

    /* m:voices(): the voices of a per-note modulation, oldest first: { id,
     * channel, key, velocity, start (ms), placed (ms, nil: not out yet),
     * released (ms, nil: held), value (now) } */
    int m_voices(lua_State *L)
    {
        Modulation *m = fromHandle(L, 1);
        if (!m || !m->pool) {
            lua_newtable(L);
            return (1);
        }
        const Voice *order[MaxVoices];
        int n = 0;
        for (const Voice &v : m->pool->voices) {
            if (v.used) {
                int at = n++;
                while ((at > 0) && ((int32_t)(order[at - 1]->seq - v.seq) > 0)) {
                    order[at] = order[at - 1];
                    at--;
                }
                order[at] = &v;
            }
        }
        const uint64_t now = transport_micros64();
        lua_createtable(L, n, 0);
        for (int i = 0; i < n; i++) {
            const Voice &v = *order[i];
            lua_createtable(L, 0, 8);
            lua_pushinteger(L, (lua_Integer)v.id);
            lua_setfield(L, -2, "id");
            lua_pushinteger(L, v.channel + 1);
            lua_setfield(L, -2, "channel");
            lua_pushinteger(L, v.key);
            lua_setfield(L, -2, "key");
            lua_pushinteger(L, v.velocity);
            lua_setfield(L, -2, "velocity");
            lua_pushnumber(L, msFromUs(v.startUs));
            lua_setfield(L, -2, "start");
            if (v.placedUs != 0) {
                lua_pushnumber(L, msFromUs(v.placedUs));
                lua_setfield(L, -2, "placed");
            }
            if (v.released) {
                lua_pushnumber(L, msFromUs(v.releaseUs));
                lua_setfield(L, -2, "released");
            }
            lua_pushnumber(L, m->p.offset + m->p.depth * voiceGenerate(*m, v, now));
            lua_setfield(L, -2, "value");
            lua_rawseti(L, -2, i + 1);
        }
        return (1);
    }

    int m_isRunning(lua_State *L)
    {
        lua_pushboolean(L, fromHandle(L, 1) != nullptr);
        return (1);
    }

    int m_get(lua_State *L)
    {
        Modulation *m = fromHandle(L, 1);
        if (!m) {
            lua_pushnil(L);
            return (1);
        }
        const Params &p = m->p;
        lua_createtable(L, 0, 13);
        lua_pushstring(L, (m->kind == Kind::lfo) ? "lfo" : (m->kind == Kind::envelope) ? "envelope" : "steps");
        lua_setfield(L, -2, "kind");
        if (m->kind == Kind::lfo) {
            lua_pushstring(L, shapeName(p.shape));
            lua_setfield(L, -2, "shape");
        }
        lua_pushnumber(L, p.rateHz);
        lua_setfield(L, -2, "rate");
        if (p.syncBeats > 0) {
            lua_pushnumber(L, p.syncBeats);
            lua_setfield(L, -2, "sync");
        }
        lua_pushnumber(L, p.phase);
        lua_setfield(L, -2, "phase");
        lua_pushnumber(L, p.depth);
        lua_setfield(L, -2, "depth");
        lua_pushnumber(L, p.offset);
        lua_setfield(L, -2, "offset");
        lua_pushboolean(L, p.bipolar);
        lua_setfield(L, -2, "bipolar");
        lua_pushnumber(L, p.width);
        lua_setfield(L, -2, "width");
        if (m->kind == Kind::envelope) {
            lua_pushboolean(L, p.legato);
            lua_setfield(L, -2, "legato");
        }
        lua_pushboolean(L, m->perNote);
        lua_setfield(L, -2, "perNote");
        if (m->perNote) {
            lua_pushstring(L, (m->notesFollowed == NotesOut)    ? "out"
                              : (m->notesFollowed == NotesBoth) ? "both"
                                                                : "in");
            lua_setfield(L, -2, "notes");
            int voices = 0;
            for (const Voice &v : m->pool->voices) {
                voices += v.used ? 1 : 0;
            }
            lua_pushinteger(L, voices);
            lua_setfield(L, -2, "voices");
        }
        lua_pushinteger(L, m->targetCount);
        lua_setfield(L, -2, "targets");
        lua_pushinteger(L, m->samples);
        lua_setfield(L, -2, "samples");
        return (1);
    }

    int m_tostring(lua_State *L)
    {
        Modulation *m = fromHandle(L, 1);
        if (!m) {
            lua_pushstring(L, "Modulation (stopped)");
        } else {
            lua_pushfstring(L,
                            "Modulation %s %s",
                            (m->kind == Kind::lfo)        ? "lfo"
                            : (m->kind == Kind::envelope) ? "envelope"
                                                          : "steps",
                            (m->kind == Kind::lfo) ? shapeName(m->p.shape) : "");
        }
        return (1);
    }

    const luaL_Reg methods[] = { { "set", m_set },
                                 { "stop", m_stop },
                                 { "trigger", m_trigger },
                                 { "release", m_release },
                                 { "value", m_value },
                                 { "valueAt", m_valueAt },
                                 { "isRunning", m_isRunning },
                                 { "get", m_get },
                                 { "voices", m_voices },
                                 { nullptr, nullptr } };

    const luaL_Reg functions[] = { { "lfo", modulation_lfo },
                                   { "envelope", modulation_envelope },
                                   { "steps", modulation_steps },
                                   { "stopAll", modulation_stopAll },
                                   { "position", modulation_position },
                                   { "stats", modulation_stats },
                                   { nullptr, nullptr } };

    uint32_t lastErrorReport = 0;
} // namespace

int luaopen_modulation(lua_State *L)
{
    if (luaL_newmetatable(L, MetaName)) {
        luaL_newlib(L, methods);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, m_tostring);
        lua_setfield(L, -2, "__tostring");
    }
    lua_pop(L, 1);
    luaL_newlib(L, functions);
    lua_pushinteger(L, 1000000 / TickUs);
    lua_setfield(L, -2, "RATE");
    /* modulation.pattern, euclid, random, arp (luaPattern.cpp) */
    pattern_register(L);
    return (1);
}

void modulation_tick(void)
{
    const uint64_t now = transport_micros64(true);
    /* the patterns at every call (every 250 us): their notes when due */
    pattern_tick(now);
    if (now < nextTickUs) {
        return;
    }
    /* the latest millisecond of the grid; the ones skipped (a stall) are
     * counted, not caught up: their values would only be overwritten */
    const uint64_t tick = now - (now % TickUs);
    if ((nextTickUs != 0) && (tick > nextTickUs)) {
        missedTicks = missedTicks + (tick - nextTickUs) / TickUs;
    }
    nextTickUs = tick + TickUs;
    const uint32_t ahead = lookaheadUs();
    bool reviseAll = false;
#ifdef ANTON_HOST
    const uint32_t reviseGen = hostLaneReviseGen();
    reviseAll = reviseGen != reviseGenSeen;
    reviseGenSeen = reviseGen;
#endif

    for (Modulation &m : modulations) {
        if (!running(m)) {
            if (m.used && m.owner && (m.publishedUs >= tick)) {
                /* suspended: not sampled, so what it published ahead ends */
                markLanes(m, tick);
                m.publishedUs = 0;
            }
            if (m.used && m.owner) {
                /* and so does what its parameter targets made ahead */
                for (uint8_t i = 0; i < m.targetCount; i++) {
                    if ((m.targets[i].kind == TargetKind::parameter) && m.targets[i].aheadUs) {
                        endAhead(m, i, tick);
                    } else if ((m.targets[i].kind == TargetKind::expression) && m.targets[i].aheadUs) {
                        endExprAhead(m, i, tick);
                    }
                }
                /* and its voices' (they go on when it resumes) */
                endVoices(m, tick);
                m.paramReviseFromUs = 0;
                m.exprReviseFromUs = 0;
            }
            continue;
        }
        /* the parameter and expression targets made ahead (T2, API 26):
         * the horizon, and what revises them this tick */
        bool hasParameter = false;
        for (uint8_t i = 0; i < m.targetCount; i++) {
            hasParameter = hasParameter || (m.targets[i].kind == TargetKind::parameter);
        }
        const bool expressions = hasExpression(m);
        const uint32_t horizon = (hasParameter || expressions) ? aheadHorizon(m) : 0;
        uint64_t paramFrom = 0;
        if (horizon > 0) {
            paramFrom = m.paramReviseFromUs;
            if (reviseAll) {
                paramFrom = tick;
            }
            if (m.p.syncBeats > 0) {
                const SyncLine line = lineOf(*m.owner);
                if (line.key != m.paramLineKey) {
                    /* a start, stop or relocation: from when it came */
                    const uint64_t at = std::max(gridCeil(line.eventUs), tick);
                    paramFrom = (paramFrom == 0) ? at : std::min(paramFrom, at);
                    m.paramLineKey = line.key;
                }
            }
        }
        uint64_t exprFrom = paramFrom;
        if ((horizon > 0) && (m.exprReviseFromUs != 0)) {
            exprFrom = (exprFrom == 0) ? m.exprReviseFromUs : std::min(exprFrom, (uint64_t)m.exprReviseFromUs);
        }
        m.paramReviseFromUs = 0;
        m.exprReviseFromUs = 0;
        const float generated = generate(m, tick, true);
        const float value = m.p.offset + m.p.depth * generated;
        m.value = value;
        m.generated = generated;
        m.valueUs = tick;
        m.samples = m.samples + 1;
        totalSamples = totalSamples + 1;
        for (uint8_t i = 0; i < m.targetCount; i++) {
            Target &t = m.targets[i];
            if (t.kind == TargetKind::pipe) {
                pipe_sampleOut(*m.owner, t.pipeIndex, t.pipeHandle, targetValue(m, t, generated),
                               (uint32_t)tick);
            } else if ((t.kind == TargetKind::expression) && !m.perNote) {
                if (horizon > 0) {
                    driveExprAhead(m, i, tick, horizon, exprFrom);
                } else {
                    if (t.aheadUs != 0) {
                        /* the horizon gone: what is ahead void, at the
                         * tick from here */
                        endExprAhead(m, i, tick);
                    }
                    driveExpression(m, t, generated, tick);
                }
            } else if (t.kind == TargetKind::parameter) {
                if (horizon > 0) {
                    driveAhead(m, i, tick, horizon, paramFrom);
                } else {
                    if (t.aheadUs != 0) {
                        /* the horizon is gone (the client closed): what is
                         * still ahead void, the timer's from here */
                        endAhead(m, i, tick);
                        t.lastSent = -1;
                    }
                    driveParameter(m, t, value, tick);
                }
            }
        }
        if (m.perNote && m.pool) {
            driveVoices(m, tick, horizon, reviseAll);
        }
        if (hasPipe(m)) {
            publishLanes(m, tick, now, ahead, reviseAll, generated);
        }
    }
}

void modulation_run(void)
{
    pattern_run();
    const uint32_t nowMs = millis();
    const auto &contexts = presetContexts().all();

    for (uint8_t index = 0; index < MaxModulations; index++) {
        Modulation &m = modulations[index];
        if (!running(m)
            || (std::find(contexts.begin(), contexts.end(), m.owner) == contexts.end())) {
            continue;
        }
        const uint32_t id = m.id;
        for (uint8_t i = 0; i < m.targetCount; i++) {
            Target &t = m.targets[i];
            if (t.kind == TargetKind::parameter) {
                /* the base: the parameter's stored value, as the user and
                 * the preset set it */
                LookupEntry *entry =
                    m.owner->map ? m.owner->map->get(t.deviceId, t.type, t.number) : nullptr;
                int32_t base = t.min;
                if (entry && (entry->getMidiValue() != MIDI_VALUE_DO_NOT_SEND)) {
                    base = entry->getMidiValue();
                }
                t.base = base;
            } else if (t.kind == TargetKind::pipe) {
                if ((m.samples != t.localSamples) && ((nowMs - t.localMs) >= LocalPipeIntervalMs)) {
                    __disable_irq();
                    const float generated = m.generated;
                    const uint32_t at = (uint32_t)m.valueUs;
                    const uint32_t samples = m.samples;
                    __enable_irq();
                    const float value = targetValue(m, t, generated);
                    t.localSamples = samples;
                    t.localMs = nowMs;
                    pipe_sampleLocal(*m.owner, t.pipeIndex, t.pipeHandle, value, at);
                }
            } else if (t.kind == TargetKind::callback) {
                lua_State *L = m.owner->L;
                if (!L || (m.samples == t.calledSamples) || ((nowMs - t.callMs) < t.intervalMs)) {
                    continue;
                }
                t.calledSamples = m.samples;
                t.callMs = nowMs;
                __disable_irq();
                const float value = m.value;
                const uint64_t at = m.valueUs;
                __enable_irq();
                LuaStackGuard guard(L);
                lua_rawgeti(L, LUA_REGISTRYINDEX, t.ref);
                if (!lua_isfunction(L, -1)) {
                    continue;
                }
                lua_pushnumber(L, value);
                lua_pushnumber(L, msFromUs(at));
                callbacksRun++;
                if (lua_pcall(L, 2, 0, 0) != LUA_OK) {
                    callbackErrors++;
                    if ((lastErrorReport == 0) || ((nowMs - lastErrorReport) >= 2000)) {
                        lastErrorReport = nowMs;
                        System::logger.write(
                            LOG_LUA, "modulation callback: error: %s", lua_tostring(L, -1));
                    }
                }
                /* the function may have stopped this modulation (or every
                 * one of its preset's) */
                if (!m.used || (m.id != id)) {
                    break;
                }
            }
        }
    }
}

void modulation_reset(PresetContext &context)
{
    pattern_reset(context);
    for (Modulation &m : modulations) {
        if (m.used && (m.owner == &context)) {
            freeModulation(context.L, m);
        }
    }
}

void modulation_onMidi(PresetContext &context,
                       uint8_t channel,
                       MidiMessage::Type type,
                       uint8_t data1,
                       uint8_t data2)
{
    /* All Sound Off, All Notes Off and the mode messages (which imply it):
     * the envelopes' held notes on that channel let go (released), the
     * patterns' notes on it off */
    if ((type == MidiMessage::Type::ControlChange)
        && ((data1 == 120) || ((data1 >= 123) && (data1 <= 127)))) {
        pattern_onMidi(context, channel, type, data1, data2);
        uint64_t now = 0;
        for (Modulation &m : modulations) {
            if (m.used && m.perNote && (m.owner == &context) && (m.notesFollowed & NotesIn)
                && ((m.noteChannel == 0) || (m.noteChannel == channel))) {
                /* the voices of the notes in on that channel released */
                const uint64_t at = transport_micros64();
                for (Voice &v : m.pool->voices) {
                    if (v.used && !v.fromOut && (v.channel == ((channel - 1) & 0x0F))) {
                        releaseVoice(m, v, at);
                    }
                }
                continue;
            }
            if (!m.used || m.perNote || (m.owner != &context) || (m.kind != Kind::envelope) || (m.note == -2)
                || ((m.noteChannel != 0) && (m.noteChannel != channel))) {
                continue;
            }
            const bool held = notesHeld(m);
            for (uint32_t &word : m.heldNotes) {
                word = 0;
            }
            if (held || (m.heldNote >= 0)) {
                if (now == 0) {
                    now = transport_micros64();
                }
                m.heldNote = -1;
                releaseEnvelope(m, now);
            }
        }
        return;
    }
    const bool on = (type == MidiMessage::Type::NoteOn) && (data2 > 0);
    const bool off = (type == MidiMessage::Type::NoteOff)
                     || ((type == MidiMessage::Type::NoteOn) && (data2 == 0));
    if ((!on && !off) || (data1 > 127)) {
        return;
    }
    uint64_t now = 0;
    for (Modulation &m : modulations) {
        if (m.used && m.perNote && (m.owner == &context) && (m.notesFollowed & NotesIn)) {
            /* a voice each note in (its id: the input's, which the thru
             * keeps on the way out), from when its note went out (the
             * thru's, if it has: else when it does) */
            if ((midiInNoteId == 0) || !voiceFilter(m, channel, data1)) {
                continue;
            }
            /* (at the note's arrival where it is known: the frame it came
             * in at, not when the main loop took it) */
            uint64_t at = transport_micros64();
            if (midiInArrivalKnown) {
                const uint32_t late = (uint32_t)at - midiInArrivalMicros;
                if (late < 1000000) {
                    at -= late;
                }
            }
            if (on) {
                const NoteLine *n = noteLineOf(midiInNoteId);
                startVoice(m, midiInNoteId, channel, data1, data2, at,
                           n ? std::max(n->onUs, (uint64_t)1) : 0, false);
            } else {
                Voice *v = voiceOf(m, midiInNoteId);
                if (v && !v->fromOut) {
                    releaseVoice(m, *v, at);
                }
            }
            continue;
        }
        if (!m.used || m.perNote || (m.owner != &context) || (m.kind != Kind::envelope) || (m.note == -2)) {
            continue;
        }
        if ((m.noteChannel != 0) && (m.noteChannel != channel)) {
            continue;
        }
        if ((m.note >= 0) && (m.note != data1)) {
            continue;
        }
        if (now == 0) {
            now = transport_micros64();
        }
        /* the held notes, kept legato or not (so that :set{legato} takes
         * them as they are) */
        uint32_t &word = m.heldNotes[data1 >> 5];
        const uint32_t bit = 1u << (data1 & 31);
        const bool wasHeld = (word & bit) != 0;
        const bool anyHeld = notesHeld(m);
        if (on) {
            word |= bit;
            m.heldNote = data1;
            m.heldNoteId = midiInNoteId;
            /* legato: a note while another is held goes on where the
             * envelope is (unless it was released: then a new attack) */
            if (m.p.legato && anyHeld && m.triggered && !m.released) {
                continue;
            }
            triggerEnvelope(m, now, data2 / 127.0f);
        } else {
            word &= ~bit;
            if (m.p.legato) {
                if (wasHeld && !notesHeld(m)) {
                    m.heldNote = -1;
                    releaseEnvelope(m, now);
                }
            } else if ((m.heldNote == data1)
                       && ((midiInNoteId == 0) || (m.heldNoteId == 0)
                           || (midiInNoteId == m.heldNoteId))) {
                /* (with ids: the note that triggered it, not another of
                 * its number from another source) */
                m.heldNote = -1;
                releaseEnvelope(m, now);
            }
        }
    }
}

void modulation_noteOut(uint8_t tag, uint32_t id, uint8_t channel, uint8_t key, uint8_t velocity,
                        bool own, uint64_t micros64)
{
    if (id == 0) {
        return;
    }
    const uint64_t at = (micros64 != 0) ? micros64 : transport_micros64();
    const bool on = velocity > 0;
    __disable_irq();
    /* the note's line: its on (once: a note sent to two ports is one), its
     * off */
    NoteLine *line = noteLineOf(id);
    if (on && !(line && (line->offUs == UINT64_MAX))) {
        NoteLine *slot = nullptr;
        for (NoteLine &n : noteLines) {
            if (!n.used || ((n.offUs != UINT64_MAX) && (n.offUs + NoteLineKeepUs < at))) {
                slot = &n;
                break;
            }
            if (!slot || ((int32_t)(n.seq - slot->seq) < 0)) {
                slot = &n;
            }
        }
        slot->used = true;
        slot->tag = tag;
        slot->channel = (uint8_t)(channel & 0x0F);
        slot->key = (uint8_t)(key & 0x7F);
        slot->id = id;
        slot->seq = ++noteLineSeq;
        slot->onUs = at;
        slot->offUs = UINT64_MAX;
    } else if (!on && line && (line->offUs == UINT64_MAX)) {
        line->offUs = at;
    } else {
        __enable_irq();
        return; /* (the same note on another port) */
    }
    for (Modulation &m : modulations) {
        if (!m.used || !m.owner) {
            continue;
        }
        if (m.perNote && m.pool) {
            Voice *v = voiceOf(m, id);
            if (on && v && (v->placedUs == 0)) {
                /* a note in (or one Lua named) out now: its values from
                 * here */
                v->placedUs = std::max(at, (uint64_t)1);
                continue;
            }
            if ((contextTag(*m.owner) != tag) || !(m.notesFollowed & NotesOut) || !own) {
                continue;
            }
            if (on && !v && voiceFilter(m, (uint8_t)((channel & 0x0F) + 1), key)) {
                startVoice(m, id, (uint8_t)((channel & 0x0F) + 1), key, velocity, at, std::max(at, (uint64_t)1),
                           true);
            } else if (!on && v && v->fromOut) {
                releaseVoice(m, *v, at);
            }
        } else if ((contextTag(*m.owner) == tag) && hasExpression(m)) {
            /* the notes a mono expression target goes to changed */
            askExprRevision(m, at);
        }
    }
    __enable_irq();
}

void modulation_channelOut(uint8_t tag, uint8_t channel, uint64_t micros64)
{
    const uint64_t at = (micros64 != 0) ? micros64 : transport_micros64();
    __disable_irq();
    for (NoteLine &n : noteLines) {
        if (n.used && (n.tag == tag) && (n.channel == (channel & 0x0F)) && (n.offUs == UINT64_MAX)) {
            n.offUs = at;
        }
    }
    for (Modulation &m : modulations) {
        if (!m.used || !m.owner || (contextTag(*m.owner) != tag)) {
            continue;
        }
        if (m.perNote && m.pool && (m.notesFollowed & NotesOut)) {
            for (Voice &v : m.pool->voices) {
                if (v.used && v.fromOut && (v.channel == (channel & 0x0F))) {
                    releaseVoice(m, v, at);
                }
            }
        } else if (!m.perNote && hasExpression(m)) {
            askExprRevision(m, at);
        }
    }
    __enable_irq();
}

size_t modulation_describe(char *buffer, size_t size)
{
    int active = 0;
    for (const Modulation &m : modulations) {
        active += m.used ? 1 : 0;
    }
    char patternFigures[256];
    pattern_describe(patternFigures, sizeof patternFigures);
    const int n = snprintf(buffer,
                           size,
                           "{\"rate\":%lu,\"active\":%d,\"samples\":%llu,\"missed\":%llu,"
                           "\"sent\":%llu,\"coalesced\":%llu,\"dropped\":%llu,\"callbacks\":%llu,"
                           "\"errors\":%llu,\"lookaheadUs\":%lu,\"ahead\":%llu,\"revisions\":%llu,"
                           "\"revisedRecords\":%llu,\"clockLosses\":%llu,\"aheadSent\":%llu,"
                           "\"aheadRevisions\":%llu,\"exprAhead\":%llu,\"exprRevisions\":%llu,"
                           "\"voices\":{\"started\":%llu,\"released\":%llu,\"stolen\":%llu,"
                           "\"freed\":%llu,\"values\":%llu,\"unmatched\":%llu,\"revisions\":%llu},%s}",
                           (unsigned long)(1000000 / TickUs),
                           active,
                           (unsigned long long)totalSamples,
                           (unsigned long long)missedTicks,
                           (unsigned long long)sentMessages,
                           (unsigned long long)coalescedSamples,
                           (unsigned long long)droppedMessages,
                           (unsigned long long)callbacksRun,
                           (unsigned long long)callbackErrors,
                           (unsigned long)lookaheadUs(),
                           (unsigned long long)aheadSamples,
                           (unsigned long long)revisions,
                           (unsigned long long)revisedRecords,
                           (unsigned long long)clockLosses,
                           (unsigned long long)aheadSent,
                           (unsigned long long)aheadRevisions,
                           (unsigned long long)exprAhead,
                           (unsigned long long)exprRevisions,
                           (unsigned long long)voicesStarted,
                           (unsigned long long)voicesReleased,
                           (unsigned long long)voicesStolen,
                           (unsigned long long)voicesFreed,
                           (unsigned long long)voiceValues,
                           (unsigned long long)voiceUnmatched,
                           (unsigned long long)voiceRevisions,
                           patternFigures);
    return ((n < 0) ? 0 : std::min((size_t)n, size - 1));
}
