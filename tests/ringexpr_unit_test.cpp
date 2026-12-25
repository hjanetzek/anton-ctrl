/*
 * ringexpr_unit_test.cpp - host/bsp/hostringexpr.h (N3, API 28): the tables
 * the audio thread keeps for the note rings' expression records, alone
 * (tests/note_expr_test.c runs them inside the cycle):
 *
 * - HostRingNotes: a note on known, sounding; its off ended (known, not
 *   sounding); All Notes Off / All Sound Off the channel's; System Reset
 *   all; a note on again sounding again; the table full: an ended note's
 *   slot first, else the oldest (counted);
 * - HostRingPending: an expression before its note's on kept, the latest
 *   of each kind, given out in kind order at the note's on and forgotten;
 *   one past its deadline let go (counted unmatched, each kind); the table
 *   full: the one nearest its deadline let go;
 * - the kinds: HostExpr* <-> zynring.h's ZYNRING_EXPR_*.
 *
 *   build/ringexpr_unit_test
 */
#include "hostringexpr.h"
#include "hostnotes.h"
#include "../third_party/zynring/zynring.h"

#include <stdio.h>
#include <vector>

static int failures = 0;

static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) {
        failures++;
    }
}

int main(void)
{
    check(hostExprToZynring(HostExprPitch) == ZYNRING_EXPR_PITCH
              && hostExprToZynring(HostExprPressure) == ZYNRING_EXPR_PRESSURE
              && hostExprToZynring(HostExprTimbre) == ZYNRING_EXPR_TIMBRE
              && hostExprToZynring(HostExprNone) == -1,
          "HostExpr* as zynring's expression kinds");
    check(hostExprFromZynring(ZYNRING_EXPR_PITCH) == HostExprPitch
              && hostExprFromZynring(ZYNRING_EXPR_TIMBRE) == HostExprTimbre
              && hostExprFromZynring(ZYNRING_EXPR_NONE) == HostExprNone,
          "and back");

    {
        static HostRingNotes<4> notes;
        const uint8_t on[3] = { 0x92, 60, 100 }, off[3] = { 0x82, 60, 0 };
        notes.message(on, 3, 11);
        check(notes.sounding(11) && notes.sounding(11)->channel == 2
                  && notes.sounding(11)->key == 60,
              "notes: a note on sounding, its channel and key");
        notes.message(off, 3, 11);
        check(notes.find(11) && notes.find(11)->ended && !notes.sounding(11),
              "notes: its off ended (known, not sounding)");
        notes.message(on, 3, 11);
        check(notes.sounding(11) != nullptr, "notes: on again, sounding again");
        const uint8_t onOther[3] = { 0x93, 61, 100 }, allOff[3] = { 0xB2, 123, 0 };
        notes.message(onOther, 3, 12);
        notes.message(allOff, 3, 0);
        check(!notes.sounding(11) && notes.sounding(12),
              "notes: All Notes Off ends its channel's only");
        const uint8_t reset[1] = { 0xFF };
        notes.message(reset, 1, 0);
        check(!notes.sounding(12), "notes: System Reset ends all");
        notes.clear();
        for (uint32_t id = 1; id <= 4; id++) {
            notes.on(id, 0, (uint8_t)id);
        }
        notes.off(3);
        notes.on(5, 0, 5);
        check(!notes.find(3) && notes.sounding(1) && notes.sounding(5) && notes.evicted == 0,
              "notes: full, an ended note's slot taken first (none evicted)");
        notes.on(6, 0, 6);
        check(!notes.find(1) && notes.sounding(6) && notes.evicted == 1,
              "notes: full of sounding notes, the oldest let go (counted)");
    }

    {
        static HostRingPending<2> pending;
        pending.keep(7, 1, 64, HostExprPitch, 1.0f, 100);
        pending.keep(7, 1, 64, HostExprTimbre, 0.5f, 100);
        pending.keep(7, 1, 64, HostExprPitch, 2.0f, 110);
        std::vector<std::pair<uint8_t, float>> got;
        const int n = pending.take(7, [&](uint8_t kind, float value) {
            got.push_back({ kind, value });
        });
        check(n == 2 && got.size() == 2 && got[0].first == HostExprPitch && got[0].second == 2.0f
                  && got[1].first == HostExprTimbre && got[1].second == 0.5f,
              "pending: the latest of each kind, in kind order, at the note's on");
        check(pending.take(7, [](uint8_t, float) {}) == 0 && !pending.any(),
              "pending: forgotten once given");
        pending.keep(8, 0, 60, HostExprPressure, 0.3f, 50);
        pending.keep(8, 0, 60, HostExprTimbre, 0.3f, 50);
        pending.expire(50);
        check(pending.any() && pending.unmatched == 0, "pending: kept until its deadline");
        pending.expire(51);
        check(!pending.any() && pending.unmatched == 2,
              "pending: past its deadline let go, each kind counted unmatched");
        pending.keep(9, 0, 60, HostExprPitch, 1, 300);
        pending.keep(10, 0, 60, HostExprPitch, 1, 200);
        pending.keep(11, 0, 60, HostExprPitch, 1, 400);
        check(pending.unmatched == 3 && pending.take(10, [](uint8_t, float) {}) == 0
                  && pending.take(9, [](uint8_t, float) {}) == 1
                  && pending.take(11, [](uint8_t, float) {}) == 1,
              "pending: full, the one nearest its deadline let go (counted)");
    }
    /* the dedupe: a note on let through that found no room and is undone
     * is placed on its retry, not taken for a copy (and its off is the
     * first); a real copy is still dropped */
    {
        static HostIdDedupe<8> d;
        check(d.noteOn(42), "dedupe: the first note on placed");
        d.unplaced(42, true);
        check(d.noteOn(42), "dedupe: the retry after no room placed");
        check(!d.noteOn(42), "dedupe: a copy dropped");
        check(d.noteOff(42), "dedupe: the first note off placed");
        d.unplaced(42, false);
        check(d.noteOff(42), "dedupe: the note off's retry placed");
        check(!d.noteOff(42), "dedupe: a copy's note off dropped");
    }
    printf("%s (%d failures)\n", failures ? "FAILED" : "passed", failures);
    return failures ? 1 : 0;
}
