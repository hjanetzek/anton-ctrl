/*
 * follow_unit_test.cpp - host/bsp/hostfollow.h alone: a parent's end and
 * the children made from it at and around it (docs/note-ids-plan.md "As
 * built: children after their parent's end"; tests/follow_rt_test.c and
 * tests/note_expr_test.c run it inside the cycle, with MPE Arp and a
 * free-running pattern), frame by frame as MidiCycle::cycle drives it:
 *
 * - a parent's note off taken at the input stage of cycle N, frame f: its
 *   end on the outputs' timeline is that frame two periods later (the
 *   firmware path: in at +latency, out at -latency);
 * - a child whose note on lands one frame before the end plays (afterEnd
 *   false) and gets the parent's starting values though the parent's note
 *   off was taken cycles before, in the cycle its note on is placed too
 *   (the parent's slot held past its end);
 * - a child exactly at the end, and one frame after: not placed;
 * - a REPLAY child: never dropped; a child without a parent, or of a
 *   parent never ended: plays;
 * - the parent's slot let go once the outputs' time is hostFollowHoldUs
 *   past its end (no children); an id that comes again is not ended;
 * - channel-wide expression (API 28): a group's (a zone master's, a plain
 *   channel's) bend added to a parent's per-note pitch, its pressure and
 *   timbre the parent's when it has none of its own, in the starting
 *   values and passed on at their frames to every child of every parent of
 *   the group (none of another group), kept across cycles, times the
 *   amount; a group's value before any parent; the table's oldest group
 *   let go when full (counted).
 *
 *   build/follow_unit_test
 */
#include "hostfollow.h"
#include "hostnotes.h"

#include <math.h>
#include <stdio.h>

static int failures = 0;

static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) {
        failures++;
    }
}

static const uint32_t rate = 48000;
static const uint32_t nframes = 256;
/* a period (the cycle's latency, as MidiCycle's times give it), us */
static const uint64_t period = 5333;
/* cycle k's start on the firmware's timeline (us) */
static uint64_t startOf(int k)
{
    return 1000000000ull + (uint64_t)llround((double)k * nframes * 1e6 / rate);
}
/* what the input stage gives a message at frame f of cycle k: its time */
static uint64_t inputUs(int k, uint32_t f)
{
    return startOf(k) + period + (uint64_t)f * 1000000 / rate;
}
/* the frame of cycle k a message the firmware sends at us lands on */
static int64_t frameIn(int k, uint64_t us)
{
    return hostFollowFrameOf(us, startOf(k), period, rate);
}

int main(void)
{
    HostFollow f;
    const uint32_t parent = 0x10000001u;
    struct Sent {
        uint32_t id;
        uint8_t kind;
        float value;
    } sent[16];
    int sentCount = 0;
    auto send = [&](uint8_t port, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                    float value, uint32_t frame) {
        (void)port, (void)channel, (void)key, (void)frame;
        if (sentCount < 16) {
            sent[sentCount++] = { id, kind, value };
        }
    };

    /* cycle 0: the parent's note on and its pitch 2.5 */
    f.beginCycle();
    f.inputNoteOn(parent);
    f.inputExpression(10, parent, HostExprPitch, 2.5f);
    f.endCycle(startOf(0) - period + 5333);
    /* cycle 10, frame 100: its note off */
    const int offCycle = 10;
    const uint32_t offFrame = 100;
    const uint64_t endUs = inputUs(offCycle, offFrame);
    f.beginCycle();
    f.inputNoteOff(parent, endUs);
    uint64_t at = 0;
    check(f.endedAt(parent, at) && at == endUs, "the parent's note off: ended, at its time");
    /* the outputs' view: two periods on, the same frame */
    const int endCycle = offCycle + 2;
    const int64_t endFrame = frameIn(endCycle, endUs);
    {
        char line[128];
        snprintf(line, sizeof line, "its end on the outputs' timeline: cycle %d frame %lld (%u in)",
                 endCycle, (long long)endFrame, offFrame);
        check(endFrame >= offFrame - 1 && endFrame <= offFrame + 1, line);
    }
    /* in the cycle the note off came in, a child of an earlier frame plays
     * and gets the parent's values */
    check(!f.afterEnd(parent, 0, 50, startOf(offCycle), period, rate),
          "a child in the cycle the note off came in: plays");
    f.childOn(0, parent, 0x20000001u, 0, 1, 60, hostFollowAll, 1.0f, 50, send);
    check(sentCount == 1 && sent[0].id == 0x20000001u && sent[0].kind == HostExprPitch
              && sent[0].value == 2.5f,
          "  with the parent's pitch 2.5 (the note off taken in the same cycle)");
    f.childOff(0, 0x20000001u);
    f.endCycle(startOf(offCycle) - period + 5333);
    /* the cycles after it: the parent's slot held (no children) */
    f.beginCycle();
    f.endCycle(startOf(offCycle + 1) - period + 5333);
    f.beginCycle();
    check(f.find(parent) >= 0, "the ended parent's slot kept for the children still to come");

    /* cycle endCycle: a child one frame before the end, exactly at it, one
     * after */
    check(!f.afterEnd(parent, 0, endFrame - 1, startOf(endCycle), period, rate),
          "a child one frame before the parent's end: plays");
    sentCount = 0;
    f.childOn(0, parent, 0x20000002u, 0, 2, 62, hostFollowAll, 1.0f,
              (uint32_t)(endFrame - 1), send);
    check(sentCount == 1 && sent[0].id == 0x20000002u && sent[0].value == 2.5f,
          "  with the parent's pitch 2.5, two cycles after its note off was taken");
    check(f.afterEnd(parent, 0, endFrame, startOf(endCycle), period, rate),
          "a child exactly at the parent's end: not placed");
    check(f.afterEnd(parent, 0, endFrame + 1, startOf(endCycle), period, rate),
          "a child one frame after the parent's end: not placed");
    check(f.afterEnd(parent, 0, 0, startOf(endCycle + 3), period, rate),
          "a child of a later cycle: not placed");
    check(!f.afterEnd(parent, hostNoteFlagReplay, endFrame + 1, startOf(endCycle), period, rate),
          "a REPLAY child after the parent's end: plays (made to)");
    check(!f.afterEnd(0, 0, endFrame + 1, startOf(endCycle), period, rate),
          "a note without a parent: plays");
    check(!f.afterEnd(0x10000099u, 0, endFrame + 1, startOf(endCycle), period, rate),
          "a child of a parent not ended: plays");
    /* a microsecond before the end lands on the end's frame or the one
     * before: by frames as placed, the same frame is "at the end" */
    check(frameIn(endCycle, endUs - 1) <= endFrame && frameIn(endCycle, endUs + 1) >= endFrame,
          "the frames of times around the end");
    f.childOff(0, 0x20000002u);
    f.endCycle(startOf(endCycle) - period + 5333);

    /* let go once the outputs' time is the hold past its end */
    int k = endCycle + 1;
    while (f.find(parent) >= 0 && k < endCycle + 100) {
        f.beginCycle();
        f.endCycle(startOf(k) - period + 5333);
        k++;
    }
    {
        const uint64_t gone = startOf(k - 1) - period + 5333;
        char line[160];
        snprintf(line, sizeof line,
                 "the parent's slot let go %.1f ms past its end (the hold: %.1f ms)",
                 ((double)gone - (double)endUs) / 1000.0, hostFollowHoldUs / 1000.0);
        check(f.find(parent) < 0 && gone >= endUs + hostFollowHoldUs
                  && gone < endUs + hostFollowHoldUs + 6000,
              line);
    }
    check(f.afterEnd(parent, 0, 10, startOf(k), period, rate),
          "its end still known after its slot went (the ended ring)");
    /* the id again: a parent again, not ended */
    f.beginCycle();
    f.inputNoteOn(parent);
    check(!f.endedAt(parent, at) && !f.afterEnd(parent, 0, 10, startOf(k), period, rate),
          "the id that comes again: not ended");
    /* the first note off ends it; a second one keeps the first's time */
    const uint64_t end2 = inputUs(k, 5);
    f.inputNoteOff(parent, end2);
    f.inputNoteOff(parent, end2 + 50000);
    check(f.endedAt(parent, at) && at == end2, "a second note off: the first's end kept");
    f.endCycle(startOf(k) - period + 5333);

    /* --- channel-wide expression (API 28) --- */
    {
        HostFollow w;
        struct Out {
            uint32_t id;
            uint8_t kind;
            float value;
            uint32_t frame;
        } outs[64];
        int outCount = 0;
        auto sendW = [&](uint8_t port, uint32_t id, uint8_t channel, uint8_t key, uint8_t kind,
                         float value, uint32_t frame) {
            (void)port, (void)channel, (void)key;
            if (outCount < 64) {
                outs[outCount++] = { id, kind, value, frame };
            }
        };
        auto got = [&](uint32_t id, uint8_t kind, float &value) {
            for (int i = outCount - 1; i >= 0; i--) {
                if (outs[i].id == id && outs[i].kind == kind) {
                    value = outs[i].value;
                    return true;
                }
            }
            return false;
        };
        auto near = [](float a, float b) { return fabsf(a - b) < 1e-5f; };
        const uint16_t zone = hostFollowGroup(0, 16), plain1 = hostFollowGroup(0, 0),
                       other = hostFollowGroup(1, 16);
        const uint32_t pa = 0x10000101u, pb = 0x10000102u, pc = 0x10000103u;
        const uint32_t ca = 0x20000101u, cb = 0x20000102u, cc = 0x20000103u, cd = 0x20000104u;
        float v = 0;
        /* cycle 0: the zone master's bend +1 before any note */
        w.beginCycle();
        w.inputWide(5, zone, HostExprPitch, 1.0f);
        w.endCycle(1000);
        /* cycle 1: a note on the master channel (pa), a member's (pb, its
         * own bend +0.5), a note of another port's zone (pc) */
        w.beginCycle();
        w.inputNoteOn(pa, zone);
        w.inputNoteOn(pb, zone);
        w.inputExpression(3, pb, HostExprPitch, 0.5f);
        w.inputNoteOn(pc, other);
        w.childOn(0, pa, ca, 0, 1, 60, hostFollowAll, 1.0f, 10, sendW);
        check(outCount == 1 && got(ca, HostExprPitch, v) && near(v, 1.0f),
              "channel-wide: a child of a note on the master channel starts at the master's "
              "bend (+1, a cycle before)");
        outCount = 0;
        w.childOn(0, pb, cb, 0, 2, 62, hostFollowAll, 0.5f, 10, sendW);
        check(outCount == 1 && got(cb, HostExprPitch, v) && near(v, 0.75f),
              "  a member note's child: its per-note +0.5 and the master's +1, times 0.5");
        outCount = 0;
        w.childOn(0, pc, cc, 0, 3, 64, hostFollowAll, 1.0f, 10, sendW);
        check(outCount == 0, "  another zone's parent: nothing (no value there)");
        /* the master's bend -2 at frame 20, pressure 0.4 and timbre 0.3 at
         * 30; pb's own pressure 0.7 at 25 */
        w.inputWide(20, zone, HostExprPitch, -2.0f);
        w.inputExpression(25, pb, HostExprPressure, 0.7f);
        w.inputWide(30, zone, HostExprPressure, 0.4f);
        w.inputWide(30, zone, HostExprTimbre, 0.3f);
        outCount = 0;
        w.apply(0, 19, sendW);
        check(outCount == 1 && got(cb, HostExprPitch, v) && near(v, 0.75f) && outs[0].frame == 3,
              "  before the master's frame only the member's own bend (+0.5, the master's +1 "
              "with it, x 0.5)");
        w.applyAll(0, sendW);
        bool ok = false;
        for (int i = 0; i < outCount; i++) {
            ok = ok || (outs[i].id == ca && outs[i].kind == HostExprPitch && outs[i].frame == 20
                        && near(outs[i].value, -2.0f));
        }
        check(ok, "  the master's bend -2 at its frame to the master-channel note's child");
        check(got(cb, HostExprPitch, v) && near(v, (0.5f - 2.0f) * 0.5f),
              "  to the member note's child added to its own +0.5, times 0.5");
        check(got(ca, HostExprPressure, v) && near(v, 0.4f) && got(ca, HostExprTimbre, v)
                  && near(v, 0.3f),
              "  pressure and timbre: the master's to a parent without its own");
        int cbPressure = 0;
        for (int i = 0; i < outCount; i++) {
            cbPressure += outs[i].id == cb && outs[i].kind == HostExprPressure;
        }
        check(got(cb, HostExprPressure, v) && near(v, 0.35f) && cbPressure == 1
                  && got(cb, HostExprTimbre, v) && near(v, 0.15f),
              "  a parent's own pressure (0.7 x 0.5) wins, the master's not passed; its "
              "timbre the master's x 0.5");
        check(!got(cc, HostExprPitch, v), "  none to another zone's children");
        w.endCycle(2000);
        /* cycle 2: a new child of pb starts at the last values */
        w.beginCycle();
        outCount = 0;
        w.childOn(0, pb, cd, 0, 4, 66, hostFollowAll, 1.0f, 0, sendW);
        check(got(cd, HostExprPitch, v) && near(v, -1.5f) && got(cd, HostExprPressure, v)
                  && near(v, 0.7f) && got(cd, HostExprTimbre, v) && near(v, 0.3f),
              "  a later child's starting values: pitch -1.5 (+0.5 - 2), its parent's "
              "pressure 0.7, the master's timbre 0.3");
        /* the child's own pitch (a per-note envelope): the parent's added */
        check(near(w.own(cd, HostExprPitch, 0.25f, 0), 0.25f - 1.5f),
              "  a child's own pitch: the parent's and the master's added to it");
        /* a plain channel's bend: its parents only */
        w.inputNoteOn(0x10000104u, plain1);
        outCount = 0;
        w.childOn(0, 0x10000104u, 0x20000105u, 0, 0, 67, hostFollowAll, 1.0f, 1, sendW);
        w.inputWide(4, plain1, HostExprPitch, 0.25f);
        outCount = 0;
        w.applyAll(0, sendW);
        check(outCount == 1 && got(0x20000105u, HostExprPitch, v) && near(v, 0.25f),
              "a plain channel's bend: to its parents' children only");
        w.endCycle(3000);
        check(w.widesIn == 5 && w.groupsEvicted == 0, "  the channel-wide values counted");
        /* full: the oldest group let go */
        w.beginCycle();
        for (int g = 0; g < hostFollowGroups; g++) {
            w.inputWide(1, hostFollowGroup(2 + (uint8_t)(g / 18), (uint8_t)(g % 18)),
                        HostExprPitch, 1.0f);
        }
        w.endCycle(4000);
        check(w.groupsEvicted == 2 && w.findGroup(zone) < 0 && w.findGroup(plain1) < 0,
              "the groups' table full: the oldest let go (counted)");
    }

    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
