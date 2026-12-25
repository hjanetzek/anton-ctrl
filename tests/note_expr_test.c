/*
 * note_expr_test.c - N3 (API 28, docs/note-ids-plan.md "As built (N3)"): a
 * note's expression as its own record in zynthian's note rings, one MIDI 2.0
 * UMP message addressed by the record's id (zynring.h "Per-note
 * expression"), through a host-I/O port (anton_hostio_cycle: the same
 * MidiCycle::cycle as a JACK client's; no JACK here). A fake zynthian on
 * both sides, with zynthian's own code: the router writing the chain's
 * output ring (the vendored zynring.h; its expression records made by
 * zynmpe's mpe_note_expr_to_ump, third_party/zynmpe/mpe_ump.c) and the same
 * events on Port 1, before each of Anton's cycles; a reader of Anton's
 * ring decoding its expression records with mpe_ump_to_note_expr.
 * tests/fixtures/noteexpr (the preset) prints what Lua gets and sends notes
 * and expressions on command.
 *
 * - in: a router note and its pitch, timbre and pressure records (a
 *   pressure with its port copy, the poly pressure: one message with the
 *   router's id; one without), into midi.onNoteExpression with the router's
 *   id and the values (the pressure's own resolution); an expression
 *   record for an id never on, and for one ended: dropped and counted
 *   ("ringIn" "unknown"), Lua none;
 * - the round trip: the thru of the router's note (its id kept, API 25)
 *   and of its expressions, back on Anton's ring as UMP records of the
 *   router's id with the values that came in;
 * - a followed parent (API 27): the router's note's pitch passed on to its
 *   child (Lua's midi.parent(id, {follow = true})) as the child's records;
 * - out, the encoding: Lua's midi.sendExpression and midi.sendAfterTouchPoly
 *   on a note of the preset's: each a UMP record of its id after its note
 *   on, byte for byte as zynring_ump_expr_encode makes it, pressure as UMP
 *   only (no poly pressure record; the port's poly pressure as before, no
 *   bend or CC 74 on the port); a copy (the same value at once) dropped
 *   (the dedupe, API 27); pitch 60 clamped to +48 (counted "clamped");
 *   "expressionDropped" not counting them any more;
 * - a free-running pattern's step glide and pressure, a per-note pitch
 *   envelope on a note out: every record after its note's on, none after its
 *   off (the envelope's release counted "ended");
 * - the release (docs/note-ids-plan.md "As built: children after their
 *   parent's end"): a free-running pattern (32 steps a second) of children
 *   of a router note following its pitch 2.0, the note released after
 *   holds that sweep across the step (24 of them): no child with its note
 *   on and note off record at one frame, every child's pitch record 2.0
 *   right after its note on, the children made past the release dropped
 *   (none of their records on the ring) and counted;
 * - every record of Anton's ring in frame order;
 * - no allocation and no lock inside the cycle (tests/rt_inside.h; glibc
 *   only, not under a sanitizer).
 *
 *   build/note_expr_test [--preset tests/fixtures/noteexpr/noteexpr.epr]
 */
#define _GNU_SOURCE
#include "anton.h"
#include "anton_hostio.h"
#include "../third_party/zynring/zynring.h"
#include "../third_party/zynmpe/mpe_ump.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "rt_inside.h"

#define RATE 48000
#define FRAMES 256
#define CAPACITY 1024
#define MAX_KEPT 16384
#define MAX_LINES 4096

static int failures = 0;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fflush(stdout);
    if (!ok) {
        failures++;
    }
}

typedef struct {
    zynring header;
    zynring_midi records[CAPACITY];
} Ring;

static Ring *inRing, *outRing;
static int outCursor = -1;

/* --- the router's events for the next cycle --- */

enum { TO_RING = 1, TO_PORT = 2, TO_BOTH = 3 };
typedef struct {
    uint8_t bytes[8];
    uint8_t size;
    uint8_t flags;
    uint8_t chan, key; /* the record's src_chan, src_key */
    uint32_t frame;
    uint32_t id;
    int to;
} RouterEvent;

#define MAX_PENDING 16
static RouterEvent pending[MAX_PENDING];
static int pendingCount = 0;
static atomic_int pendingReady = 0;

typedef struct {
    int cycle;
    uint32_t frame;
    uint8_t size;
    uint8_t bytes[3];
} Event;
typedef struct {
    int cycle;
    zynring_midi r;
} Record;
static Event events[MAX_KEPT];
static atomic_int eventCount = 0;
static Record records[MAX_KEPT];
static atomic_int recordCount = 0;

static anton_runtime *rt;
static anton_hostio *io;
static atomic_int stopProcess = 0;
static atomic_int antonCycles = 0;
static atomic_uint frameBase = 0;
static unsigned long cycleErrors = 0;

static void *process(void *arg)
{
    (void)arg;
    static anton_hostio_event out[512];
    static uint8_t outBytes[8192];
    static anton_hostio_event in[64];
    static uint8_t inBytes[64][3];
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    const long periodNs = (long)(1e9 * FRAMES / RATE);
    while (!atomic_load(&stopProcess)) {
        next.tv_nsec += periodNs;
        while (next.tv_nsec >= 1000000000) {
            next.tv_nsec -= 1000000000;
            next.tv_sec++;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        const int k = atomic_load(&antonCycles);
        const uint32_t frameTime = atomic_load(&frameBase) + (uint32_t)k * FRAMES;
        zynring *r = &inRing->header;
        int inCount = 0;
        /* (taken once: what route() hands over after this point is the
         * next cycle's, not cleared unwritten at this one's end) */
        const int took = atomic_load(&pendingReady);
        if (took) {
            for (int i = 0; i < pendingCount; i++) {
                const RouterEvent *e = &pending[i];
                if (e->to & TO_RING) {
                    zynring_midi_meta meta;
                    memset(&meta, 0, sizeof meta);
                    meta.frame = frameTime + e->frame;
                    meta.id = e->id;
                    meta.zmip = 1;
                    meta.zmop = 5;
                    meta.flags = e->flags;
                    meta.src_chan = e->chan;
                    meta.src_key = e->key;
                    zynring_midi_push(r, &meta, e->bytes, e->size);
                }
                if ((e->to & TO_PORT) && e->size <= 3 && inCount < 60) {
                    memcpy(inBytes[inCount], e->bytes, e->size);
                    in[inCount].frame = e->frame;
                    in[inCount].port = ANTON_PORT_PORT1;
                    in[inCount].size = e->size;
                    in[inCount].data = inBytes[inCount];
                    inCount++;
                }
            }
        }
        zynring_watchdog(r);

        anton_hostio_cycle_args args;
        memset(&args, 0, sizeof args);
        args.struct_size = sizeof args;
        args.nframes = FRAMES;
        args.in = in;
        args.in_count = inCount;
        args.out = out;
        args.out_max = 512;
        args.out_bytes = outBytes;
        args.out_bytes_size = sizeof outBytes;
        inside = 1;
        const int result = anton_hostio_cycle(io, &args);
        inside = 0;
        atomic_store(&antonCycles, k + 1);
        if (took) {
            atomic_store(&pendingReady, 0);
        }
        if (result != ANTON_OK) {
            cycleErrors++;
            continue;
        }
        for (int i = 0; i < args.out_count; i++) {
            const int n = atomic_load(&eventCount);
            if (n >= MAX_KEPT || out[i].size > 3) {
                continue;
            }
            events[n].cycle = k;
            events[n].frame = out[i].frame;
            events[n].size = (uint8_t)out[i].size;
            memcpy(events[n].bytes, out[i].data, out[i].size);
            atomic_store(&eventCount, n + 1);
        }
        if (outCursor >= 0) {
            zynring *o = &outRing->header;
            zynring_resume(o, outCursor);
            const uint32_t end = zynring_written(o);
            for (uint32_t at = zynring_read_index(o, outCursor); at != end; at++) {
                const int n = atomic_load(&recordCount);
                if (n < MAX_KEPT) {
                    records[n].cycle = k;
                    records[n].r = *(const zynring_midi *)zynring_at(o, at);
                    atomic_store(&recordCount, n + 1);
                }
            }
            zynring_release(o, outCursor, end);
        }
    }
    return NULL;
}

static void route(const RouterEvent *list, int n)
{
    while (atomic_load(&pendingReady)) {
        usleep(500);
    }
    memcpy(pending, list, sizeof(RouterEvent) * (size_t)n);
    pendingCount = n;
    atomic_store(&pendingReady, 1);
    while (atomic_load(&pendingReady)) {
        usleep(500);
    }
}

static RouterEvent msg(uint8_t b0, uint8_t b1, uint8_t b2, uint32_t id, int to, uint32_t frame)
{
    RouterEvent e;
    memset(&e, 0, sizeof e);
    e.bytes[0] = b0;
    e.bytes[1] = b1;
    e.bytes[2] = b2;
    e.size = 3;
    e.chan = b0 & 0x0F;
    e.key = (b0 & 0xF0) <= 0xA0 ? b1 : ZYNRING_MIDI_NONE;
    e.frame = frame;
    e.id = id;
    e.to = to;
    e.flags = id ? 0 : ZYNRING_MIDI_STANDIN;
    return e;
}

/* zynthian's expression record of note id (channel, key): zynmpe's
 * NOTE_EXPR as UMP (mpe_note_expr_to_ump) */
static RouterEvent expr(int dim, uint8_t chan, uint8_t key, double value, uint32_t id,
                        uint32_t frame)
{
    RouterEvent e;
    memset(&e, 0, sizeof e);
    mpe_event ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = MPE_EV_NOTE_EXPR;
    ev.chan = chan;
    ev.note = key;
    ev.dim = (uint8_t)dim;
    ev.id = id;
    ev.value = value;
    int clamped = 0;
    mpe_note_expr_to_ump(&ev, e.bytes, &clamped);
    e.size = 8;
    e.flags = ZYNRING_MIDI_UMP;
    e.chan = chan;
    e.key = key;
    e.frame = frame;
    e.id = id;
    e.to = TO_RING;
    return e;
}

static void route1(RouterEvent e)
{
    route(&e, 1);
}

/* --- the log: Lua's "NEX ..." lines --- */

static char lines[MAX_LINES][160];
static int lineCount = 0;

static void collect(void)
{
    static anton_log_line got[256];
    for (;;) {
        int overflow = 0;
        const int n = anton_read_log(rt, got, 256, &overflow);
        for (int i = 0; i < n; i++) {
            const char *nex = strstr(got[i].text, "NEX ");
            if (nex && lineCount < MAX_LINES) {
                snprintf(lines[lineCount++], sizeof lines[0], "%s", nex);
            }
        }
        if (n < 256) {
            return;
        }
    }
}

static int linesLike(int from, const char *prefix, int want, int ms, int *first)
{
    int found = 0;
    for (int waited = 0;; waited += 10) {
        collect();
        found = 0;
        for (int i = from; i < lineCount; i++) {
            if (strncmp(lines[i], prefix, strlen(prefix)) == 0) {
                if (found == 0 && first) {
                    *first = i;
                }
                found++;
            }
        }
        if (found >= want || waited >= ms) {
            return found;
        }
        usleep(10000);
    }
}

static uint32_t lastNumber(const char *line)
{
    const char *sp = strrchr(line, ' ');
    return sp ? (uint32_t)strtoul(sp + 1, NULL, 10) : 0;
}

static long long statOf(const char *section, const char *key)
{
    char *json = NULL;
    anton_stats(rt, &json);
    long long v = -1;
    const char *at = json ? strstr(json, "\"hostio\":{\"cycles\"") : NULL;
    if (at) {
        at = strstr(at, section);
    }
    if (at) {
        char pattern[64];
        snprintf(pattern, sizeof pattern, "\"%s\":", key);
        const char *p = strstr(at, pattern);
        if (p) {
            p += strlen(pattern);
            v = strncmp(p, "true", 4) == 0 ? 1 : strncmp(p, "false", 5) == 0 ? 0 : atoll(p);
        }
    }
    anton_free(json);
    return v;
}
#define RING(key) statOf("\"ring\":{", key)
#define RINGIN(key) statOf("\"ringIn\":{", key)
#define TOP(key) statOf("\"idsIn\"", key)

static void waitCycles(int n)
{
    const int until = atomic_load(&antonCycles) + n;
    for (int i = 0; i < 4000 && atomic_load(&antonCycles) < until; i++) {
        usleep(1000);
    }
}

static uint32_t routerId(uint32_t counter)
{
    return zynring_id_make(ZYNRING_ID_ROUTER, counter);
}

static int isOn(const zynring_midi *m)
{
    return !(m->flags & ZYNRING_MIDI_UMP) && m->size == 3 && (m->data[0] & 0xF0) == 0x90
           && m->data[2] > 0;
}

static int isOff(const zynring_midi *m)
{
    return !(m->flags & ZYNRING_MIDI_UMP) && m->size == 3
           && ((m->data[0] & 0xF0) == 0x80 || ((m->data[0] & 0xF0) == 0x90 && m->data[2] == 0));
}

/* the index of id's note on record from `from` (-1 none) */
static int onIndex(int from, uint32_t id)
{
    const int to = atomic_load(&recordCount);
    for (int i = from; i < to; i++) {
        if (records[i].r.id == id && isOn(&records[i].r)) {
            return i;
        }
    }
    return -1;
}

static int offIndex(int from, uint32_t id)
{
    const int to = atomic_load(&recordCount);
    for (int i = from; i < to; i++) {
        if (records[i].r.id == id && isOff(&records[i].r)) {
            return i;
        }
    }
    return -1;
}

/* id's expression records from `from`, decoded by zynmpe (mpe_ump_to_note_expr):
 * their indices, dims and values; how many */
static int exprsOf(int from, uint32_t id, int *index, int *dim, double *value, int max)
{
    int n = 0;
    const int to = atomic_load(&recordCount);
    for (int i = from; i < to; i++) {
        const zynring_midi *m = &records[i].r;
        if (m->id != id || !(m->flags & ZYNRING_MIDI_UMP)) {
            continue;
        }
        mpe_event e;
        if (m->size != 8 || !mpe_ump_to_note_expr(m->data, m->id, m->src_chan, &e)) {
            continue;
        }
        if (n < max) {
            index[n] = i;
            dim[n] = e.dim;
            value[n] = e.value;
        }
        n++;
    }
    return n;
}

static int linesWith(int from, const char *prefix)
{
    collect();
    int n = 0;
    for (int i = from; i < lineCount; i++) {
        n += strncmp(lines[i], prefix, strlen(prefix)) == 0;
    }
    return n;
}

/* "NEX expr ID KIND VALUE" from `from` for id and kind: the values */
static int exprLines(int from, uint32_t id, const char *kind, double *values, int max)
{
    collect();
    int n = 0;
    char prefix[64];
    snprintf(prefix, sizeof prefix, "NEX expr %u %s ", id, kind);
    for (int i = from; i < lineCount; i++) {
        if (strncmp(lines[i], prefix, strlen(prefix)) == 0) {
            if (n < max) {
                values[n] = atof(lines[i] + strlen(prefix));
            }
            n++;
        }
    }
    return n;
}

static void cmd(int value)
{
    const int l0 = lineCount;
    char done[32];
    snprintf(done, sizeof done, "NEX done %d", value);
    route1(msg(0xBF, 1, (uint8_t)value, 0, TO_PORT, 10));
    linesLike(l0, done, 1, 2000, NULL);
}

int main(int argc, char **argv)
{
    const char *preset = "tests/fixtures/noteexpr/noteexpr.epr";
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--preset") == 0) {
            preset = argv[i + 1];
        }
    }
    lookUpLocks();
    char dir[] = "/tmp/note_expr_test.XXXXXX";
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    anton_options options;
    anton_options_init(&options);
    options.dir = dir;
    options.transport = ANTON_TRANSPORT_MIDI;
    rt = anton_create(&options);
    if (!rt) {
        fprintf(stderr, "anton_create failed\n");
        return 1;
    }
    check(anton_api_version() >= 28, "API 28 or later");
    if (anton_source_load(rt, 0, preset, NULL, NULL, ANTON_PORT_PORT1, 30000) != ANTON_OK) {
        char text[256];
        anton_last_error(rt, text, sizeof text);
        fprintf(stderr, "anton_source_load %s: %s\n", preset, text);
        anton_destroy(rt);
        return 1;
    }
    check(linesLike(0, "NEX ready", 1, 3000, NULL) == 1, "the preset ready");
    anton_hostio_options ioOptions;
    anton_hostio_options_init(&ioOptions);
    ioOptions.rate = RATE;
    ioOptions.max_block = FRAMES;
    io = anton_hostio_open(rt, 0, &ioOptions, 10000);
    check(io != NULL, "a host-I/O port on slot 0");
    if (!io) {
        anton_destroy(rt);
        return 1;
    }
    /* the preset's sends and the thru (Port 1 in to MIDI 1) into the chain */
    check(anton_source_ports(rt, 0, "{\"outputs\": {\"midi1\": {\"to\": \"chain\"}}}", 2000)
              == ANTON_OK,
          "the port map: midi1 to the chain (the default encoding: ids with a ring)");
    inRing = calloc(1, sizeof(Ring));
    outRing = calloc(1, sizeof(Ring));
    zynring_init(&inRing->header, CAPACITY, sizeof(zynring_midi));
    zynring_init(&outRing->header, CAPACITY, sizeof(zynring_midi));
    outCursor = zynring_claim(&outRing->header);
    check(anton_source_note_rings(rt, 0, outRing, inRing) == ANTON_OK,
          "Anton's note ring and the router's attached");

    pthread_t p;
    pthread_create(&p, NULL, process, NULL);
    usleep(300000);
    const unsigned long allocBefore = atomic_load(&allocationsInside);
    const unsigned long locksBefore = atomic_load(&locksInside);

    /* --- the frames: Anton's frame counter at cycle 0 (from a thru note) --- */
    {
        const int r0 = atomic_load(&recordCount), e0 = atomic_load(&eventCount);
        int at = -1;
        const int l0 = lineCount;
        route1(msg(0x90, 50, 100, 0, TO_PORT, 40));
        linesLike(l0, "NEX on 1 50 100", 1, 2000, &at);
        usleep(100000);
        uint32_t base = 0;
        int found = 0;
        const int rn = atomic_load(&recordCount), en = atomic_load(&eventCount);
        for (int i = r0; i < rn && !found; i++) {
            if (isOn(&records[i].r) && records[i].r.data[1] == 50) {
                for (int j = e0; j < en; j++) {
                    if (events[j].cycle == records[i].cycle && events[j].bytes[0] == 0x90
                        && events[j].bytes[1] == 50) {
                        base = records[i].r.frame - events[j].frame
                               - (uint32_t)events[j].cycle * FRAMES;
                        found = 1;
                        break;
                    }
                }
            }
        }
        check(found, "the thru's note on Anton's ring and port (the frame counter learnt)");
        atomic_store(&frameBase, base);
        route1(msg(0x80, 50, 0, 0, TO_PORT, 40));
        usleep(100000);
    }

    /* --- in: a router note and its expression records --- */
    const uint32_t r1 = routerId(101);
    {
        const int l0 = lineCount;
        const int rec0 = atomic_load(&recordCount);
        const int e0 = atomic_load(&eventCount);
        const long long ex0 = RINGIN("expressions"), dup0 = RINGIN("duplicates");
        route1(msg(0x90, 60, 100, r1, TO_BOTH, 30));
        int at = -1;
        check(linesLike(l0, "NEX on 1 60 100", 1, 2000, &at) == 1 && lastNumber(lines[at]) == r1,
              "in: the router's note with its id");
        RouterEvent list[4] = {
            expr(MPE_DIM_PITCH, 0, 60, 2.5, r1, 20),
            expr(MPE_DIM_TIMBRE, 0, 60, 0.6, r1, 40),
            expr(MPE_DIM_PRESSURE, 0, 60, 0.4, r1, 60),
            msg(0xA0, 60, 51, r1, TO_PORT, 60),
        };
        route(list, 4);
        route1(expr(MPE_DIM_PRESSURE, 0, 60, 0.3, r1, 80));
        double v[8];
        linesLike(l0, "NEX expr", 4, 2000, NULL);
        const int pitches = exprLines(l0, r1, "pitch", v, 8);
        check(pitches == 1 && fabs(v[0] - 2.5) < 1e-5,
              "in: a pitch record -> midi.onNoteExpression(id, \"pitch\", 2.5) of the router's id");
        const int timbres = exprLines(l0, r1, "timbre", v, 8);
        check(timbres == 1 && fabs(v[0] - 0.6) < 1e-5, "in: a timbre record -> \"timbre\" 0.6");
        const int pressures = exprLines(l0, r1, "pressure", v, 8);
        check(pressures == 2 && fabs(v[0] - 0.4) < 1e-5 && fabs(v[1] - 0.3) < 1e-5,
              "in: two pressure records -> \"pressure\" 0.4 and 0.3 (the record's value, not "
              "the port's 7 bits)");
        char poly[64];
        snprintf(poly, sizeof poly, "NEX poly 1 60 51 %u", r1);
        check(linesWith(l0, poly) == 1 && linesWith(l0, "NEX poly") == 1,
              "in: the pressure with its port copy one poly pressure with the router's id; the "
              "one without no poly pressure");
        check(RINGIN("expressions") - ex0 == 4 && RINGIN("duplicates") - dup0 >= 2,
              "anton_stats ringIn: 4 expression records, the note's and the pressure's port "
              "copies dropped as duplicates");
        usleep(100000);
        /* the round trip: the thru's note and expressions on Anton's ring */
        const int on = onIndex(rec0, r1);
        int idx[16], dim[16];
        double val[16];
        const int n = exprsOf(rec0, r1, idx, dim, val, 16);
        int pitchOk = 0, timbreOk = 0, press = 0, after = on >= 0;
        for (int i = 0; i < n && i < 16; i++) {
            after = after && idx[i] > on;
            pitchOk += dim[i] == MPE_DIM_PITCH && fabs(val[i] - 2.5) < 1e-6;
            timbreOk += dim[i] == MPE_DIM_TIMBRE && fabs(val[i] - 0.6) < 1e-6;
            press += dim[i] == MPE_DIM_PRESSURE
                     && (fabs(val[i] - 51 / 127.0) < 1e-6 || fabs(val[i] - 0.3) < 1e-6);
        }
        printf("(the thru: note on record %d, %d expression records)\n", on, n);
        check(on >= 0, "the round trip: the thru's note on Anton's ring with the router's id");
        check(pitchOk == 1 && timbreOk == 1 && press == 2 && n == 4 && after,
              "the round trip: its pitch 2.5, timbre 0.6 and pressures (51/127: the thru's poly "
              "pressure; 0.3) as UMP records of the router's id after its note on, zynmpe "
              "decoding them");
        int polyBytes = 0, bends = 0, cc74 = 0;
        for (int i = e0; i < atomic_load(&eventCount); i++) {
            const Event *ev = &events[i];
            polyBytes += ev->size == 3 && ev->bytes[0] == 0xA0 && ev->bytes[1] == 60;
            bends += ev->size == 3 && (ev->bytes[0] & 0xF0) == 0xE0;
            cc74 += ev->size == 3 && (ev->bytes[0] & 0xF0) == 0xB0 && ev->bytes[1] == 74;
        }
        check(polyBytes == 2 && bends == 0 && cc74 == 0,
              "the JACK side MIDI 1.0: the pressures as poly pressure (2), no bend, no CC 74");
    }

    /* --- unknown ids --- */
    {
        const int l0 = lineCount;
        const long long u0 = RINGIN("unknown");
        route1(expr(MPE_DIM_PITCH, 0, 61, 1.0, routerId(999), 30));
        route1(msg(0x80, 60, 0, r1, TO_BOTH, 30));
        linesLike(l0, "NEX off 1 60", 1, 2000, NULL);
        route1(expr(MPE_DIM_PITCH, 0, 60, 1.0, r1, 30));
        long long unknown = 0;
        for (int i = 0; i < 100 && (unknown = RINGIN("unknown") - u0) < 2; i++) {
            usleep(10000);
        }
        waitCycles(20);
        usleep(50000);
        unknown = RINGIN("unknown") - u0;
        const int exprs = linesWith(l0, "NEX expr");
        for (int i = l0; exprs && i < lineCount; i++) {
            printf("(%s)\n", lines[i]);
        }
        char what[192];
        snprintf(what, sizeof what,
                 "in: a record for an id never on and one for a note ended dropped, counted "
                 "(ringIn unknown %lld of 2), Lua none (%d)",
                 unknown, exprs);
        check(unknown == 2 && exprs == 0, what);
    }

    /* --- a followed parent --- */
    {
        const uint32_t r2 = routerId(102);
        const int l0 = lineCount;
        const int rec0 = atomic_load(&recordCount);
        route1(msg(0x91, 62, 90, r2, TO_BOTH, 30));
        linesLike(l0, "NEX on 2 62 90", 1, 2000, NULL);
        usleep(100000);
        route1(expr(MPE_DIM_PITCH, 1, 62, 3.0, r2, 50));
        usleep(100000);
        uint32_t child = 0;
        const int to = atomic_load(&recordCount);
        for (int i = rec0; i < to; i++) {
            if (isOn(&records[i].r) && records[i].r.data[1] == 74 && records[i].r.parent == r2) {
                child = records[i].r.id;
            }
        }
        int idx[16], dim[16];
        double val[16];
        const int n = child ? exprsOf(rec0, child, idx, dim, val, 16) : 0;
        int followed = 0;
        for (int i = 0; i < n && i < 16; i++) {
            followed += dim[i] == MPE_DIM_PITCH && fabs(val[i] - 3.0) < 1e-6
                        && idx[i] > onIndex(rec0, child);
        }
        check(child != 0 && followed == 1,
              "follow: the router's note's pitch record (3.0) its child's (an octave up, made "
              "from it) as a UMP record of the child's id after its note on");
        route1(msg(0x81, 62, 0, r2, TO_BOTH, 30));
        usleep(100000);
    }

    /* --- out: Lua's sendExpression on a note of its own --- */
    {
        const int l0 = lineCount;
        const int rec0 = atomic_load(&recordCount), e0 = atomic_load(&eventCount);
        const long long ex0 = RING("expressions"), cl0 = RING("clamped");
        const long long dr0 = TOP("expressionDropped"), dup0 = statOf("\"dedupe\":{", "expressions");
        cmd(1);
        int at = -1;
        linesLike(l0, "NEX sent", 1, 2000, &at);
        const uint32_t id = at >= 0 ? lastNumber(lines[at]) : 0;
        usleep(150000);
        const int on = onIndex(rec0, id);
        int idx[16], dim[16];
        double val[16];
        const int n = exprsOf(rec0, id, idx, dim, val, 16);
        /* byte for byte as zynring.h's helper makes them */
        uint8_t want[5][8];
        zynring_ump_expr_encode(ZYNRING_EXPR_PITCH, 64, 3.5, want[0]);
        zynring_ump_expr_encode(ZYNRING_EXPR_PRESSURE, 64, (double)0.25f, want[1]);
        zynring_ump_expr_encode(ZYNRING_EXPR_TIMBRE, 64, (double)0.75f, want[2]);
        zynring_ump_expr_encode(ZYNRING_EXPR_PITCH, 64, 48, want[3]);
        zynring_ump_expr_encode(ZYNRING_EXPR_PRESSURE, 64, (double)(32 / 127.0f), want[4]);
        int same = n == 5, after = on >= 0, meta = 1;
        for (int i = 0; i < n && i < 5; i++) {
            const zynring_midi *m = &records[idx[i]].r;
            same = same && memcmp(m->data, want[i], 8) == 0;
            after = after && idx[i] > on && zynring_frame_offset(m->frame, records[on].r.frame) >= 0;
            meta = meta && m->flags == ZYNRING_MIDI_UMP && m->size == 8 && m->src_key == 64
                   && m->src_chan == 2 && m->parent == 0 && m->zmip == ZYNRING_MIDI_NO_ZMIP
                   && m->zmop == ZYNRING_MIDI_NO_ZMOP;
        }
        printf("(out: id %08x, its on record %d, %d expression records)\n", id, on, n);
        check(id != 0 && on >= 0, "out: the preset's note on the ring");
        check(same, "out: pitch 3.5, pressure 0.25, timbre 0.75, pitch 60 (as 48), the poly "
                    "pressure 32 (32/127): five UMP records, byte for byte "
                    "zynring_ump_expr_encode's, in the order sent");
        check(after, "out: each after its note on (in the ring and by frame)");
        check(meta, "out: flags UMP, size 8, src_chan and src_key the note's, no parent, zmip "
                    "and zmop none");
        check(n >= 4 && dim[3] == MPE_DIM_PITCH
                  && fabs(val[3] - ZYNRING_UMP_BEND_SEMITONES) < 1e-6
                  && RING("clamped") - cl0 == 1,
              "out: pitch 60 clamped to +48 (ring clamped 1)");
        check(statOf("\"dedupe\":{", "expressions") - dup0 >= 1 && RING("expressions") - ex0 == 5,
              "out: the copy (pitch 3.5 again at once) dropped (dedupe expressions), 5 records");
        check(TOP("expressionDropped") == dr0,
              "out: pitch and timbre no longer counted as dropped (expressionDropped unchanged)");
        int polyRecords = 0;
        for (int i = rec0; i < atomic_load(&recordCount); i++) {
            const zynring_midi *m = &records[i].r;
            polyRecords += !(m->flags & ZYNRING_MIDI_UMP) && (m->data[0] & 0xF0) == 0xA0;
        }
        int polyBytes = 0, other = 0;
        for (int i = e0; i < atomic_load(&eventCount); i++) {
            const Event *ev = &events[i];
            polyBytes += ev->size == 3 && ev->bytes[0] == 0xA2 && ev->bytes[1] == 64
                         && ev->bytes[2] == 32;
            other += ev->size == 3
                     && ((ev->bytes[0] & 0xF0) == 0xE0
                         || ((ev->bytes[0] & 0xF0) == 0xB0 && ev->bytes[1] == 74));
        }
        check(polyRecords == 0 && polyBytes == 2 && other == 0,
              "out: no poly pressure records; the port's poly pressure as before (2), no bend "
              "or CC 74");
        cmd(2);
        usleep(100000);
    }

    /* --- a free-running pattern's expression --- */
    {
        const int rec0 = atomic_load(&recordCount);
        cmd(3);
        usleep(1300000);
        cmd(4);
        usleep(200000);
        const int to = atomic_load(&recordCount);
        int notes = 0, glides = 0, ordered = 1, rising = 1, beyond = 0, pressured = 0;
        for (int i = rec0; i < to; i++) {
            if (!isOn(&records[i].r) || records[i].r.data[0] != 0x93) {
                continue;
            }
            const uint32_t id = records[i].r.id;
            const int off = offIndex(i, id);
            int idx[64], dim[64];
            double val[64];
            const int n = exprsOf(rec0, id, idx, dim, val, 64);
            double last = -1;
            int pitches = 0;
            notes++;
            for (int k = 0; k < n && k < 64; k++) {
                ordered = ordered && idx[k] > i;
                beyond += off >= 0 && idx[k] > off;
                if (dim[k] == MPE_DIM_PITCH) {
                    rising = rising && val[k] >= last - 1e-9 && val[k] <= 12 + 1e-6;
                    last = val[k];
                    pitches++;
                }
                pressured += dim[k] == MPE_DIM_PRESSURE && fabs(val[k] - 0.5) < 1e-6;
            }
            glides += pitches >= 2 && last > 6;
        }
        printf("(the pattern: %d notes, %d with a glide)\n", notes, glides);
        check(notes >= 3 && glides >= notes - 1 && rising,
              "a pattern's step glide: each note's pitch records rising 0 -> 12");
        check(pressured >= notes - 1, "a pattern's step pressure: 0.5 on each note");
        check(ordered && beyond == 0, "a pattern's records each after its note's on, none after "
                                      "its off");
    }

    /* --- a per-note envelope on a note out --- */
    {
        const int l0 = lineCount;
        const int rec0 = atomic_load(&recordCount);
        const long long ended0 = RING("ended");
        cmd(5);
        int at = -1;
        linesLike(l0, "NEX penv", 1, 2000, &at);
        const uint32_t id = at >= 0 ? lastNumber(lines[at]) : 0;
        usleep(400000);
        cmd(6);
        usleep(400000);
        cmd(7);
        usleep(100000);
        const int on = onIndex(rec0, id), off = offIndex(rec0, id);
        int idx[2048], dim[2048];
        double val[2048];
        const int n = exprsOf(rec0, id, idx, dim, val, 2048);
        int after = on >= 0, beyond = 0;
        double peak = 0;
        for (int k = 0; k < n && k < 2048; k++) {
            after = after && idx[k] > on;
            beyond += off >= 0 && idx[k] > off;
            peak = val[k] > peak ? val[k] : peak;
        }
        printf("(the envelope: %d pitch records, peak %.3f, %lld not written after the off)\n", n,
               peak, RING("ended") - ended0);
        check(id != 0 && n > 50 && after && peak > 11 && peak <= 12.0001,
              "a per-note pitch envelope on a note out: its values as UMP pitch records of the "
              "note's id after its on (peak 12)");
        check(off >= 0 && beyond == 0 && RING("ended") - ended0 > 0,
              "none after its note off: the release's values not written (ring ended)");
    }

    /* --- the release: children after their parent's end --- */
    {
        const int rec0 = atomic_load(&recordCount);
        const int l0 = lineCount;
        const long long after0 = statOf("\"follow\":{", "afterEnd");
        const long long offs0 = statOf("\"follow\":{", "afterEndOffs");
        uint32_t parents[24];
        for (int i = 0; i < 24; i++) {
            parents[i] = routerId(300 + (uint32_t)i);
            const uint32_t frame = (uint32_t)(i * 37) % FRAMES;
            route1(msg(0x95, 60, 100, parents[i], TO_BOTH, frame));
            route1(expr(MPE_DIM_PITCH, 5, 60, 2.0, parents[i], frame));
            usleep((useconds_t)(110000 + (i * 1300) % 31250));
            route1(msg(0x85, 60, 0, parents[i], TO_BOTH, (frame + 101) % FRAMES));
            usleep(80000);
        }
        usleep(200000);
        const int to = atomic_load(&recordCount);
        int children = 0, zero = 0, started = 0, unended = 0, foreign = 0;
        for (int i = rec0; i < to; i++) {
            const zynring_midi *m = &records[i].r;
            if (!isOn(m) || m->data[0] != 0x95 || m->data[1] != 72) {
                continue;
            }
            int ours = 0;
            for (int k = 0; k < 24; k++) {
                ours += m->parent == parents[k];
            }
            if (!ours) {
                foreign++;
                continue;
            }
            children++;
            const int off = offIndex(i, m->id);
            if (off < 0) {
                unended++;
            } else if (records[off].r.frame == m->frame) {
                zero++;
            }
            int idx[16], dim[16];
            double val[16];
            const int n = exprsOf(i, m->id, idx, dim, val, 16);
            int start = 0;
            for (int k = 0; k < n && k < 16; k++) {
                start += dim[k] == MPE_DIM_PITCH && fabs(val[k] - 2.0) < 1e-6
                         && records[idx[k]].r.frame == m->frame;
            }
            started += start > 0;
        }
        printf("(the release: %d note ons on channel 6 into Lua)\n",
               linesLike(l0, "NEX on 6 60 100", 24, 2000, NULL));
        const long long dropped = statOf("\"follow\":{", "afterEnd") - after0;
        const long long droppedOffs = statOf("\"follow\":{", "afterEndOffs") - offs0;
        char what[320];
        snprintf(what, sizeof what,
                 "the release: %d children over 24 holds, %d with their note on and off record "
                 "at one frame, %d starting at the parent's pitch 2.0 at their note on's frame, "
                 "%d without a note off, %d not ours",
                 children, zero, started, unended, foreign);
        check(children > 24 * 2 && zero == 0 && started == children && unended == 0
                  && foreign == 0,
              what);
        snprintf(what, sizeof what,
                 "the release: %lld children made past their parent's end not placed (%lld note "
                 "offs with them; the ring has none of them)",
                 dropped, droppedOffs);
        check(dropped > 0 && droppedOffs == dropped, what);
    }

    /* --- every record in frame order --- */
    {
        const int to = atomic_load(&recordCount);
        int ordered = 1, at = -1;
        for (int i = 1; i < to; i++) {
            if (zynring_frame_offset(records[i].r.frame, records[i - 1].r.frame) < 0) {
                ordered = 0;
                at = i;
                break;
            }
        }
        if (!ordered) {
            printf("(record %d at frame %u after %u)\n", at, records[at].r.frame,
                   records[at - 1].r.frame);
        }
        check(ordered, "Anton's ring: every record in frame order");
        printf("(ring: records %lld, expressions %lld, waited %lld, unmatched %lld, noReader "
               "%lld, dropped %lld)\n",
               RING("records"), RING("expressions"), RING("waited"), RING("unmatched"),
               RING("noReader"), RING("dropped"));
        check(RING("dropped") == 0, "Anton's ring: no record without room");
    }

    atomic_store(&stopProcess, 1);
    pthread_join(p, NULL);
    {
        char line[96];
        snprintf(line, sizeof line, "%d cycles, %lu errors", atomic_load(&antonCycles), cycleErrors);
        check(atomic_load(&antonCycles) > 500 && cycleErrors == 0, line);
    }
#if COUNT_INSIDE
    {
        char line[160];
        snprintf(line, sizeof line, "no allocation (%lu) and no lock (%lu) inside the cycle",
                 atomic_load(&allocationsInside) - allocBefore,
                 atomic_load(&locksInside) - locksBefore);
        check(atomic_load(&allocationsInside) == allocBefore
                  && atomic_load(&locksInside) == locksBefore,
              line);
    }
#else
    (void)allocBefore;
    (void)locksBefore;
    printf("skip the allocation and lock counts (a sanitizer's allocator, or not glibc)\n");
#endif
    anton_source_note_rings(rt, 0, NULL, NULL);
    zynring_unclaim(&outRing->header, outCursor);
    anton_hostio_close(io, 10000);
    anton_destroy(rt);
    free(inRing);
    free(outRing);
    printf("%s (%d failures)\n", failures ? "FAILED" : "passed", failures);
    return failures ? 1 : 0;
}
