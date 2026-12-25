/*
 * follow_wide_test.c - channel-wide expression followed (API 28,
 * docs/modulation.md "Parents followed", docs/mpe-plan.md "As built
 * (parents followed)"): MPE Arp (presets/MPE/MPE_Arp.eproj: midi.thru(false),
 * the engine's arp with follow, 32 steps a second, gate 98 %) through a
 * host-I/O port (anton_hostio_cycle: the same MidiCycle::cycle as a JACK
 * client's; no JACK here), fed as zynthian's router feeds a chain: its
 * output ring's records (the vendored zynring.h) and the same events on Port
 * 1 before each of Anton's cycles; the arp's notes read back from Anton's
 * own note ring (the default encoding with a ring: UMP expression records,
 * decoded by zynmpe's mpe_ump_to_note_expr) and, encoded mpe, from the
 * port (member-channel bend, pressure, CC 74).
 *
 * - channel mode (a keygrid, zynthian marking the device MPE: every channel
 *   1 record flagged MASTER): RPN 0 of 2 semitones, the held note and its
 *   bends on channel 1; every arp note at exactly the master's bend (+1,
 *   -0.5, +1.5 semitones), from its note on (its starting value) and passed
 *   on while it sounds;
 * - a plain input (the port map's "inputs" "usbdev1" "mpe" "off", records
 *   unflagged): channel 3's bend (+1 over the plain range 2, then +6 over
 *   RPN 0's 12) on the arp notes of channel 3's held note, none on those of
 *   channel 4's; the same with the port map's default (learning, no zone);
 * - MPE (the router's marks): a member note's own bend plus the master's
 *   bend (6 + 1, 6 + 0, 12 + 0);
 * - pressure and timbre: the master's on the arp notes of a member note
 *   without its own; its own pressure then wins (the master's later
 *   pressure not passed on), timbre still the master's;
 * - anton_stats "follow" "wide" counting, "wideEvicted" 0; no allocation
 *   and no lock inside the cycle (tests/rt_inside.h; glibc only, not under
 *   a sanitizer).
 *
 *   build/follow_wide_test [--preset presets/MPE/MPE_Arp.eproj]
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
#define MAX_KEPT 65536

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
    uint8_t bytes[3];
    uint8_t size;
    uint8_t flags; /* the record's (MPE, MASTER; STANDIN added without an id) */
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
    static anton_hostio_event out[1024];
    static uint8_t outBytes[16384];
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
                    meta.flags = (uint8_t)((e->id ? 0 : ZYNRING_MIDI_STANDIN) | e->flags);
                    meta.src_chan = e->bytes[0] & 0x0F;
                    meta.src_key = (e->bytes[0] & 0xF0) <= 0xA0 ? e->bytes[1] : ZYNRING_MIDI_NONE;
                    zynring_midi_push(r, &meta, e->bytes, e->size);
                }
                if ((e->to & TO_PORT) && inCount < 60) {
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
        args.out_max = 1024;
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

/* the router's events for the next cycle, that cycle run: its number */
static int route(const RouterEvent *list, int n)
{
    while (atomic_load(&pendingReady)) {
        usleep(200);
    }
    memcpy(pending, list, sizeof(RouterEvent) * (size_t)n);
    pendingCount = n;
    atomic_store(&pendingReady, 1);
    while (atomic_load(&pendingReady)) {
        usleep(200);
    }
    return atomic_load(&antonCycles) - 1;
}

static RouterEvent msg(uint8_t b0, uint8_t b1, uint8_t b2, uint32_t id, uint8_t flags)
{
    RouterEvent e;
    memset(&e, 0, sizeof e);
    e.bytes[0] = b0;
    e.bytes[1] = b1;
    e.bytes[2] = b2;
    e.size = (b0 & 0xF0) == 0xD0 ? 2 : 3;
    e.frame = 40;
    e.id = id;
    e.to = TO_BOTH;
    e.flags = flags;
    return e;
}

static int route1(uint8_t b0, uint8_t b1, uint8_t b2, uint32_t id, uint8_t flags)
{
    RouterEvent e = msg(b0, b1, b2, id, flags);
    return route(&e, 1);
}

/* a bend of value (0-16383) on chan: the cycle it went in */
static int bend(uint8_t chan, int value, uint8_t flags)
{
    return route1((uint8_t)(0xE0 | chan), (uint8_t)(value & 0x7F), (uint8_t)(value >> 7), 0,
                  flags);
}

/* RPN 0 (the bend range) of st semitones on chan */
static void rpn0(uint8_t chan, int st, uint8_t flags)
{
    RouterEvent list[4] = { msg((uint8_t)(0xB0 | chan), 101, 0, 0, flags),
                            msg((uint8_t)(0xB0 | chan), 100, 0, 0, flags),
                            msg((uint8_t)(0xB0 | chan), 6, (uint8_t)st, 0, flags),
                            msg((uint8_t)(0xB0 | chan), 38, 0, 0, flags) };
    for (int i = 0; i < 4; i++) {
        list[i].frame = 10 + (uint32_t)i;
    }
    route(list, 4);
}

static uint32_t routerId(uint32_t counter)
{
    return zynring_id_make(ZYNRING_ID_ROUTER, counter);
}

static long long followStat(const char *key)
{
    char *json = NULL;
    anton_stats(rt, &json);
    long long v = -1;
    const char *at = json ? strstr(json, "\"hostio\":{\"cycles\"") : NULL;
    if (at) {
        at = strstr(at, "\"follow\":{");
    }
    if (at) {
        char pattern[64];
        snprintf(pattern, sizeof pattern, "\"%s\":", key);
        const char *p = strstr(at, pattern);
        v = p ? atoll(p + strlen(pattern)) : -1;
    }
    anton_free(json);
    return v;
}

static atomic_int running = 0;

static int ports(const char *map)
{
    const int ok = anton_source_ports(rt, 0, map, 2000) == ANTON_OK;
    const int until = atomic_load(&antonCycles) + 4;
    for (int i = 0; atomic_load(&running) && i < 4000 && atomic_load(&antonCycles) < until; i++) {
        usleep(1000);
    }
    return ok;
}

/* --- what the arp's notes got --- */

/* a value of the kind looked at, at an arp note (its start: the first
 * right after its note on, at its frame) */
typedef struct {
    int cycle;
    double value;
    int start;
} Seen;
#define MAX_SEEN 4096
static Seen seen[MAX_SEEN];
static int seenCount = 0;
static int notesSeen = 0;

/* Anton's ring from record `from` to `to`: the note ons made from one of
 * parents (n), the dim records of each after its note on */
static void seenOnRing(int from, int to, const uint32_t *parents, int n, int dim)
{
    seenCount = 0;
    notesSeen = 0;
    static uint32_t ids[4096];
    static uint32_t onFrame[4096];
    static int started[4096];
    int idCount = 0;
    for (int i = from; i < to; i++) {
        const zynring_midi *m = &records[i].r;
        if (!(m->flags & ZYNRING_MIDI_UMP) && m->size == 3 && (m->data[0] & 0xF0) == 0x90
            && m->data[2] > 0) {
            int mine = 0;
            for (int k = 0; k < n; k++) {
                mine = mine || m->parent == parents[k];
            }
            if (mine && idCount < 4096) {
                ids[idCount] = m->id;
                onFrame[idCount] = m->frame;
                started[idCount] = 0;
                idCount++;
                notesSeen++;
            }
            continue;
        }
        if (!(m->flags & ZYNRING_MIDI_UMP) || m->size != 8) {
            continue;
        }
        int k = idCount - 1;
        while (k >= 0 && ids[k] != m->id) {
            k--;
        }
        mpe_event e;
        if (k < 0 || !mpe_ump_to_note_expr(m->data, m->id, m->src_chan, &e) || e.dim != dim) {
            continue;
        }
        if (seenCount < MAX_SEEN) {
            seen[seenCount].cycle = records[i].cycle;
            seen[seenCount].value = e.value;
            seen[seenCount].start = !started[k] && m->frame == onFrame[k];
            seenCount++;
        }
        started[k] = 1;
    }
}

/* the port's MPE from event `from` to `to`: the arp's notes on member
 * channels (2-16), each one's values of dim on its channel while it
 * sounds (pitch over the members' 48 semitones) */
static void seenOnMpe(int from, int to, int dim)
{
    seenCount = 0;
    notesSeen = 0;
    int sounding[16] = { 0 }, started[16] = { 0 };
    int onCycle[16] = { 0 };
    uint32_t onAt[16] = { 0 };
    for (int i = from; i < to; i++) {
        const uint8_t *b = events[i].bytes;
        const int type = b[0] & 0xF0, ch = b[0] & 0x0F;
        if (ch == 0) {
            continue;
        }
        if (events[i].size == 3 && type == 0x90 && b[2] > 0) {
            sounding[ch] = 1;
            started[ch] = 0;
            onCycle[ch] = events[i].cycle;
            onAt[ch] = events[i].frame;
            notesSeen++;
            continue;
        }
        if (events[i].size == 3 && (type == 0x80 || type == 0x90)) {
            sounding[ch] = 0;
            continue;
        }
        double v;
        if (dim == MPE_DIM_PITCH && events[i].size == 3 && type == 0xE0) {
            v = ((b[1] | (b[2] << 7)) - 8192) / 8192.0 * 48.0;
        } else if (dim == MPE_DIM_PRESSURE && events[i].size == 2 && type == 0xD0) {
            v = b[1] / 127.0;
        } else if (dim == MPE_DIM_TIMBRE && events[i].size == 3 && type == 0xB0 && b[1] == 74) {
            v = b[2] / 127.0;
        } else {
            continue;
        }
        if (!sounding[ch] || seenCount >= MAX_SEEN) {
            continue;
        }
        seen[seenCount].cycle = events[i].cycle;
        seen[seenCount].value = v;
        seen[seenCount].start =
            !started[ch] && events[i].cycle == onCycle[ch] && events[i].frame == onAt[ch];
        seenCount++;
        started[ch] = 1;
    }
}

/* the values a kind should have: from each cycle on (the input's), the
 * value; the arp notes' values checked against the window they fall in
 * (none within a few cycles of a change: the firmware's notes made ahead) */
typedef struct {
    int cycle;
    double value;
} Change;

static void checkWindows(const char *what, const Change *changes, int n, double tolerance,
                         int startsEach, double before)
{
    const int margin = 3;
    int wrong = 0, starts[16] = { 0 }, passed = 0, early = 0;
    double wrongValue = 0;
    for (int i = 0; i < seenCount; i++) {
        const Seen *s = &seen[i];
        if (s->cycle < changes[0].cycle) {
            /* (before the first change: the value left from before, or none) */
            early += fabs(s->value - before) > tolerance;
            continue;
        }
        int w = -1, at = -1;
        for (int k = 0; k < n; k++) {
            if (s->cycle >= changes[k].cycle + margin
                && (k + 1 == n || s->cycle < changes[k + 1].cycle)) {
                w = k;
            }
            if (s->cycle >= changes[k].cycle && s->cycle < changes[k].cycle + margin) {
                at = k;
            }
        }
        if (w < 0 && at >= 0 && !s->start) {
            /* passed on at the change: the new value */
            w = at;
        }
        if (w < 0) {
            continue;
        }
        if (isnan(changes[w].value) || fabs(s->value - changes[w].value) > tolerance) {
            if (!wrong) {
                wrongValue = s->value;
                printf("   %s: at cycle %d %.6f, the window from cycle %d %.6f\n", what, s->cycle,
                       s->value, changes[w].cycle, changes[w].value);
            }
            wrong++;
            continue;
        }
        if (s->start) {
            starts[w]++;
        } else {
            passed++;
        }
    }
    char line[512];
    int len = snprintf(line, sizeof line, "%s: %d arp notes; starting values", what, notesSeen);
    int startsOk = 1;
    for (int k = 0; k < n && len < (int)sizeof line - 40; k++) {
        len += snprintf(line + len, sizeof line - (size_t)len, " %d at %+.4f", starts[k],
                         changes[k].value);
        startsOk = startsOk && (isnan(changes[k].value) || starts[k] >= startsEach);
    }
    snprintf(line + len, sizeof line - (size_t)len,
             ", %d passed on while sounding, %d wrong (%.4f), %d before", passed, wrong,
             wrongValue, early);
    check(startsOk && wrong == 0 && early == 0 && passed > 0, line);
}

/* hold the arp's notes long enough for a window: ms */
static void hold(int ms)
{
    usleep((useconds_t)ms * 1000);
}

int main(int argc, char **argv)
{
    const char *preset = "presets/MPE/MPE_Arp.eproj";
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--preset") == 0) {
            preset = argv[i + 1];
        }
    }
    lookUpLocks();
    char dir[] = "/tmp/follow_wide_test.XXXXXX";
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
    if (anton_source_load(rt, 0, preset, NULL, NULL, ANTON_PORT_PORT1, 30000) != ANTON_OK) {
        char text[256];
        anton_last_error(rt, text, sizeof text);
        fprintf(stderr, "anton_source_load %s: %s\n", preset, text);
        anton_destroy(rt);
        return 1;
    }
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
    static const char *ringMap = "{\"outputs\": {\"midi1\": {\"to\": \"chain\"}}}";
    static const char *ringMapOff = "{\"outputs\": {\"midi1\": {\"to\": \"chain\"}},"
                                    " \"inputs\": {\"usbdev1\": {\"mpe\": \"off\"}}}";
    static const char *mpeMap =
        "{\"outputs\": {\"midi1\": {\"to\": \"chain\", \"encoding\": \"mpe\"}}}";
    check(ports(ringMap), "the port map: the arp's notes (MIDI 1) into the chain");
    /* Rate 32 steps a second, Gate 98 % (an arp note sounding at nearly every change) */
    anton_set_value(rt, 0, 1, "value", 32, 2000);
    anton_set_value(rt, 0, 2, "value", 98, 2000);
    inRing = calloc(1, sizeof(Ring));
    outRing = calloc(1, sizeof(Ring));
    zynring_init(&inRing->header, CAPACITY, sizeof(zynring_midi));
    zynring_init(&outRing->header, CAPACITY, sizeof(zynring_midi));
    outCursor = zynring_claim(&outRing->header);
    check(anton_source_note_rings(rt, 0, outRing, inRing) == ANTON_OK,
          "Anton's note ring and the router's attached");

    pthread_t p;
    pthread_create(&p, NULL, process, NULL);
    atomic_store(&running, 1);
    usleep(300000);

    /* --- the frames: Anton's frame counter at cycle 0 (an arp note's
     * record and port event) --- */
    {
        const int r0 = atomic_load(&recordCount), e0 = atomic_load(&eventCount);
        RouterEvent on = msg(0x9F, 40, 100, 0, 0);
        on.to = TO_PORT;
        route(&on, 1);
        usleep(200000);
        RouterEvent off = msg(0x8F, 40, 0, 0, 0);
        off.to = TO_PORT;
        route(&off, 1);
        uint32_t base = 0;
        int found = 0;
        const int rn = atomic_load(&recordCount), en = atomic_load(&eventCount);
        for (int i = r0; i < rn && !found; i++) {
            const zynring_midi *m = &records[i].r;
            if (m->size != 3 || (m->data[0] & 0xF0) != 0x90 || m->data[2] == 0) {
                continue;
            }
            for (int j = e0; j < en; j++) {
                if (events[j].cycle == records[i].cycle && events[j].size == 3
                    && events[j].bytes[0] == m->data[0] && events[j].bytes[1] == m->data[1]) {
                    base = m->frame - events[j].frame - (uint32_t)events[j].cycle * FRAMES;
                    found = 1;
                    break;
                }
            }
        }
        check(found, "an arp note on Anton's ring and port (the frame counter learnt)");
        atomic_store(&frameBase, base);
        usleep(200000);
    }
    const unsigned long allocBefore = atomic_load(&allocationsInside);
    const unsigned long locksBefore = atomic_load(&locksInside);
    const long long wide0 = followStat("wide");
    const uint8_t MASTER = ZYNRING_MIDI_MPE | ZYNRING_MIDI_MASTER, MEMBER = ZYNRING_MIDI_MPE;

    /* --- 1. channel mode, the master's bend: the ring, then encoded mpe --- */
    for (int pass = 0; pass < 2; pass++) {
        const int mpe = pass == 1;
        if (mpe) {
            check(ports(mpeMap), "the port map: the arp's notes into the chain encoded mpe");
        }
        const int r0 = atomic_load(&recordCount), e0 = atomic_load(&eventCount);
        const uint32_t held = routerId(100 + (uint32_t)pass);
        rpn0(0, 2, MASTER);
        Change c[4];
        c[0].cycle = route1(0x90, 60, 100, held, MASTER);
        c[0].value = NAN; /* (no bend yet: none) */
        hold(250);
        c[1].cycle = bend(0, 12288, MASTER); /* +1 over 2 */
        c[1].value = 1.0;
        hold(300);
        c[2].cycle = bend(0, 6144, MASTER); /* -0.5 */
        c[2].value = -0.5;
        hold(300);
        c[3].cycle = bend(0, 14336, MASTER); /* +1.5 */
        c[3].value = 1.5;
        hold(300);
        route1(0x80, 60, 0, held, MASTER);
        hold(100);
        bend(0, 8192, MASTER);
        hold(100);
        char what[160];
        if (mpe) {
            seenOnMpe(e0, atomic_load(&eventCount), MPE_DIM_PITCH);
            snprintf(what, sizeof what,
                     "channel mode, encoded mpe: the arp notes' member-channel bends the "
                     "master's (to the 14-bit step over 48)");
            checkWindows(what, c, 4, 48.0 / 8192 * 0.51, 3, 0);
        } else {
            seenOnRing(r0, atomic_load(&recordCount), &held, 1, MPE_DIM_PITCH);
            snprintf(what, sizeof what,
                     "channel mode (MASTER-flagged, RPN 0 of 2), the ring: the arp notes' "
                     "UMP pitch exactly the master's semitones");
            checkWindows(what, c, 4, 1e-4, 3, 0);
        }
    }
    check(ports(ringMap), "the port map: the ring again");

    /* --- 2. a plain input: the channel's bend --- */
    for (int pass = 0; pass < 2; pass++) {
        check(ports(pass == 0 ? ringMapOff : ringMap),
              pass == 0 ? "the port map: Port 1's MPE decoding off (a plain input)"
                        : "the port map: Port 1's default (learning, no zone)");
        const int r0 = atomic_load(&recordCount);
        const uint32_t held = routerId(110 + (uint32_t)pass * 2),
                       other = routerId(111 + (uint32_t)pass * 2);
        Change c[3];
        c[0].cycle = route1(0x92, 62, 100, held, 0);
        c[0].value = pass == 0 ? NAN : 0; /* (the learning input's channel 3 centred before) */
        route1(0x93, 67, 100, other, 0);
        hold(200);
        c[1].cycle = bend(2, 12288, 0); /* +1 over the plain 2 */
        c[1].value = 1.0;
        hold(300);
        rpn0(2, 12, 0);
        c[2].cycle = bend(2, 12288, 0); /* +6 over 12 */
        c[2].value = 6.0;
        hold(300);
        route1(0x82, 62, 0, held, 0);
        route1(0x83, 67, 0, other, 0);
        hold(100);
        bend(2, 8192, 0);
        rpn0(2, 2, 0);
        hold(100);
        const int r1 = atomic_load(&recordCount);
        seenOnRing(r0, r1, &held, 1, MPE_DIM_PITCH);
        checkWindows(pass == 0 ? "a plain input (decoding off): channel 3's held note's arp "
                                 "notes at its channel's bend (+1 over 2, +6 over RPN 0's 12)"
                               : "a plain input (no zone): channel 3's held note's arp notes "
                                 "at its channel's bend",
                     c, 3, 1e-4, 3, 0);
        seenOnRing(r0, r1, &other, 1, MPE_DIM_PITCH);
        char line[160];
        snprintf(line, sizeof line,
                 "  channel 4's held note's arp notes (%d): no bend (%d pitch values)", notesSeen,
                 seenCount);
        check(notesSeen > 5 && seenCount == 0, line);
    }

    /* --- 3. MPE: a member note's bend and the master's added; 4. pressure
     * and timbre: the master's, the member's own pressure winning. The
     * ring, then encoded mpe --- */
    for (int pass = 0; pass < 2; pass++) {
        const int mpe = pass == 1;
        check(ports(mpe ? mpeMap : ringMap), mpe ? "the port map: encoded mpe"
                                                 : "the port map: the zones afresh (the ring)");
        int r0 = atomic_load(&recordCount), e0 = atomic_load(&eventCount);
        uint32_t held = routerId(120 + (uint32_t)pass * 2);
        Change c[4];
        c[0].cycle = route1(0x91, 64, 100, held, MEMBER);
        c[0].value = 0;
        hold(150);
        c[0].cycle = bend(1, 9216, MEMBER); /* the member's +6 over 48 */
        c[0].value = 6.0;
        hold(300);
        c[1].cycle = bend(0, 12288, MASTER); /* the master's +1 over 2 */
        c[1].value = 7.0;
        hold(300);
        c[2].cycle = bend(0, 8192, MASTER);
        c[2].value = 6.0;
        hold(300);
        c[3].cycle = bend(1, 10240, MEMBER); /* the member's +12 */
        c[3].value = 12.0;
        hold(300);
        route1(0x81, 64, 0, held, MEMBER);
        hold(100);
        bend(1, 8192, MEMBER);
        hold(100);
        if (mpe) {
            seenOnMpe(e0, atomic_load(&eventCount), MPE_DIM_PITCH);
        } else {
            seenOnRing(r0, atomic_load(&recordCount), &held, 1, MPE_DIM_PITCH);
        }
        checkWindows(mpe ? "MPE, encoded mpe: the member's bend plus the master's"
                         : "MPE (marks), the ring: the arp notes' pitch the member note's bend "
                           "plus the master's (6, 7, 6, 12)",
                     c, 4, mpe ? 48.0 / 8192 * 0.51 : 1e-4, 3, 0);

        /* 4. pressure and timbre */
        r0 = atomic_load(&recordCount);
        e0 = atomic_load(&eventCount);
        held = routerId(121 + (uint32_t)pass * 2);
        Change pc[3], tc[2];
        route1(0x92, 65, 100, held, MEMBER);
        hold(150);
        pc[0].cycle = route1(0xD0, 64, 0, 0, MASTER);
        pc[0].value = 64 / 127.0;
        tc[0].cycle = route1(0xB0, 74, 100, 0, MASTER);
        tc[0].value = 100 / 127.0;
        hold(300);
        pc[1].cycle = route1(0xD2, 32, 0, 0, MEMBER); /* its own */
        pc[1].value = 32 / 127.0;
        hold(300);
        pc[2].cycle = route1(0xD0, 120, 0, 0, MASTER); /* not passed on: its own stands */
        pc[2].value = 32 / 127.0;
        tc[1].cycle = route1(0xB0, 74, 20, 0, MASTER);
        tc[1].value = 20 / 127.0;
        hold(300);
        route1(0x82, 65, 0, held, MEMBER);
        hold(100);
        route1(0xD0, 0, 0, 0, MASTER);
        route1(0xB0, 74, 64, 0, MASTER);
        hold(100);
        const double tol = mpe ? 0.5 / 127 : 1e-4;
        if (mpe) {
            seenOnMpe(e0, atomic_load(&eventCount), MPE_DIM_PRESSURE);
        } else {
            seenOnRing(r0, atomic_load(&recordCount), &held, 1, MPE_DIM_PRESSURE);
        }
        checkWindows(mpe ? "pressure, encoded mpe: the master's, then the member's own"
                         : "pressure, the ring: the master's (64) on a member note without its "
                           "own, then its own (32) winning over the master's later 120",
                     pc, 3, tol, 2, 0);
        if (mpe) {
            seenOnMpe(e0, atomic_load(&eventCount), MPE_DIM_TIMBRE);
        } else {
            seenOnRing(r0, atomic_load(&recordCount), &held, 1, MPE_DIM_TIMBRE);
        }
        checkWindows(mpe ? "timbre, encoded mpe: the master's CC 74"
                         : "timbre, the ring: the master's CC 74 (100, then 20), the member "
                           "having none",
                     tc, 2, tol, 3, 64 / 127.0);
    }

    const long long wide = followStat("wide") - wide0, evicted = followStat("wideEvicted");
    {
        char line[160];
        snprintf(line, sizeof line,
                 "anton_stats follow: %lld channel-wide values taken in, %lld groups let go",
                 wide, evicted);
        check(wide >= 30 && evicted == 0, line);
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
