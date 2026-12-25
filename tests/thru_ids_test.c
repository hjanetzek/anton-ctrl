/*
 * thru_ids_test.c - the router's thru and note ids (API 25; docs/note-ids-
 * plan.md "The thru"), through host-I/O ports (anton_hostio_cycle: the same
 * MidiCycle::cycle as a JACK client's; no JACK here). Two chains, each a
 * source with a fake zynthian router before it (a zynring v2 producer of
 * the chain's output ring, the same events on Port 1, as
 * note_ring_in_test.c) and a fake reader of Anton's note ring; each source's
 * port map sends midi1 (MIDI IO 1: where the firmware's MidiRouter forwards
 * Port 1 in, USB DEV 1) to the chain.
 *
 * - a thru-only preset (tests/fixtures/thruids: it plays no notes): one
 *   input note -> exactly one note on in Anton's ring and on the port, with
 *   the input's id (the router's, or the input stage's stand-in), no parent;
 *   its pressure (N3: a UMP poly pressure record) and its note off the
 *   same id;
 * - midi.thru(false) (the preset, by a CC): no note, poly pressure or
 *   control change of the input forwarded; midi.thru(true):
 *   forwarded again with the input's id;
 * - the chain's output encoded mpe: the forwarded note one voice (one note
 *   on, on a member channel);
 * - (API 27) one note on per id: the port map routing midi1 and usbhost1
 *   (where the router forwards Port 1 in) both into the chain: one record
 *   per note on, one note off, one poly pressure (the copies dropped and
 *   counted: anton_stats "dedupe");
 * - Echo (presets/MPE/Echo.eproj, midi.thru(false)): one input note -> the
 *   dry note (parent the input, during its life) and its three echoes
 *   (parent the input, REPLAY), each its own id, none the input's: four note
 *   ons of the key in the ring and on the port, no fifth (the thru's).
 *
 *   build/thru_ids_test [--thru tests/fixtures/thruids/thruids.epr]
 *                       [--echo presets/MPE/Echo.eproj]
 */
#define _GNU_SOURCE
#include "anton.h"
#include "anton_hostio.h"
#include "../third_party/zynring/zynring.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RATE 48000
#define FRAMES 256
#define CAPACITY 512
#define MAX_KEPT 8192
#define CHAINS 2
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

enum { TO_RING = 1, TO_PORT = 2, TO_BOTH = 3 };
typedef struct {
    uint8_t bytes[3];
    uint8_t size;
    uint32_t frame;
    uint32_t id;
    int to;
} RouterEvent;

typedef struct {
    int chain;
    int cycle;
    uint32_t frame;
    uint8_t size;
    uint8_t bytes[3];
} Event;
typedef struct {
    int chain;
    int cycle;
    zynring_midi r;
} Record;

typedef struct {
    anton_hostio *io;
    Ring *in, *out;
    int outCursor;
    RouterEvent pending[8];
    int pendingCount;
    atomic_int pendingReady;
    atomic_uint frameBase;
} Chain;

static anton_runtime *rt;
static Chain chains[CHAINS];
static Event events[MAX_KEPT];
static atomic_int eventCount = 0;
static Record records[MAX_KEPT];
static atomic_int recordCount = 0;
static atomic_int stopProcess = 0;
static atomic_int cycles = 0;
static unsigned long cycleErrors = 0;

static void *process(void *arg)
{
    (void)arg;
    static anton_hostio_event out[512];
    static uint8_t outBytes[8192];
    static anton_hostio_event in[16];
    static uint8_t inBytes[16][3];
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
        const int k = atomic_load(&cycles);
        for (int c = 0; c < CHAINS; c++) {
            Chain *ch = &chains[c];
            const uint32_t frameTime = atomic_load(&ch->frameBase) + (uint32_t)k * FRAMES;
            int inCount = 0;
            const int ready = atomic_load(&ch->pendingReady);
            if (ready) {
                for (int i = 0; i < ch->pendingCount; i++) {
                    const RouterEvent *e = &ch->pending[i];
                    if (e->to & TO_RING) {
                        zynring_midi_meta meta;
                        memset(&meta, 0, sizeof meta);
                        meta.frame = frameTime + e->frame;
                        meta.id = e->id;
                        meta.zmip = 0;
                        meta.zmop = 5;
                        meta.flags = e->id ? 0 : ZYNRING_MIDI_STANDIN;
                        meta.src_chan = e->bytes[0] & 0x0F;
                        meta.src_key = e->bytes[1];
                        zynring_midi_push(&ch->in->header, &meta, e->bytes, e->size);
                    }
                    if (e->to & TO_PORT) {
                        memcpy(inBytes[inCount], e->bytes, e->size);
                        in[inCount].frame = e->frame;
                        in[inCount].port = ANTON_PORT_PORT1;
                        in[inCount].size = e->size;
                        in[inCount].data = inBytes[inCount];
                        inCount++;
                    }
                }
            }
            zynring_watchdog(&ch->in->header);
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
            const int result = anton_hostio_cycle(ch->io, &args);
            if (ready) {
                atomic_store(&ch->pendingReady, 0);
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
                events[n].chain = c;
                events[n].cycle = k;
                events[n].frame = out[i].frame;
                events[n].size = (uint8_t)out[i].size;
                memcpy(events[n].bytes, out[i].data, out[i].size);
                atomic_store(&eventCount, n + 1);
            }
            zynring *o = &ch->out->header;
            zynring_resume(o, ch->outCursor);
            const uint32_t end = zynring_written(o);
            for (uint32_t at = zynring_read_index(o, ch->outCursor); at != end; at++) {
                const int n = atomic_load(&recordCount);
                if (n < MAX_KEPT) {
                    records[n].chain = c;
                    records[n].cycle = k;
                    records[n].r = *(const zynring_midi *)zynring_at(o, at);
                    atomic_store(&recordCount, n + 1);
                }
            }
            zynring_release(o, ch->outCursor, end);
        }
        atomic_store(&cycles, k + 1);
    }
    return NULL;
}

static void route(int c, const RouterEvent *list, int n)
{
    Chain *ch = &chains[c];
    while (atomic_load(&ch->pendingReady)) {
        usleep(500);
    }
    memcpy(ch->pending, list, sizeof(RouterEvent) * (size_t)n);
    ch->pendingCount = n;
    atomic_store(&ch->pendingReady, 1);
    while (atomic_load(&ch->pendingReady)) {
        usleep(500);
    }
}

static void route1(int c, uint8_t b0, uint8_t b1, uint8_t b2, uint8_t size, uint32_t id, int to)
{
    RouterEvent e;
    memset(&e, 0, sizeof e);
    e.bytes[0] = b0;
    e.bytes[1] = b1;
    e.bytes[2] = b2;
    e.size = size;
    e.frame = 40;
    e.id = id;
    e.to = to;
    route(c, &e, 1);
}

static int isOn(const uint8_t *b, int size)
{
    return size == 3 && (b[0] & 0xF0) == 0x90 && b[2] > 0;
}
static int isOff(const uint8_t *b, int size)
{
    return size == 3 && ((b[0] & 0xF0) == 0x80 || ((b[0] & 0xF0) == 0x90 && b[2] == 0));
}

/* the chain's records from index `from` of a kind (0x90 on, 0x80 off, 0xA0
 * poly) on key: their count, the first max into out */
static int recordsOf(int c, int from, uint8_t kind, uint8_t key, const zynring_midi **out, int max)
{
    int n = 0;
    const int to = atomic_load(&recordCount);
    for (int i = from; i < to; i++) {
        const zynring_midi *m = &records[i].r;
        if (records[i].chain != c) {
            continue;
        }
        if (m->flags & ZYNRING_MIDI_UMP) {
            /* (N3, API 28) a note's pressure: a UMP poly pressure record */
            uint8_t note = 0xFF;
            if (kind == 0xA0
                && zynring_ump_expr_decode(m->data, &note, NULL) == ZYNRING_EXPR_PRESSURE
                && note == key && m->src_key == key) {
                if (n < max) {
                    out[n] = m;
                }
                n++;
            }
            continue;
        }
        if (m->size < 2 || m->data[1] != key) {
            continue;
        }
        const int match = kind == 0x90   ? isOn(m->data, m->size)
                          : kind == 0x80 ? isOff(m->data, m->size)
                          : kind == 0xA0 ? 0 /* (no poly pressure records, N3) */
                                         : (m->data[0] & 0xF0) == kind;
        if (match) {
            if (n < max) {
                out[n] = m;
            }
            n++;
        }
    }
    return n;
}

/* the chain's port events from index `from`: note ons of key (any channel) */
static int eventOns(int c, int from, uint8_t key, int *channel)
{
    int n = 0;
    const int to = atomic_load(&eventCount);
    for (int i = from; i < to; i++) {
        if (events[i].chain == c && isOn(events[i].bytes, events[i].size)
            && events[i].bytes[1] == key) {
            if (channel) {
                *channel = events[i].bytes[0] & 0x0F;
            }
            n++;
        }
    }
    return n;
}

static int eventsLike(int c, int from, uint8_t b0, int b1)
{
    int n = 0;
    const int to = atomic_load(&eventCount);
    for (int i = from; i < to; i++) {
        if ((c < 0 || events[i].chain == c) && events[i].bytes[0] == b0
            && (b1 < 0 || (events[i].size > 1 && events[i].bytes[1] == b1))) {
            n++;
        }
    }
    return n;
}

/* the chain's frame counter at cycle 0 from a note on of key both on the port
 * and in Anton's ring in one cycle; 0 found none */
static int learnBase(int c, int r0, int e0, uint8_t key)
{
    const int rn = atomic_load(&recordCount), en = atomic_load(&eventCount);
    for (int i = r0; i < rn; i++) {
        if (records[i].chain != c || !isOn(records[i].r.data, records[i].r.size)
            || records[i].r.data[1] != key) {
            continue;
        }
        for (int j = e0; j < en; j++) {
            if (events[j].chain == c && events[j].cycle == records[i].cycle
                && isOn(events[j].bytes, events[j].size) && events[j].bytes[1] == key) {
                atomic_store(&chains[c].frameBase, records[i].r.frame - events[j].frame
                                                       - (uint32_t)events[j].cycle * FRAMES);
                return 1;
            }
        }
    }
    return 0;
}

static char logLines[1024][160];
static int logCount = 0;

static int logged(const char *text, int ms)
{
    static anton_log_line got[256];
    for (int waited = 0;; waited += 10) {
        int overflow = 0;
        const int n = anton_read_log(rt, got, 256, &overflow);
        for (int i = 0; i < n && logCount < 1024; i++) {
            snprintf(logLines[logCount++], sizeof logLines[0], "%s", got[i].text);
        }
        for (int i = 0; i < logCount; i++) {
            if (strstr(logLines[i], text)) {
                return 1;
            }
        }
        if (waited >= ms) {
            return 0;
        }
        usleep(10000);
    }
}

static long long mpeOutNotes(int slot)
{
    char *json = NULL;
    anton_stats(rt, &json);
    long long v = -1;
    /* (the sources in slot order; the hostio's "mpe" "out" "notes") */
    const char *at = json;
    for (int s = 0; at && s <= slot; s++) {
        at = strstr(at + (s ? 1 : 0), "\"out\":{\"active\":");
    }
    if (at) {
        const char *p = strstr(at, "\"notes\":");
        v = p ? atoll(p + 8) : -1;
    }
    anton_free(json);
    return v;
}

/* a figure of the source in slot's "hostio" stats: the number after key
 * (a "%*d" in key skips a number) */
static long long statOf(int slot, const char *key)
{
    char *json = NULL;
    anton_stats(rt, &json);
    long long v = -1;
    const char *at = json;
    for (int s = 0; at && s <= slot; s++) {
        at = strstr(at + (s ? 1 : 0), "\"hostio\":{");
    }
    const char *skip = strstr(key, "%*d");
    if (at && !skip) {
        const char *p = strstr(at, key);
        v = p ? atoll(p + strlen(key)) : -1;
    } else if (at) {
        char head[96];
        snprintf(head, sizeof head, "%.*s", (int)(skip - key), key);
        const char *p = strstr(at, head);
        if (p) {
            p += strlen(head);
            while (*p == '-' || (*p >= '0' && *p <= '9')) {
                p++;
            }
            const char *tail = skip + 3;
            if (strncmp(p, tail, strlen(tail)) == 0) {
                v = atoll(p + strlen(tail));
            }
        }
    }
    anton_free(json);
    return v;
}

static uint32_t routerId(uint32_t counter)
{
    return zynring_id_make(ZYNRING_ID_ROUTER, counter);
}

static int openChain(int c, const char *preset)
{
    if (anton_source_load(rt, c, preset, NULL, NULL, ANTON_PORT_PORT1, 30000) != ANTON_OK) {
        char text[256];
        anton_last_error(rt, text, sizeof text);
        fprintf(stderr, "anton_source_load %s: %s\n", preset, text);
        return 0;
    }
    anton_hostio_options o;
    anton_hostio_options_init(&o);
    o.rate = RATE;
    o.max_block = FRAMES;
    Chain *ch = &chains[c];
    ch->io = anton_hostio_open(rt, c, &o, 10000);
    if (!ch->io) {
        fprintf(stderr, "anton_hostio_open %d failed\n", c);
        return 0;
    }
    ch->in = calloc(1, sizeof(Ring));
    ch->out = calloc(1, sizeof(Ring));
    zynring_init(&ch->in->header, CAPACITY, sizeof(zynring_midi));
    zynring_init(&ch->out->header, CAPACITY, sizeof(zynring_midi));
    ch->outCursor = zynring_claim(&ch->out->header);
    return anton_source_ports(rt, c, "{\"outputs\": {\"midi1\": {\"to\": \"chain\"}}}", 2000)
               == ANTON_OK
           && anton_source_note_rings(rt, c, ch->out, ch->in) == ANTON_OK;
}

int main(int argc, char **argv)
{
    const char *thruPreset = "tests/fixtures/thruids/thruids.epr";
    const char *echoPreset = "presets/MPE/Echo.eproj";
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--thru") == 0) {
            thruPreset = argv[i + 1];
        } else if (strcmp(argv[i], "--echo") == 0) {
            echoPreset = argv[i + 1];
        }
    }
    char dir[] = "/tmp/thru_ids_test.XXXXXX";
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
    check(anton_api_version() >= 25, "API 25 or later");
    if (!openChain(0, thruPreset) || !openChain(1, echoPreset)) {
        check(0, "the two chains: the thru-only preset and Echo, midi1 to the chain, the rings");
        anton_destroy(rt);
        return 1;
    }
    check(logged("THRU ready true", 3000), "the thru-only preset ready, midi.thru() true");
    pthread_t p;
    pthread_create(&p, NULL, process, NULL);
    usleep(300000);

    /* --- the thru-only preset: a port-only note (a stand-in) --- */
    int r0 = atomic_load(&recordCount), e0 = atomic_load(&eventCount);
    route1(0, 0x90, 50, 100, 3, 0, TO_PORT);
    usleep(100000);
    route1(0, 0x80, 50, 0, 3, 0, TO_PORT);
    usleep(100000);
    check(learnBase(0, r0, e0, 50), "the thru's note on Anton's ring and port (its frames)");
    {
        const zynring_midi *on[4], *off[4];
        const int ons = recordsOf(0, r0, 0x90, 50, on, 4);
        const int offs = recordsOf(0, r0, 0x80, 50, off, 4);
        const uint32_t id = ons ? on[0]->id : 0;
        check(ons == 1 && eventOns(0, e0, 50, NULL) == 1,
              "a port-only note: one note on through the thru, in the ring and on the port");
        check(zynring_id_origin(id) == ZYNRING_ID_ANTON && (id & INPUT_BIT) && on[0]->parent == 0,
              "... with the input stage's stand-in id, no parent (the input's note, not a new one)");
        check(offs == 1 && off[0]->id == id, "... its note off the same id");
    }

    /* --- the router's note: its id kept by the thru --- */
    const uint32_t r1 = routerId(201);
    r0 = atomic_load(&recordCount);
    e0 = atomic_load(&eventCount);
    route1(0, 0x90, 60, 100, 3, r1, TO_BOTH);
    usleep(50000);
    route1(0, 0xA0, 60, 40, 3, r1, TO_BOTH);
    usleep(50000);
    route1(0, 0x80, 60, 0, 3, r1, TO_BOTH);
    usleep(100000);
    {
        const zynring_midi *on[4], *poly[4], *off[4];
        const int ons = recordsOf(0, r0, 0x90, 60, on, 4);
        const int polys = recordsOf(0, r0, 0xA0, 60, poly, 4);
        const int offs = recordsOf(0, r0, 0x80, 60, off, 4);
        char line[200];
        snprintf(line, sizeof line,
                 "the router's note: exactly one note on in the ring (%d) and on the port (%d)",
                 ons, eventOns(0, e0, 60, NULL));
        check(ons == 1 && eventOns(0, e0, 60, NULL) == 1, line);
        snprintf(line, sizeof line, "... with the router's id (%08x, want %08x), no parent (%08x)",
                 ons ? on[0]->id : 0, r1, ons ? on[0]->parent : 0);
        check(ons == 1 && on[0]->id == r1 && on[0]->parent == 0, line);
        check(polys == 1 && poly[0]->id == r1, "... its poly pressure the same id");
        check(offs == 1 && off[0]->id == r1, "... its note off the same id");
    }

    /* --- midi.thru(false): nothing of the input's channel messages --- */
    route1(0, 0xBF, 119, 0, 3, 0, TO_BOTH);
    check(logged("THRU true false", 2000), "midi.thru(false): it was true, now false");
    usleep(50000);
    const uint32_t r2 = routerId(202);
    r0 = atomic_load(&recordCount);
    e0 = atomic_load(&eventCount);
    route1(0, 0x90, 62, 100, 3, r2, TO_BOTH);
    usleep(50000);
    route1(0, 0xA0, 62, 40, 3, r2, TO_BOTH);
    route1(0, 0xB0, 1, 99, 3, 0, TO_BOTH);
    usleep(50000);
    route1(0, 0x80, 62, 0, 3, r2, TO_BOTH);
    usleep(100000);
    {
        const zynring_midi *m[4];
        const int any = recordsOf(0, r0, 0x90, 62, m, 4) + recordsOf(0, r0, 0xA0, 62, m, 4)
                        + recordsOf(0, r0, 0x80, 62, m, 4);
        check(any == 0 && eventOns(0, e0, 62, NULL) == 0 && eventsLike(0, e0, 0xA0, 62) == 0,
              "thru off: the note, its poly pressure and its off not forwarded");
        check(eventsLike(0, e0, 0xB0, 1) == 0, "thru off: a control change not forwarded");
    }
    route1(0, 0xBF, 119, 127, 3, 0, TO_BOTH);
    check(logged("THRU false true", 2000), "midi.thru(true): it was false, now true");
    usleep(50000);
    const uint32_t r3 = routerId(203);
    r0 = atomic_load(&recordCount);
    e0 = atomic_load(&eventCount);
    route1(0, 0x90, 64, 100, 3, r3, TO_BOTH);
    usleep(50000);
    route1(0, 0x80, 64, 0, 3, r3, TO_BOTH);
    usleep(100000);
    {
        const zynring_midi *on[4];
        const int ons = recordsOf(0, r0, 0x90, 64, on, 4);
        check(ons == 1 && on[0]->id == r3 && eventOns(0, e0, 64, NULL) == 1,
              "thru on again: one note on, the router's id");
    }

    /* --- encoded mpe: the forwarded note one voice --- */
    check(anton_source_ports(rt, 0,
                             "{\"outputs\": {\"midi1\": {\"to\": \"chain\", \"encoding\": \"mpe\"}}}",
                             2000) == ANTON_OK,
          "the port map: midi1 to the chain, encoded mpe");
    usleep(100000);
    {
        const long long before = mpeOutNotes(0);
        const uint32_t r4 = routerId(204);
        r0 = atomic_load(&recordCount);
        e0 = atomic_load(&eventCount);
        route1(0, 0x90, 66, 100, 3, r4, TO_BOTH);
        usleep(50000);
        route1(0, 0x80, 66, 0, 3, r4, TO_BOTH);
        usleep(100000);
        int channel = -1;
        const int ons = eventOns(0, e0, 66, &channel);
        char line[160];
        snprintf(line, sizeof line,
                 "mpe: the forwarded note one voice (%d note on, member channel %d; the "
                 "encoder's notes %lld -> %lld)",
                 ons, channel + 1, before, mpeOutNotes(0));
        check(ons == 1 && channel >= 1 && mpeOutNotes(0) == before + 1, line);
        const zynring_midi *m[4];
        check(recordsOf(0, r0, 0x90, 66, m, 4) == 0, "mpe: nothing into Anton's note ring");
    }
    anton_source_ports(rt, 0, "{\"outputs\": {\"midi1\": {\"to\": \"chain\"}}}", 2000);

    /* --- (API 27) one note on per id: the router forwards Port 1 in to
     * MIDI 1 and USB HOST 1, the port map routes both into the chain: one
     * record per note (the copy's on and off dropped), counted --- */
    check(anton_source_ports(rt, 0,
                             "{\"merge\": true, \"outputs\": {\"midi1\": {\"to\": \"chain\"}, "
                             "\"usbhost1\": {\"to\": \"chain\"}}}",
                             2000) == ANTON_OK,
          "the port map: midi1 and usbhost1 to the chain (merge)");
    usleep(100000);
    {
        const long long d0 = statOf(0, "\"dedupe\":{\"ons\":");
        const uint32_t r6 = routerId(206);
        r0 = atomic_load(&recordCount);
        e0 = atomic_load(&eventCount);
        route1(0, 0x90, 67, 100, 3, r6, TO_BOTH);
        usleep(50000);
        route1(0, 0xA0, 67, 40, 3, r6, TO_BOTH);
        usleep(50000);
        route1(0, 0x80, 67, 0, 3, r6, TO_BOTH);
        usleep(100000);
        const zynring_midi *on[4], *off[4], *poly[4];
        const int ons = recordsOf(0, r0, 0x90, 67, on, 4);
        const int offs = recordsOf(0, r0, 0x80, 67, off, 4);
        const int polys = recordsOf(0, r0, 0xA0, 67, poly, 4);
        char line[220];
        snprintf(line, sizeof line,
                 "two forwarded copies into one chain: one note on in the ring (%d) and on the "
                 "port (%d), the router's id; one note off (%d); one poly pressure (%d)",
                 ons, eventOns(0, e0, 67, NULL), offs, polys);
        check(ons == 1 && on[0]->id == r6 && eventOns(0, e0, 67, NULL) == 1 && offs == 1
                  && off[0]->id == r6 && polys == 1,
              line);
        const long long d1 = statOf(0, "\"dedupe\":{\"ons\":");
        const long long f1 = statOf(0, "\"dedupe\":{\"ons\":%*d,\"offs\":");
        snprintf(line, sizeof line, "anton_stats dedupe: the copy's note on dropped (%lld -> %lld), "
                 "its off (%lld)", d0, d1, f1);
        check(d1 == d0 + 1 && f1 >= 1, line);
    }
    anton_source_ports(rt, 0, "{\"outputs\": {\"midi1\": {\"to\": \"chain\"}}}", 2000);

    /* --- Echo (midi.thru(false)): only its own notes --- */
    r0 = atomic_load(&recordCount);
    e0 = atomic_load(&eventCount);
    route1(1, 0x90, 52, 100, 3, 0, TO_PORT);
    usleep(100000);
    route1(1, 0x80, 52, 0, 3, 0, TO_PORT);
    usleep(1200000);
    check(learnBase(1, r0, e0, 52), "Echo's notes on Anton's ring and port (their frames)");
    const uint32_t r5 = routerId(205);
    r0 = atomic_load(&recordCount);
    e0 = atomic_load(&eventCount);
    route1(1, 0x90, 60, 100, 3, r5, TO_BOTH);
    usleep(100000);
    route1(1, 0x80, 60, 0, 3, r5, TO_BOTH);
    usleep(1300000);
    {
        const zynring_midi *on[8], *off[8];
        const int ons = recordsOf(1, r0, 0x90, 60, on, 8);
        const int offs = recordsOf(1, r0, 0x80, 60, off, 8);
        int input = 0, made = 0, dry = 0, replays = 0, distinct = 1;
        for (int i = 0; i < ons && i < 8; i++) {
            input += on[i]->id == r5;
            made += on[i]->parent == r5;
            dry += on[i]->parent == r5 && !(on[i]->flags & ZYNRING_MIDI_REPLAY);
            replays += on[i]->parent == r5 && (on[i]->flags & ZYNRING_MIDI_REPLAY);
            for (int j = 0; j < i; j++) {
                distinct = distinct && on[i]->id != on[j]->id;
            }
        }
        char line[200];
        snprintf(line, sizeof line,
                 "Echo: four note ons of the key in the ring (%d) and on the port (%d): the dry "
                 "note and three echoes, no thru copy",
                 ons, eventOns(1, e0, 60, NULL));
        check(ons == 4 && eventOns(1, e0, 60, NULL) == 4, line);
        check(input == 0 && distinct, "Echo: each its own id, none the input's");
        snprintf(line, sizeof line,
                 "Echo: each made from the input (%d), the dry note during its life (%d), the "
                 "echoes from its start (REPLAY: %d)",
                 made, dry, replays);
        check(made == 4 && dry == 1 && replays == 3, line);
        check(offs == 4, "Echo: four note offs");
    }

    atomic_store(&stopProcess, 1);
    pthread_join(p, NULL);
    {
        char line[96];
        snprintf(line, sizeof line, "%d cycles, %lu errors", atomic_load(&cycles), cycleErrors);
        check(atomic_load(&cycles) > 300 && cycleErrors == 0, line);
    }
    for (int c = 0; c < CHAINS; c++) {
        anton_source_note_rings(rt, c, NULL, NULL);
        zynring_unclaim(&chains[c].out->header, chains[c].outCursor);
        anton_hostio_close(chains[c].io, 10000);
    }
    anton_destroy(rt);
    for (int c = 0; c < CHAINS; c++) {
        free(chains[c].in);
        free(chains[c].out);
    }
    printf("%s (%d failures)\n", failures ? "FAILED" : "passed", failures);
    return failures ? 1 : 0;
}
