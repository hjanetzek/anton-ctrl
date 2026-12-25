/*
 * note_ring_test.c - note ids out of the audio thread (docs/mpe-plan.md A2,
 * A4, A5; docs/note-ids-plan.md N1), through a host-I/O port
 * (anton_hostio_cycle: the same MidiCycle::cycle as a JACK client's; no
 * JACK here) and a fake zynring reader (the vendored
 * third_party/zynring/zynring.h, as zynthian's would read it):
 *
 * - the shipped Echo (presets/MPE): a note into Port 1, its poly pressure,
 *   its note off. Out (the plain encoding): the note at once, two echoes,
 *   the pressure as poly pressure onto the note and replayed onto each echo,
 *   every note its off;
 * - the note ring (anton_source_note_rings, the default encoding: ids with
 *   a ring): one record a message placed on the chain's output, the same
 *   bytes, its frame the cycle's frame counter + the message's offset; the
 *   note played at once made from the input note (its parent, a stand-in
 *   id of the input stage, flags 0), each echo from it with REPLAY (0x20),
 *   every id Anton's (origin 4), each note's off its id, each pressure its
 *   note's id: N3 (API 28), a UMP poly pressure record (ZYNRING_MIDI_UMP,
 *   zynring_ump_expr_decode) after its note's on where the port has the
 *   poly pressure;
 * - the port map's "encoding": "plain" and "mpe" (MPE on member channels,
 *   API 24; tests/mpe_test.py)
 *   write no records, "ids" does again; anton_stats sources[].ports.outputs
 *   .usbdev1.encoding says which;
 * - a ring detached (NULL): no record from then on; one that is not a
 *   zynring v2 ring of zynring_midi records refused (ANTON_EINVAL);
 * - the watchdog: a cursor that holds records and releases none for 256
 *   cycles is evicted (anton_stats "ring" "evicted"), its zynring_resume
 *   says so;
 * - anton_stats "noteIds" and the source's "hostio" figures.
 *
 *   build/note_ring_test [--preset presets/MPE/Echo.eproj]
 */
#define _GNU_SOURCE
#include "anton.h"
#include "anton_hostio.h"
#include "../third_party/zynring/zynring.h"

#include <math.h>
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
#define CAPACITY 1024
#define MAX_KEPT 4096

static int failures = 0;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fflush(stdout);
    if (!ok) {
        failures++;
    }
}

/* --- the ring, as zynthian makes it --- */

typedef struct {
    zynring header;
    zynring_midi records[CAPACITY];
} Ring;

static Ring *ring;
static int cursor = -1;
/* the reader stops releasing (the watchdog's test) */
static atomic_int stalled = 0;

/* --- what came out: the port's events and the ring's records, by cycle --- */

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

/* inputs for the next cycle (the main thread's) */
static atomic_int inputPending = 0;
static uint8_t inputBytes[3];
static int inputSize = 0;

static anton_runtime *rt;
static anton_hostio *io;
static atomic_int stopProcess = 0;
static atomic_int cycles = 0;

static void *process(void *arg)
{
    (void)arg;
    static anton_hostio_event out[512];
    static uint8_t outBytes[8192];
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
        anton_hostio_event in[1];
        int inCount = 0;
        if (atomic_load(&inputPending)) {
            in[0].frame = 10;
            in[0].port = ANTON_PORT_PORT1;
            in[0].size = (uint32_t)inputSize;
            in[0].data = inputBytes;
            inCount = 1;
        }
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
        const int result = anton_hostio_cycle(io, &args);
        if (inCount) {
            atomic_store(&inputPending, 0);
        }
        const int k = atomic_fetch_add(&cycles, 1);
        if (result != ANTON_OK) {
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
        /* the reader: the records of this cycle (the producer wrote them in
         * it), released unless stalled */
        if (cursor >= 0 && !atomic_load(&stalled)) {
            zynring *r = &ring->header;
            zynring_resume(r, cursor);
            const uint32_t end = zynring_written(r);
            uint32_t at = zynring_read_index(r, cursor);
            for (; at != end; at++) {
                const int n = atomic_load(&recordCount);
                if (n < MAX_KEPT) {
                    records[n].cycle = k;
                    records[n].r = *(const zynring_midi *)zynring_at(r, at);
                    atomic_store(&recordCount, n + 1);
                }
            }
            zynring_release(r, cursor, end);
        }
    }
    return NULL;
}

static void input(uint8_t b0, uint8_t b1, uint8_t b2)
{
    while (atomic_load(&inputPending)) {
        usleep(1000);
    }
    inputBytes[0] = b0;
    inputBytes[1] = b1;
    inputBytes[2] = b2;
    inputSize = 3;
    atomic_store(&inputPending, 1);
    while (atomic_load(&inputPending)) {
        usleep(1000);
    }
}

static char *stats(void)
{
    char *json = NULL;
    anton_stats(rt, &json);
    return json;
}

static long long statOf(const char *json, const char *section, const char *key)
{
    const char *at = section ? strstr(json, section) : json;
    if (!at) {
        return -1;
    }
    char pattern[64];
    snprintf(pattern, sizeof pattern, "\"%s\":", key);
    const char *p = strstr(at, pattern);
    return p ? atoll(p + strlen(pattern)) : -1;
}

static int isOn(const uint8_t *b, int size)
{
    return size == 3 && (b[0] & 0xF0) == 0x90 && b[2] > 0;
}

static int isOff(const uint8_t *b, int size)
{
    return size == 3 && ((b[0] & 0xF0) == 0x80 || ((b[0] & 0xF0) == 0x90 && b[2] == 0));
}

/* one note through Echo: on, pressure 50 ms on, off 200 ms on; the echoes
 * after it */
static void playNote(void)
{
    input(0x90, 60, 100);
    usleep(50000);
    input(0xA0, 60, 64);
    usleep(150000);
    input(0x80, 60, 0);
    usleep(700000);
}

static int portMap(const char *encoding)
{
    char json[256];
    if (encoding) {
        snprintf(json, sizeof json,
                 "{\"outputs\": {\"usbdev1\": {\"to\": \"chain\", \"encoding\": \"%s\"}}}",
                 encoding);
    } else {
        snprintf(json, sizeof json, "{\"outputs\": {\"usbdev1\": {\"to\": \"chain\"}}}");
    }
    return anton_source_ports(rt, 0, json, 2000);
}

int main(int argc, char **argv)
{
    const char *preset = "presets/MPE/Echo.eproj";
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--preset") == 0) {
            preset = argv[i + 1];
        }
    }
    char dir[] = "/tmp/note_ring_test.XXXXXX";
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    anton_options options;
    anton_options_init(&options);
    options.dir = dir;
    options.transport = ANTON_TRANSPORT_INTERNAL;
    rt = anton_create(&options);
    if (!rt) {
        fprintf(stderr, "anton_create failed\n");
        return 1;
    }
    check(anton_api_version() >= 22, "API 22 or later");
    if (anton_source_load(rt, 0, preset, NULL, NULL, ANTON_PORT_PORT1, 30000) != ANTON_OK) {
        char text[256];
        anton_last_error(rt, text, sizeof text);
        fprintf(stderr, "anton_source_load %s: %s\n", preset, text);
        anton_destroy(rt);
        return 1;
    }
    /* two echoes 100 ms apart, feedback 70% */
    check(anton_set_value(rt, 0, 1, "value", 100, 2000) == ANTON_OK
              && anton_set_value(rt, 0, 2, "value", 2, 2000) == ANTON_OK,
          "Echo: Time 100 ms, Repeats 2");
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
    check(portMap(NULL) == ANTON_OK, "the port map: usbdev1 to the chain, the default encoding");

    /* a ring that is not one: refused */
    ring = calloc(1, sizeof(Ring));
    zynring_init(&ring->header, CAPACITY, sizeof(zynring_midi));
    ring->header.magic = 0;
    check(anton_source_note_rings(rt, 0, ring, NULL) == ANTON_EINVAL,
          "a ring without zynring's magic refused (ANTON_EINVAL)");
    zynring_init(&ring->header, CAPACITY, 16);
    check(anton_source_note_rings(rt, 0, ring, NULL) == ANTON_EINVAL,
          "a ring of 16-byte records refused");
    check(anton_source_note_rings(rt, 72, NULL, NULL) == ANTON_EINVAL, "slot 72 refused");

    zynring_init(&ring->header, CAPACITY, sizeof(zynring_midi));
    cursor = zynring_claim(&ring->header);
    check(cursor >= 0, "the fake reader claims a cursor");
    check(anton_source_note_rings(rt, 0, ring, NULL) == ANTON_OK, "the note ring attached");

    pthread_t p;
    pthread_create(&p, NULL, process, NULL);
    usleep(300000);

    /* --- one note through Echo, the default encoding (ids: a ring) --- */
    const int e0 = atomic_load(&eventCount), r0 = atomic_load(&recordCount);
    playNote();
    const int e1 = atomic_load(&eventCount), r1 = atomic_load(&recordCount);
    int ons = 0, offs = 0, pressures = 0;
    for (int i = e0; i < e1; i++) {
        ons += isOn(events[i].bytes, events[i].size);
        offs += isOff(events[i].bytes, events[i].size);
        pressures += events[i].size == 3 && events[i].bytes[0] == 0xA0 && events[i].bytes[1] == 60
                     && events[i].bytes[2] == 64;
    }
    printf("(out: %d note ons, %d offs, %d poly pressures; %d records)\n", ons, offs, pressures,
           r1 - r0);
    check(ons == 3 && offs == 3, "out: the note and two echoes, each with its off");
    check(pressures == 3, "out: the pressure as poly pressure onto the note and each echo (plain)");
    check(r1 - r0 == e1 - e0, "a ring record for every message on the chain's output");

    /* the records: the events' bytes, in order; their frames the cycle's
     * frame counter + the offset (one constant a cycle) */
    int same = r1 - r0 == e1 - e0, frames = 1;
    for (int i = 0; same && i < r1 - r0; i++) {
        const Record *rec = &records[r0 + i];
        const Event *ev = &events[e0 + i];
        if (ev->size == 3 && (ev->bytes[0] & 0xF0) == 0xA0) {
            /* (N3) a note's pressure: a UMP record, the port's poly
             * pressure its 7 bits */
            uint8_t note = 0;
            double v = -1;
            same = (rec->r.flags & ZYNRING_MIDI_UMP) && rec->r.size == 8
                   && zynring_ump_expr_decode(rec->r.data, &note, &v) == ZYNRING_EXPR_PRESSURE
                   && note == ev->bytes[1] && rec->r.src_key == ev->bytes[1]
                   && rec->r.src_chan == (ev->bytes[0] & 0x0F)
                   && fabs(v * 127.0 - ev->bytes[2]) <= 0.5 && rec->cycle == ev->cycle;
        } else {
            same = rec->r.size == ev->size && memcmp(rec->r.data, ev->bytes, ev->size) == 0
                   && rec->cycle == ev->cycle;
        }
        for (int j = i + 1; j < r1 - r0; j++) {
            if (records[r0 + j].cycle == rec->cycle) {
                frames = frames
                         && (records[r0 + j].r.frame - events[e0 + j].frame
                             == rec->r.frame - ev->frame);
            }
        }
    }
    check(same, "each record the message placed (its bytes, in order, in its cycle)");
    check(frames, "each record's frame the cycle's frame counter plus the message's offset");
    if (r1 - r0 >= 2) {
        const uint32_t step = records[r0 + 1].r.frame - records[r0].r.frame;
        const uint32_t evStep = (uint32_t)(events[e0 + 1].cycle - events[e0].cycle) * FRAMES
                                + events[e0 + 1].frame - events[e0].frame;
        check(step == evStep, "the frames count on across cycles (frames apart as the events are)");
    }

    /* ids, parents, flags */
    uint32_t onIds[8] = { 0 }, parents[8] = { 0 };
    uint8_t flags[8] = { 0 }, velocity[8] = { 0 };
    int n = 0, offOk = 1, offCount = 0, pressOk = 1, pressCount = 0, meta = 1;
    for (int i = r0; i < r1; i++) {
        const zynring_midi *m = &records[i].r;
        meta = meta && m->zmip == ZYNRING_MIDI_NO_ZMIP && m->zmop == ZYNRING_MIDI_NO_ZMOP
               && ((m->flags & ZYNRING_MIDI_UMP)
                   || (m->src_chan == (m->data[0] & 0x0F) && m->src_key == m->data[1]));
        if (isOn(m->data, m->size) && n < 8) {
            onIds[n] = m->id;
            parents[n] = m->parent;
            flags[n] = m->flags;
            velocity[n] = m->data[2];
            n++;
        } else if (isOff(m->data, m->size)) {
            int found = 0;
            for (int j = 0; j < n; j++) {
                found = found || onIds[j] == m->id;
            }
            offOk = offOk && found && m->id != 0;
            offCount++;
        } else if (m->flags & ZYNRING_MIDI_UMP) {
            /* (N3) after its note's on (found among the ons before it) */
            int found = 0;
            for (int j = 0; j < n; j++) {
                found = found || onIds[j] == m->id;
            }
            pressOk = pressOk && found
                      && zynring_ump_expr_decode(m->data, NULL, NULL) == ZYNRING_EXPR_PRESSURE;
            pressCount++;
        } else if ((m->data[0] & 0xF0) == 0xA0) {
            pressOk = 0; /* (no poly pressure records for a note's expression) */
        }
    }
    printf("(ids:");
    for (int j = 0; j < n; j++) {
        printf(" %08x<%08x/%02x v%d", onIds[j], parents[j], flags[j], velocity[j]);
    }
    printf(")\n");
    check(meta, "zmip and zmop none (0xFF), the source channel and key the message's");
    check(n == 3 && zynring_id_origin(onIds[0]) == ZYNRING_ID_ANTON
              && zynring_id_origin(onIds[1]) == ZYNRING_ID_ANTON
              && zynring_id_origin(onIds[2]) == ZYNRING_ID_ANTON && onIds[0] != onIds[1]
              && onIds[1] != onIds[2] && onIds[0] != onIds[2],
          "three note ons, each its own id of Anton's (origin 4)");
    check(n == 3 && parents[0] != 0 && zynring_id_origin(parents[0]) == ZYNRING_ID_ANTON
              && (parents[0] & 0x08000000u) && flags[0] == 0,
          "the note at once made from the input note (a stand-in of the input stage), "
          "during its life (no flag)");
    check(n == 3 && parents[1] == parents[0] && parents[2] == parents[0]
              && (flags[1] & ANTON_ZYNRING_MIDI_REPLAY) && (flags[2] & ANTON_ZYNRING_MIDI_REPLAY),
          "each echo made from the input note, from its start (REPLAY 0x20)");
    check(n == 3 && velocity[1] == 70 && velocity[2] == 49, "the echoes softer by the feedback");
    check(offOk && offCount == 3, "each note off carries its note's id");
    check(pressOk && pressCount == 3,
          "each pressure a UMP poly pressure record of its note's id, after its note on (N3)");

    char *json = stats();
    check(json && statOf(json, "\"noteIds\"", "notesOut") >= 3
              && statOf(json, "\"noteIds\"", "parents") >= 3
              && statOf(json, "\"noteIds\"", "expressionSent") >= 3,
          "anton_stats noteIds: notesOut, parents, expressionSent");
    check(json && statOf(json, "\"ring\":{", "records") >= r1 - r0
              && statOf(json, "\"expressionPlaced\"", "expressionPlaced") >= 3
              && statOf(json, "\"positionsKept\"", "idsIn") >= 1
              && strstr(json, "\"attached\":true"),
          "anton_stats the source's hostio: idsIn, the ring attached, its records");
    check(json && strstr(json, "\"usbdev1\":{\"to\":\"chain\",\"label\":null,\"encoding\":\"default\""),
          "anton_stats ports: usbdev1's encoding the default");
    anton_free(json);

    /* --- the encodings: plain and mpe write none, ids again --- */
    const char *encodings[3] = { "plain", "mpe", "ids" };
    for (int k = 0; k < 3; k++) {
        check(portMap(encodings[k]) == ANTON_OK, encodings[k]);
        const int ea = atomic_load(&eventCount), ra = atomic_load(&recordCount);
        playNote();
        const int eb = atomic_load(&eventCount), rb = atomic_load(&recordCount);
        char what[160];
        snprintf(what, sizeof what, "encoding %s: %d messages out, %d records", encodings[k],
                 eb - ea, rb - ra);
        /* (ids after mpe: the end of mpe's notes too, its centred bends,
         * not into the ring: the note's nine messages are) */
        check(eb - ea >= 9 && (k < 2 ? rb == ra : rb - ra == 9), what);
        json = stats();
        char expect[96];
        snprintf(expect, sizeof expect, "\"usbdev1\":{\"to\":\"chain\",\"label\":null,\"encoding\":\"%s\"",
                 encodings[k]);
        check(json && strstr(json, expect), "anton_stats ports says it");
        anton_free(json);
    }
    check(anton_source_ports(rt, 0, "{\"outputs\": {\"usbdev1\": {\"encoding\": \"midi2\"}}}", 2000)
              == ANTON_EINVAL,
          "an encoding not plain, mpe, ids or null refused");

    /* --- the watchdog: a stalled cursor evicted after 256 cycles --- */
    atomic_store(&stalled, 1);
    for (int i = 0; i < 4; i++) {
        playNote();
    }
    json = stats();
    const long long evicted = json ? statOf(json, "\"ring\":{", "evicted") : -1;
    anton_free(json);
    check(evicted >= 1, "a cursor that released nothing for 256 cycles evicted");
    check(zynring_resume(&ring->header, cursor) == 1, "its zynring_resume says records were lost");
    atomic_store(&stalled, 0);
    const int rc = atomic_load(&recordCount);
    playNote();
    check(atomic_load(&recordCount) > rc, "resumed, its records come again");

    /* --- detached: none from then on, the ring free --- */
    check(anton_source_note_rings(rt, 0, NULL, NULL) == ANTON_OK, "the ring detached");
    const int rd = atomic_load(&recordCount);
    const uint32_t written = zynring_written(&ring->header);
    playNote();
    check(atomic_load(&recordCount) == rd && zynring_written(&ring->header) == written,
          "no record after the detach");
    json = stats();
    check(json && strstr(json, "\"attached\":false"), "anton_stats: no ring attached");
    anton_free(json);

    atomic_store(&stopProcess, 1);
    pthread_join(p, NULL);
    zynring_unclaim(&ring->header, cursor);
    anton_hostio_close(io, 10000);
    anton_destroy(rt);
    free(ring);
    printf("%s (%d failures)\n", failures ? "FAILED" : "passed", failures);
    return failures ? 1 : 0;
}
