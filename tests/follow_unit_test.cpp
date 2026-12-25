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
 *   past its end (no children); an id that comes again is not ended.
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

    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
