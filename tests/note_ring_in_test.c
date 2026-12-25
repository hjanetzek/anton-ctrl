/*
 * note_ring_in_test.c - note ids into Anton from zynthian's router (docs/
 * note-ids-plan.md N2), through a host-I/O port (anton_hostio_cycle: the
 * same MidiCycle::cycle as a JACK client's; no JACK here). A fake zynthian
 * side: the router's output ring of Anton's chain (a zynring v2 producer,
 * the vendored third_party/zynring/zynring.h) and the same events on the
 * chain's port (Port 1), written before each of Anton's cycles as the router
 * runs before Anton; a fake reader on Anton's own note ring (N1).
 * tests/fixtures/noteids (the preset) prints what Lua gets and makes notes
 * from it (thru, the arp generator, a transposed pattern).
 *
 * - end to end: a note with the router's id on the ring and the port ->
 *   midi.onNoteOn's id the router's -> the thru note's parent in Anton's
 *   note ring the router's id; its poly pressure: midi.onAfterTouchPoly's
 *   id and midi.onNoteExpression's; its off the same id;
 * - the duplicate rule (zynmod's ring-input rule): a port event of the same
 *   frame and bytes as a record is the record's copy (one note, the
 *   record's id); a port event without a record a stand-in (another source
 *   into the port); a record without a port event plays; two port copies
 *   and one record: one with the id, one a stand-in; a record before its
 *   cycle at frame 0 (counted stale);
 * - two sources on one chain, the same key: each note its own id, the offs
 *   by id (not the FIFO of the key);
 * - the arp generator's notes made from the held notes they play, a
 *   pattern transposed by a held note made from it while it sounds and
 *   without a parent after;
 * - the producer's watchdog evicting Anton's cursor while Anton's cycles
 *   stall, zynring_resume taking it up again (anton_stats "ringIn"
 *   "resumes"), the ids again after;
 * - MPE zones from the router's marks (the records' ZYNRING_MIDI_MPE and
 *   ZYNRING_MIDI_MASTER flags), no zone set or learned: an unmarked
 *   member-channel bend no note's expression; marked MPE, a member
 *   channel's note and its bend, pressure and CC 74 the note's pitch,
 *   pressure, timbre; a bend marked MASTER the zone's (no note's), the
 *   lower zone known from it (anton_stats "mpe" "in" "zones", "marked");
 * - MPE (API 24): a member channel's bend, pressure, CC 74 its note's
 *   expression, the router's id or a stand-in; the master's no note's; the
 *   chain's output encoded mpe: the setup, the notes on member channels,
 *   nothing into the note ring;
 * - detached (anton_source_note_rings(..., NULL)): the cursor given back,
 *   the port's events as before (stand-ins); attached again;
 * - no allocation and no lock inside the cycle (tests/rt_inside.h; glibc
 *   only, not under a sanitizer).
 *
 *   build/note_ring_in_test [--preset tests/fixtures/noteids/noteids.epr]
 */
#define _GNU_SOURCE
#include "anton.h"
#include "anton_hostio.h"
#include "../third_party/zynring/zynring.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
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
#define CAPACITY 512
#define MAX_KEPT 8192
#define MAX_LINES 4096
#define INPUT_BIT 0x08000000u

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

/* the router's ring (zynthian writes, Anton reads) and Anton's own (Anton
 * writes, the fake reader reads) */
static Ring *inRing, *outRing;
static int outCursor = -1;

/* --- the router's events for the next cycle (the main thread's) --- */

enum { TO_BOTH = 3, TO_RING = 1, TO_PORT = 2 };
typedef struct {
    uint8_t bytes[3];
    uint8_t size;
    uint32_t frame;  /* in the cycle */
    int32_t ringOffset; /* the record's frame off the port event's (a stale one: < 0) */
    uint32_t id;
    uint8_t zmip;
    int to;
    int copies; /* port copies (1, 2) */
    uint8_t flags; /* the record's flags besides STANDIN (MPE, MASTER) */
} RouterEvent;

#define MAX_PENDING 16
static RouterEvent pending[MAX_PENDING];
static int pendingCount = 0;
static atomic_int pendingReady = 0;

/* what came out: the port's events and Anton's ring's records, by cycle */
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
static atomic_int antonCycles = 0;     /* Anton's cycles run */
static atomic_int pauseAnton = 0;      /* the producer runs on, Anton's cycles not */
static atomic_int clockOn = 0;         /* MIDI clock into Port 1 (port only) */
static atomic_int clockStart = 0;      /* a Start before the next clock */
static atomic_int clockStop = 0;
/* the hostio's frame counter at Anton's cycle 0 (learnt from Anton's ring) */
static atomic_uint frameBase = 0;
static unsigned long cycleErrors = 0;

static int cmpFrame(const void *a, const void *b)
{
    const anton_hostio_event *x = a, *y = b;
    return (int)x->frame - (int)y->frame;
}

static void *process(void *arg)
{
    (void)arg;
    static anton_hostio_event out[512];
    static uint8_t outBytes[8192];
    static anton_hostio_event in[64];
    static uint8_t inBytes[64][3];
    static const uint8_t clockByte[1] = { 0xF8 }, startByte[1] = { 0xFA }, stopByte[1] = { 0xFC };
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    const long periodNs = (long)(1e9 * FRAMES / RATE);
    int producerCycles = 0;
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
        /* the router: this cycle's records and port events */
        if (atomic_load(&pauseAnton)) {
            /* records Anton does not read meanwhile (its cursor stalls) */
            const zynring_midi_meta meta = { frameTime, 0, 0, 0, 0, 0, 15, ZYNRING_MIDI_NONE };
            const uint8_t cc[3] = { 0xBF, 1, (uint8_t)(producerCycles & 0x7F) };
            zynring_midi_push(r, &meta, cc, 3);
            zynring_watchdog(r);
            producerCycles++;
            continue;
        }
        /* (taken once: what route() hands over after this point is the
         * next cycle's, not cleared unwritten at this one's end) */
        const int took = atomic_load(&pendingReady);
        if (took) {
            for (int i = 0; i < pendingCount; i++) {
                const RouterEvent *e = &pending[i];
                if (e->to & TO_RING) {
                    zynring_midi_meta meta;
                    memset(&meta, 0, sizeof meta);
                    meta.frame = frameTime + e->frame + (uint32_t)e->ringOffset;
                    meta.id = e->id;
                    meta.zmip = e->zmip;
                    meta.zmop = 5;
                    meta.flags = (uint8_t)((e->id ? 0 : ZYNRING_MIDI_STANDIN) | e->flags);
                    meta.src_chan = e->bytes[0] & 0x0F;
                    meta.src_key = e->bytes[1];
                    zynring_midi_push(r, &meta, e->bytes, e->size);
                }
                if (e->to & TO_PORT) {
                    for (int c = 0; c < e->copies && inCount < 60; c++) {
                        memcpy(inBytes[inCount], e->bytes, e->size);
                        in[inCount].frame = e->frame;
                        in[inCount].port = ANTON_PORT_PORT1;
                        in[inCount].size = e->size;
                        in[inCount].data = inBytes[inCount];
                        inCount++;
                    }
                }
            }
        }
        if (atomic_exchange(&clockStart, 0) && inCount < 60) {
            in[inCount].frame = 0;
            in[inCount].port = ANTON_PORT_PORT1;
            in[inCount].size = 1;
            in[inCount].data = startByte;
            inCount++;
        }
        if (atomic_load(&clockOn) && k % 4 == 0 && inCount < 60) {
            in[inCount].frame = 1;
            in[inCount].port = ANTON_PORT_PORT1;
            in[inCount].size = 1;
            in[inCount].data = clockByte;
            inCount++;
        }
        if (atomic_exchange(&clockStop, 0) && inCount < 60) {
            in[inCount].frame = 2;
            in[inCount].port = ANTON_PORT_PORT1;
            in[inCount].size = 1;
            in[inCount].data = stopByte;
            inCount++;
        }
        qsort(in, (size_t)inCount, sizeof in[0], cmpFrame);
        zynring_watchdog(r);
        producerCycles++;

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
        /* the fake reader of Anton's ring */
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

/* the router's events for the next cycle, and that cycle run */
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

static RouterEvent ev(uint8_t b0, uint8_t b1, uint8_t b2, uint32_t id, int to)
{
    RouterEvent e;
    memset(&e, 0, sizeof e);
    e.bytes[0] = b0;
    e.bytes[1] = b1;
    e.bytes[2] = b2;
    e.size = 3;
    e.frame = 40;
    e.id = id;
    e.to = to;
    e.copies = 1;
    return e;
}

static void route1(uint8_t b0, uint8_t b1, uint8_t b2, uint32_t id, int to)
{
    RouterEvent e = ev(b0, b1, b2, id, to);
    route(&e, 1);
}

/* --- the log: Lua's "NID ..." lines --- */

static char lines[MAX_LINES][160];
static int lineCount = 0;

static void collect(void)
{
    static anton_log_line got[256];
    for (;;) {
        int overflow = 0;
        const int n = anton_read_log(rt, got, 256, &overflow);
        for (int i = 0; i < n; i++) {
            const char *nid = strstr(got[i].text, "NID ");
            if (nid && lineCount < MAX_LINES) {
                snprintf(lines[lineCount++], sizeof lines[0], "%s", nid);
            }
        }
        if (n < 256) {
            return;
        }
    }
}

/* the lines from `from` on that start with prefix, waiting up to ms for the
 * count of them to reach want */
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

/* the id at the end of a line "NID on ch key vel id" / "NID off ch key id" */
static uint32_t lastNumber(const char *line)
{
    const char *sp = strrchr(line, ' ');
    return sp ? (uint32_t)strtoul(sp + 1, NULL, 10) : 0;
}

static char *stats(void)
{
    char *json = NULL;
    anton_stats(rt, &json);
    return json;
}

static long long statIn(const char *key)
{
    char *json = stats();
    long long v = -1;
    const char *at = json ? strstr(json, "\"ringIn\":{") : NULL;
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

static uint32_t routerId(uint32_t counter)
{
    return zynring_id_make(ZYNRING_ID_ROUTER, counter);
}

static int isOn(const uint8_t *b, int size)
{
    return size == 3 && (b[0] & 0xF0) == 0x90 && b[2] > 0;
}

/* Anton's records from index `from`: the note ons of status s and key k
 * (k < 0: any), their parents into parents[] */
static int onRecords(int from, uint8_t status, int key, uint32_t *parents, int max)
{
    int n = 0;
    const int to = atomic_load(&recordCount);
    for (int i = from; i < to; i++) {
        const zynring_midi *m = &records[i].r;
        if (isOn(m->data, m->size) && m->data[0] == status && (key < 0 || m->data[1] == key)) {
            if (n < max) {
                parents[n] = m->parent;
            }
            n++;
        }
    }
    return n;
}

static void waitCycles(int n)
{
    const int until = atomic_load(&antonCycles) + n;
    for (int i = 0; i < 4000 && atomic_load(&antonCycles) < until; i++) {
        usleep(1000);
    }
}

int main(int argc, char **argv)
{
    const char *preset = "tests/fixtures/noteids/noteids.epr";
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--preset") == 0) {
            preset = argv[i + 1];
        }
    }
    lookUpLocks();
    char dir[] = "/tmp/note_ring_in_test.XXXXXX";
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
    check(anton_api_version() >= 24, "API 24 or later");
    if (anton_source_load(rt, 0, preset, NULL, NULL, ANTON_PORT_PORT1, 30000) != ANTON_OK) {
        char text[256];
        anton_last_error(rt, text, sizeof text);
        fprintf(stderr, "anton_source_load %s: %s\n", preset, text);
        anton_destroy(rt);
        return 1;
    }
    check(linesLike(0, "NID ready", 1, 3000, NULL) == 1, "the preset ready");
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
    check(anton_source_ports(rt, 0, "{\"outputs\": {\"usbdev1\": {\"to\": \"chain\"}}}", 2000)
              == ANTON_OK,
          "the port map: usbdev1 to the chain");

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
    check(statIn("attached") == 1 && statIn("live") == 1
              && __atomic_load_n(&inRing->header.claimed, __ATOMIC_ACQUIRE) == 1,
          "anton_stats ringIn: attached, Anton's cursor claimed and live");

    /* --- the frames: Anton's cycle k's frame counter (from its ring) --- */
    int l0 = lineCount;
    int r0 = atomic_load(&recordCount);
    const int e0 = atomic_load(&eventCount);
    route1(0x90, 50, 100, 0, TO_PORT);
    int at = -1;
    check(linesLike(l0, "NID on 1 50 100", 1, 2000, &at) == 1, "a port event alone: Lua has it");
    const uint32_t standin = at >= 0 ? lastNumber(lines[at]) : 0;
    check(zynring_id_origin(standin) == ZYNRING_ID_ANTON && (standin & INPUT_BIT),
          "with a stand-in id of the input stage (another source into the port)");
    usleep(100000);
    {
        uint32_t base = 0;
        int found = 0;
        const int rn = atomic_load(&recordCount), en = atomic_load(&eventCount);
        for (int i = r0; i < rn && !found; i++) {
            if (records[i].r.data[0] == 0x90 && records[i].r.data[1] == 62) {
                for (int j = e0; j < en; j++) {
                    if (events[j].cycle == records[i].cycle && events[j].bytes[0] == 0x90
                        && events[j].bytes[1] == 62) {
                        base = records[i].r.frame - events[j].frame
                               - (uint32_t)events[j].cycle * FRAMES;
                        check(records[i].r.parent == standin,
                              "its thru note made from it (the stand-in its parent)");
                        found = 1;
                        break;
                    }
                }
            }
        }
        check(found, "the thru note on Anton's ring and port");
        atomic_store(&frameBase, base);
        printf("(the frame counter at Anton's cycle 0: %u)\n", base);
    }
    route1(0x80, 50, 0, 0, TO_PORT);
    check(statIn("portOnly") >= 2, "anton_stats ringIn portOnly counts them");
    usleep(50000);

    /* --- end to end: the router's id in, Lua, the thru note's parent --- */
    const uint32_t r1 = routerId(101);
    l0 = lineCount;
    r0 = atomic_load(&recordCount);
    const long long dup0 = statIn("duplicates");
    route1(0x90, 60, 100, r1, TO_BOTH);
    int got = linesLike(l0, "NID on 1 60 100", 1, 2000, &at);
    usleep(50000);
    got = linesLike(l0, "NID on 1 60 100", 2, 0, &at);
    check(got == 1 && lastNumber(lines[at]) == r1,
          "a record and its port copy: one note, midi.onNoteOn's id the router's");
    check(statIn("duplicates") == dup0 + 1, "anton_stats ringIn duplicates: the copy dropped");
    {
        uint32_t parents[4] = { 0 };
        const int n = onRecords(r0, 0x90, 72, parents, 4);
        check(n == 1 && parents[0] == r1,
              "its thru note on Anton's ring made from it: the parent the router's id");
    }
    l0 = lineCount;
    route1(0xA0, 60, 64, r1, TO_BOTH);
    check(linesLike(l0, "NID poly 1 60 64", 1, 2000, &at) == 1 && lastNumber(lines[at]) == r1,
          "its poly pressure: midi.onAfterTouchPoly's id the router's");
    {
        char want[64];
        snprintf(want, sizeof want, "NID expr %u pressure 0.504", r1);
        check(linesLike(l0, want, 1, 1000, NULL) == 1,
              "and midi.onNoteExpression(id, \"pressure\", 0.504)");
    }
    l0 = lineCount;
    route1(0x80, 60, 0, r1, TO_BOTH);
    check(linesLike(l0, "NID off 1 60", 1, 2000, &at) == 1 && lastNumber(lines[at]) == r1,
          "its off: the same id");

    /* --- the duplicate rule --- */
    const uint32_t r2 = routerId(102), r3 = routerId(103);
    l0 = lineCount;
    route1(0x90, 61, 90, r2, TO_RING);
    check(linesLike(l0, "NID on 1 61 90", 1, 2000, &at) == 1 && lastNumber(lines[at]) == r2,
          "a record without a port event plays (the ring is the event)");
    route1(0x80, 61, 0, r2, TO_RING);
    l0 = lineCount;
    {
        RouterEvent e = ev(0x90, 62, 80, r3, TO_BOTH);
        e.copies = 2;
        route(&e, 1);
    }
    got = linesLike(l0, "NID on 1 62 80", 2, 2000, NULL);
    {
        int withId = 0, standins = 0;
        for (int i = l0; i < lineCount; i++) {
            if (strncmp(lines[i], "NID on 1 62 80", 14) == 0) {
                const uint32_t id = lastNumber(lines[i]);
                withId += id == r3;
                standins += zynring_id_origin(id) == ZYNRING_ID_ANTON && (id & INPUT_BIT);
            }
        }
        check(got == 2 && withId == 1 && standins == 1,
              "two port copies and one record: one note with the id, one a stand-in");
    }
    {
        RouterEvent offs[2] = { ev(0x80, 62, 0, r3, TO_BOTH), ev(0x80, 62, 0, 0, TO_PORT) };
        offs[1].frame = 60;
        route(offs, 2);
    }
    const uint32_t r4 = routerId(104);
    l0 = lineCount;
    const long long stale0 = statIn("stale");
    {
        /* the record's frame before the cycle (the router's frame 30 frames
         * back): at frame 0, its port copy there too */
        RouterEvent e = ev(0x90, 63, 70, r4, TO_BOTH);
        e.frame = 0;
        e.ringOffset = -30;
        route(&e, 1);
    }
    got = linesLike(l0, "NID on 1 63 70", 1, 2000, &at);
    usleep(50000);
    got = linesLike(l0, "NID on 1 63 70", 2, 0, &at);
    check(got == 1 && lastNumber(lines[at]) == r4 && statIn("stale") == stale0 + 1,
          "a record before its cycle: at frame 0, counted stale, its port copy dropped");
    route1(0x80, 63, 0, r4, TO_BOTH);

    /* --- two sources on one chain, the same key --- */
    const uint32_t a = routerId(201), b = routerId(202);
    l0 = lineCount;
    r0 = atomic_load(&recordCount);
    {
        RouterEvent e = ev(0x90, 64, 100, a, TO_BOTH);
        e.zmip = 0;
        route(&e, 1);
        e = ev(0x90, 64, 100, b, TO_BOTH);
        e.zmip = 1;
        route(&e, 1);
    }
    check(linesLike(l0, "NID on 1 64 100", 2, 2000, NULL) == 2, "two sources' notes on one key");
    {
        uint32_t ids[2] = { 0, 0 };
        int n = 0;
        for (int i = l0; i < lineCount && n < 2; i++) {
            if (strncmp(lines[i], "NID on 1 64 100", 15) == 0) {
                ids[n++] = lastNumber(lines[i]);
            }
        }
        check(ids[0] == a && ids[1] == b, "each with its own id (zmip 0's, zmip 1's)");
        usleep(50000);
        uint32_t parents[4] = { 0 };
        const int m = onRecords(r0, 0x90, 76, parents, 4);
        check(m == 2 && parents[0] == a && parents[1] == b,
              "their thru notes made from each (Anton's ring: parents a, b)");
    }
    l0 = lineCount;
    {
        /* the second source's note ends first: by id, not the key's oldest */
        RouterEvent e = ev(0x80, 64, 0, b, TO_BOTH);
        e.zmip = 1;
        route(&e, 1);
        e = ev(0x80, 64, 0, a, TO_BOTH);
        e.zmip = 0;
        route(&e, 1);
    }
    check(linesLike(l0, "NID off 1 64", 2, 2000, NULL) == 2, "both offs");
    {
        uint32_t ids[2] = { 0, 0 };
        int n = 0;
        for (int i = l0; i < lineCount && n < 2; i++) {
            if (strncmp(lines[i], "NID off 1 64", 12) == 0) {
                ids[n++] = lastNumber(lines[i]);
            }
        }
        check(ids[0] == b && ids[1] == a, "the offs by id: b's first, then a's (not FIFO)");
    }

    /* --- the arp generator: each step made from the held note it plays --- */
    const uint32_t p1 = routerId(301), p2 = routerId(302);
    atomic_store(&clockStart, 1);
    atomic_store(&clockOn, 1);
    usleep(100000);
    l0 = lineCount;
    r0 = atomic_load(&recordCount);
    route1(0x91, 48, 100, p1, TO_BOTH);
    route1(0x91, 52, 100, p2, TO_BOTH);
    {
        char want[96];
        snprintf(want, sizeof want, "NID arp 2 48<%u,52<%u", p1, p2);
        check(linesLike(l0, want, 1, 2000, NULL) >= 1,
              "modulation.arp's steps: parent = the held note's id (the router's)");
    }
    usleep(900000);
    {
        uint32_t parents[32] = { 0 };
        const int n48 = onRecords(r0, 0x91, 48, parents, 32);
        int ok48 = n48 > 0;
        for (int i = 0; i < n48 && i < 32; i++) {
            ok48 = ok48 && parents[i] == p1;
        }
        const int n52 = onRecords(r0, 0x91, 52, parents, 32);
        int ok52 = n52 > 0;
        for (int i = 0; i < n52 && i < 32; i++) {
            ok52 = ok52 && parents[i] == p2;
        }
        char what[160];
        snprintf(what, sizeof what,
                 "the arp's notes on Anton's ring made from their held notes (%d of C3 <- p1, "
                 "%d of E3 <- p2)",
                 n48, n52);
        check(ok48 && ok52, what);
    }
    l0 = lineCount;
    route1(0x81, 48, 0, p1, TO_BOTH);
    route1(0x81, 52, 0, p2, TO_BOTH);
    check(linesLike(l0, "NID arp 0", 1, 2000, NULL) >= 1, "released: the arp empty");

    /* --- a pattern transposed by a held note: its parent while it sounds --- */
    const uint32_t t1 = routerId(401);
    route1(0x92, 67, 100, t1, TO_BOTH);
    usleep(100000);
    r0 = atomic_load(&recordCount);
    usleep(600000);
    {
        uint32_t parents[32] = { 0 };
        const int n = onRecords(r0, 0x92, 67, parents, 32);
        int ok = n > 0;
        for (int i = 0; i < n && i < 32; i++) {
            ok = ok && parents[i] == t1;
        }
        char what[160];
        snprintf(what, sizeof what,
                 "a pattern transposed by a held note (G4) made from it while it sounds (%d notes)",
                 n);
        check(ok, what);
    }
    l0 = lineCount;
    route1(0x82, 67, 0, t1, TO_BOTH);
    check(linesLike(l0, "NID tr parent 0", 1, 2000, NULL) >= 1,
          "its note ended: the pattern's parent let go (p:get().parent nil)");
    usleep(100000);
    r0 = atomic_load(&recordCount);
    usleep(600000);
    {
        uint32_t parents[32] = { 0 };
        const int n = onRecords(r0, 0x92, 67, parents, 32);
        int ok = n > 0;
        for (int i = 0; i < n && i < 32; i++) {
            ok = ok && parents[i] == 0;
        }
        check(ok, "the notes it plays on after carry no parent (during the parent's life only)");
    }
    atomic_store(&clockOn, 0);
    atomic_store(&clockStop, 1);
    usleep(100000);
    {
        char *json = stats();
        const char *pat = json ? strstr(json, "\"parentsEnded\":") : NULL;
        check(pat && atoll(pat + strlen("\"parentsEnded\":")) >= 3,
              "anton_stats modulation parentsEnded (the arp's two steps, the pattern's)");
        anton_free(json);
    }

    /* --- the watchdog: Anton stalls, its cursor evicted, resumed --- */
    const long long resumes0 = statIn("resumes");
    const unsigned evicted0 = __atomic_load_n(&inRing->header.evicted, __ATOMIC_RELAXED);
    atomic_store(&pauseAnton, 1);
    usleep(1800000); /* > 256 producer cycles of 5.3 ms */
    check(__atomic_load_n(&inRing->header.evicted, __ATOMIC_RELAXED) > evicted0
              && !zynring_cursor_live(&inRing->header, 0),
          "Anton's cursor stalled: the producer's watchdog evicted it");
    atomic_store(&pauseAnton, 0);
    waitCycles(20);
    check(statIn("resumes") == resumes0 + 1 && zynring_cursor_live(&inRing->header, 0),
          "zynring_resume at Anton's next cycle: live again (anton_stats ringIn resumes)");
    const uint32_t r5 = routerId(105);
    l0 = lineCount;
    route1(0x90, 65, 100, r5, TO_BOTH);
    got = linesLike(l0, "NID on 1 65 100", 1, 2000, &at);
    usleep(50000);
    got = linesLike(l0, "NID on 1 65 100", 2, 0, &at);
    check(got == 1 && lastNumber(lines[at]) == r5, "the ids again after the resume");
    route1(0x80, 65, 0, r5, TO_BOTH);

    /* --- detached: the cursor given back, the port as before --- */
    check(anton_source_note_rings(rt, 0, outRing, NULL) == ANTON_OK, "the router's ring detached");
    check(__atomic_load_n(&inRing->header.claimed, __ATOMIC_ACQUIRE) == 0
              && __atomic_load_n(&inRing->header.live, __ATOMIC_ACQUIRE) == 0,
          "Anton's cursor given back at once (the caller may free the ring)");
    check(statIn("attached") == 0 && statIn("detaches") >= 1,
          "anton_stats ringIn: not attached, detaches");
    const uint32_t r6 = routerId(106);
    l0 = lineCount;
    route1(0x90, 66, 100, r6, TO_BOTH);
    check(linesLike(l0, "NID on 1 66 100", 1, 2000, &at) == 1
              && zynring_id_origin(lastNumber(lines[at])) == ZYNRING_ID_ANTON,
          "the port's note with a stand-in again");
    route1(0x80, 66, 0, r6, TO_BOTH);
    check(anton_source_note_rings(rt, 0, outRing, inRing) == ANTON_OK, "attached again");
    waitCycles(4);
    check(__atomic_load_n(&inRing->header.claimed, __ATOMIC_ACQUIRE) == 1 && statIn("live") == 1,
          "a cursor claimed again at the next cycle");
    const uint32_t r7 = routerId(107);
    l0 = lineCount;
    route1(0x90, 67, 100, r7, TO_BOTH);
    check(linesLike(l0, "NID on 1 67 100", 1, 2000, &at) == 1 && lastNumber(lines[at]) == r7,
          "the router's ids again");
    route1(0x80, 67, 0, r7, TO_BOTH);
    usleep(100000);

    /* --- MPE zones from the router's marks: no zone set or learned yet --- */
    {
        long long zones0 = -1, marked0 = -1;
        {
            char *json = stats();
            const char *m = json ? strstr(json, "\"mpe\":{\"in\":{") : NULL;
            const char *z = m ? strstr(m, "\"zones\":[") : NULL;
            const char *k = m ? strstr(m, "\"marked\":") : NULL;
            zones0 = z ? atoll(z + strlen("\"zones\":[")) : -1;
            marked0 = k ? atoll(k + strlen("\"marked\":")) : -1;
            anton_free(json);
        }
        check(zones0 == 0 && marked0 == 0, "marks: no zone on Port 1 yet, nothing marked");
        /* unmarked: channel 8 a plain channel, its bend no note's */
        const uint32_t ra = routerId(120);
        l0 = lineCount;
        route1(0x97, 65, 100, ra, TO_BOTH);
        check(linesLike(l0, "NID on 8 65 100", 1, 2000, NULL) == 1, "marks: an unmarked note");
        route1(0xE7, 0x00, 0x48, ra, TO_BOTH);
        usleep(100000);
        check(linesLike(l0, "NID expr", 1, 0, NULL) == 0,
              "marks: an unmarked bend on its channel no note's (no zone)");
        route1(0x87, 65, 0, ra, TO_BOTH);
        /* marked MPE: a member channel's note and expression */
        const uint32_t rb = routerId(121);
        l0 = lineCount;
        RouterEvent on = ev(0x97, 66, 100, rb, TO_BOTH);
        on.flags = ZYNRING_MIDI_MPE;
        route(&on, 1);
        check(linesLike(l0, "NID on 8 66 100", 1, 2000, &at) == 1 && lastNumber(lines[at]) == rb,
              "marks: a note marked MPE with the router's id");
        RouterEvent memberExpr[3] = { ev(0xE7, 0x00, 0x48, rb, TO_BOTH),
                                      ev(0xD7, 0x40, 0, rb, TO_BOTH),
                                      ev(0xB7, 74, 127, rb, TO_BOTH) };
        memberExpr[1].size = 2;
        for (int i = 0; i < 3; i++) {
            memberExpr[i].flags = ZYNRING_MIDI_MPE;
            memberExpr[i].frame = 40 + (uint32_t)i * 20;
        }
        route(memberExpr, 3);
        char want[64];
        snprintf(want, sizeof want, "NID expr %u pitch 6.000", rb);
        check(linesLike(l0, want, 1, 2000, NULL) == 1,
              "marks: a member-channel bend marked MPE its note's pitch (6 semitones over the "
              "members' 48)");
        snprintf(want, sizeof want, "NID expr %u pressure 0.504", rb);
        check(linesLike(l0, want, 1, 2000, NULL) == 1,
              "marks: its channel pressure marked MPE the note's pressure");
        snprintf(want, sizeof want, "NID expr %u timbre 1.000", rb);
        check(linesLike(l0, want, 1, 2000, NULL) == 1,
              "marks: its CC 74 marked MPE the note's timbre");
        /* a master's bend: the zone's, no note's */
        const int l1 = lineCount;
        RouterEvent master = ev(0xE0, 0x00, 0x60, 0, TO_BOTH);
        master.flags = ZYNRING_MIDI_MPE | ZYNRING_MIDI_MASTER;
        route(&master, 1);
        usleep(100000);
        check(linesLike(l1, "NID expr", 1, 0, NULL) == 0,
              "marks: a bend marked MASTER on channel 1 the zone's, no note's");
        long long zones1 = -1, marked1 = -1;
        {
            char *json = stats();
            const char *m = json ? strstr(json, "\"mpe\":{\"in\":{") : NULL;
            const char *z = m ? strstr(m, "\"zones\":[") : NULL;
            const char *k = m ? strstr(m, "\"marked\":") : NULL;
            zones1 = z ? atoll(z + strlen("\"zones\":[")) : -1;
            marked1 = k ? atoll(k + strlen("\"marked\":")) : -1;
            anton_free(json);
        }
        {
            char line[160];
            snprintf(line, sizeof line,
                     "marks: the lower zone known from the master's mark (Port 1's zones %lld: 15 "
                     "members), %lld channels marked",
                     zones1, marked1);
            check(zones1 == 15 && marked1 == 2, line);
        }
        RouterEvent off = ev(0x87, 66, 0, rb, TO_BOTH);
        off.flags = ZYNRING_MIDI_MPE;
        route(&off, 1);
        usleep(50000);
        /* the marks win over the port map: decoding off, a marked note's
         * bend still its pitch */
        check(anton_source_ports(rt, 0, "{\"inputs\": {\"usbdev1\": {\"mpe\": \"off\"}}}", 2000)
                  == ANTON_OK,
              "marks: the port map's MPE decoding off on Port 1");
        waitCycles(4);
        const uint32_t rc = routerId(122);
        l0 = lineCount;
        RouterEvent offOn[2] = { ev(0x98, 67, 100, rc, TO_BOTH), ev(0xE8, 0x00, 0x50, rc, TO_BOTH) };
        offOn[0].flags = offOn[1].flags = ZYNRING_MIDI_MPE;
        offOn[1].frame = 80;
        route(offOn, 2);
        snprintf(want, sizeof want, "NID expr %u pitch 12.000", rc);
        check(linesLike(l0, want, 1, 2000, NULL) == 1,
              "marks: with the port map's decoding off, a marked member bend its note's pitch "
              "(the router's marks win)");
        RouterEvent off2 = ev(0x88, 67, 0, rc, TO_BOTH);
        off2.flags = ZYNRING_MIDI_MPE;
        route(&off2, 1);
        check(anton_source_ports(rt, 0, "{\"inputs\": {\"usbdev1\": {\"mpe\": \"learn\"}}}",
                                 2000) == ANTON_OK,
              "marks: the port map's MPE decoding back to learning");
        waitCycles(4);
    }

    /* --- MPE (API 24, mpe-plan B2, B3): a record's id wins, the decoder
     * gives it the member channel's expression; out encoded mpe --- */
    {
        /* the zone from the device's MCM (the router's records and copies) */
        const RouterEvent mcm[3] = { ev(0xB0, 101, 0, 0, TO_BOTH), ev(0xB0, 100, 6, 0, TO_BOTH),
                                     ev(0xB0, 6, 15, 0, TO_BOTH) };
        route(mcm, 3);
        const uint32_t r8 = routerId(108);
        l0 = lineCount;
        route1(0x94, 70, 100, r8, TO_BOTH);
        check(linesLike(l0, "NID on 5 70 100", 1, 2000, &at) == 1 && lastNumber(lines[at]) == r8,
              "MPE: a member channel's note with the router's id");
        route1(0xE4, 0x00, 0x48, 0, TO_BOTH); /* +6 semitones over 48 */
        {
            RouterEvent pressure = ev(0xD4, 0x40, 0, 0, TO_BOTH);
            pressure.size = 2;
            route(&pressure, 1);
        }
        char want[64];
        snprintf(want, sizeof want, "NID expr %u pitch 6.000", r8);
        check(linesLike(l0, want, 1, 2000, NULL) == 1,
              "MPE: the member channel's bend the router's note's pitch (6 semitones)");
        snprintf(want, sizeof want, "NID expr %u pressure 0.504", r8);
        check(linesLike(l0, want, 1, 2000, NULL) == 1,
              "MPE: its channel pressure the note's pressure");
        /* the master's: the zone's, no note's */
        const int l1 = lineCount;
        route1(0xE0, 0x00, 0x60, 0, TO_BOTH);
        usleep(100000);
        check(linesLike(l1, "NID expr", 1, 0, NULL) == 0, "MPE: the master's bend no note's");
        route1(0x84, 70, 0, r8, TO_BOTH);
        /* a stand-in (another source into the port) gets its expression too */
        l0 = lineCount;
        route1(0x95, 71, 100, 0, TO_PORT);
        check(linesLike(l0, "NID on 6 71 100", 1, 2000, &at) == 1, "MPE: a port-only note");
        const uint32_t s8 = at >= 0 ? lastNumber(lines[at]) : 0;
        route1(0xB5, 74, 127, 0, TO_PORT);
        snprintf(want, sizeof want, "NID expr %u timbre 1.000", s8);
        check(zynring_id_origin(s8) == ZYNRING_ID_ANTON && linesLike(l0, want, 1, 2000, NULL) == 1,
              "MPE: its CC 74 the stand-in's timbre");
        route1(0x85, 71, 0, 0, TO_PORT);
        long long ex = -1;
        {
            char *json = stats();
            const char *m = json ? strstr(json, "\"mpe\":{\"in\":{\"expressions\":") : NULL;
            ex = m ? atoll(m + strlen("\"mpe\":{\"in\":{\"expressions\":")) : -1;
            anton_free(json);
        }
        check(ex >= 3, "anton_stats hostio mpe in expressions");
        /* out: the chain's output encoded mpe: the setup, the thru note on
         * a member channel */
        const int e1 = atomic_load(&eventCount);
        check(anton_source_ports(rt, 0,
                                 "{\"outputs\": {\"usbdev1\": {\"to\": \"chain\", "
                                 "\"encoding\": \"mpe\"}}}",
                                 2000) == ANTON_OK,
              "the port map: usbdev1 to the chain, encoded mpe");
        waitCycles(4);
        const uint32_t r9 = routerId(109);
        route1(0x90, 72, 100, r9, TO_BOTH); /* (channel 1: thru, an octave up) */
        usleep(100000);
        route1(0x80, 72, 0, r9, TO_BOTH);
        usleep(100000);
        int mcmAt = -1, onAt = -1, offAt = -1;
        const int en = atomic_load(&eventCount);

        for (int i = e1; i < en; i++) {
            const uint8_t *b = events[i].bytes;
            if (mcmAt < 0 && b[0] == 0xB0 && b[1] == 6 && b[2] == 15) {
                mcmAt = i;
            }
            if (onAt < 0 && b[0] == 0x91 && b[1] == 84 && b[2] == 100) {
                onAt = i;
            }
            if (offAt < 0 && b[0] == 0x81 && b[1] == 84) {
                offAt = i;
            }
        }
        check(mcmAt >= 0 && onAt > mcmAt && offAt > onAt,
              "out: the MCM first, the thru note and its off on member channel 2");
        int ringOut = 0;
        for (int i = r0; i < atomic_load(&recordCount); i++) {
            if (records[i].cycle >= events[e1 < en ? e1 : 0].cycle && records[i].r.data[1] == 84) {
                ringOut++;
            }
        }
        check(ringOut == 0, "out: encoded mpe, nothing into Anton's note ring");
        anton_source_ports(rt, 0, "{\"outputs\": {\"usbdev1\": {\"to\": \"chain\"}}}", 2000);
        usleep(50000);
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
