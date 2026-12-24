/*
 * pernote_rt_test.c - per-note modulation (API 26, docs/modulation.md
 * "Per-note modulation") through a host-I/O port (anton_hostio_cycle: the
 * same MidiCycle::cycle as a JACK client's process callback; no JACK here),
 * the output encoded MPE, the cycle under the allocation and lock counters
 * (tests/rt_inside.h, as tests/timing_rt_test.c and note_ring_in_test.c):
 *
 * - tests/fixtures/pernote: a per-note envelope (timbre), then a per-note
 *   LFO, on the notes in on Port 1 (the thru keeps their ids), then the
 *   envelope on the notes the preset sends (midi.at, stamped ahead): chords
 *   of three notes every 200 ms, overlapping, two of one key, for seconds,
 *   while other presets load into slot 1 over and over;
 * - no allocation and no lock inside the cycle; every note on a member
 *   channel with its voice's CC 74 after it (none before its note on, on its
 *   channel); the encoder's "unmatched" 0 (every value found its voice: its
 *   tail longer than the release), no message without room, the voices
 *   counted (anton_stats "modulation" "voices").
 *
 *   build/pernote_rt_test [--fixture tests/fixtures/pernote/pernote.epr]
 */
#define _GNU_SOURCE
#include "anton.h"
#include "anton_hostio.h"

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

static int failures = 0;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fflush(stdout);
    if (!ok) {
        failures++;
    }
}

static uint64_t nowUs(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

/* --- the process thread: a cycle every FRAMES frames, the notes in at
 * their cycles --- */

#define MAX_OUT 400000
static struct {
    uint64_t frame;
    uint8_t bytes[3];
    uint8_t size;
} outs[MAX_OUT];
static atomic_int outCount = 0;

/* what goes in: a ring of messages the main thread writes */
#define MAX_IN 1024
static struct {
    uint8_t bytes[3];
} ins[MAX_IN];
static atomic_int inWritten = 0, inRead = 0;

static anton_hostio *io;
static anton_runtime *rt;
static atomic_int stopProcess = 0;
static unsigned long cycles = 0, cycleErrors = 0;
static uint64_t framesRun = 0;

static void *process(void *arg)
{
    (void)arg;
    static anton_hostio_event out[1024];
    static uint8_t outBytes[16384];
    static anton_hostio_event in[64];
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
        int n = 0;
        while (n < 64 && atomic_load(&inRead) < atomic_load(&inWritten)) {
            const int k = atomic_load(&inRead) % MAX_IN;
            in[n].frame = (uint32_t)n;
            in[n].port = ANTON_PORT_PORT1;
            in[n].size = 3;
            in[n].data = ins[k].bytes;
            n++;
            atomic_fetch_add(&inRead, 1);
        }
        anton_hostio_cycle_args args;
        memset(&args, 0, sizeof args);
        args.struct_size = sizeof args;
        args.nframes = FRAMES;
        args.in = in;
        args.in_count = n;
        args.out = out;
        args.out_max = 1024;
        args.out_bytes = outBytes;
        args.out_bytes_size = sizeof outBytes;
        inside = 1;
        const int result = anton_hostio_cycle(io, &args);
        inside = 0;
        cycles++;
        if (result != ANTON_OK) {
            cycleErrors++;
        } else {
            for (int i = 0; i < args.out_count; i++) {
                const int c = atomic_load(&outCount);
                if (c >= MAX_OUT || out[i].size > 3) {
                    continue;
                }
                outs[c].frame = framesRun + out[i].frame;
                outs[c].size = (uint8_t)out[i].size;
                memcpy(outs[c].bytes, out[i].data, out[i].size);
                atomic_store(&outCount, c + 1);
            }
        }
        framesRun += FRAMES;
    }
    return NULL;
}

static void noteIn(uint8_t status, uint8_t key, uint8_t velocity)
{
    const int k = atomic_load(&inWritten) % MAX_IN;
    ins[k].bytes[0] = status;
    ins[k].bytes[1] = key;
    ins[k].bytes[2] = velocity;
    atomic_fetch_add(&inWritten, 1);
}

/* --- other presets loaded into slot 1 over and over --- */

static atomic_int stopLoads = 0;
static atomic_int loadsDone = 0;

static void *loads(void *arg)
{
    (void)arg;
    const char *presets[] = { "tests/fixtures/engine/source.epr",
                              "tests/fixtures/modulation/modtest.epr",
                              "tests/fixtures/patterns/pattest.epr" };
    int k = 0;
    while (!atomic_load(&stopLoads)) {
        if (access(presets[k % 3], R_OK) == 0
            && anton_source_load(rt, 1, presets[k % 3], NULL, NULL, 0, 60000) == ANTON_OK) {
            atomic_fetch_add(&loadsDone, 1);
        }
        k++;
        usleep(40000);
    }
    return NULL;
}

static void command(int value)
{
    anton_set_value(rt, 0, 1, "value", 0, 2000);
    usleep(40000);
    anton_set_value(rt, 0, 1, "value", value, 2000);
    usleep(60000);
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

/* chords of three notes every 200 ms (two of them one key), each held 300
 * ms: at most ten MPE voices busy (held, or in their 400 ms tail), so the
 * encoder steals none whose release still sends */
static void play(int seconds)
{
    const uint64_t until = nowUs() + (uint64_t)seconds * 1000000;
    int round = 0;
    uint8_t held[2][3];
    int have[2] = { 0, 0 };
    while (nowUs() < until) {
        const int slot = round % 2;
        if (have[slot]) {
            for (int i = 0; i < 3; i++) {
                noteIn(0x80, held[slot][i], 0);
            }
        }
        const uint8_t key = (uint8_t)(48 + (round * 5) % 24);
        held[slot][0] = key;
        held[slot][1] = key;
        held[slot][2] = (uint8_t)(key + 4);
        for (int i = 0; i < 3; i++) {
            noteIn(0x90, held[slot][i], (uint8_t)(60 + 20 * i));
        }
        have[slot] = 1;
        round++;
        usleep(150000);
        /* (the first's off half way: overlapping notes of one key) */
        usleep(50000);
    }
    for (int slot = 0; slot < 2; slot++) {
        for (int i = 0; have[slot] && i < 3; i++) {
            noteIn(0x80, held[slot][i], 0);
        }
    }
}

int main(int argc, char **argv)
{
    const char *fixture = "tests/fixtures/pernote/pernote.epr";
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--fixture") == 0) {
            fixture = argv[i + 1];
        }
    }
    lookUpLocks();
    char dir[] = "/tmp/pernote_rt_test.XXXXXX";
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
    if (anton_source_load(rt, 0, fixture, NULL, NULL, 0, 30000) != ANTON_OK) {
        char text[256];
        anton_last_error(rt, text, sizeof text);
        fprintf(stderr, "anton_source_load: %s\n", text);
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
    /* the thru (MIDI 1) to the chain, encoded MPE, a tail longer than the
     * release (0.3 s) */
    check(anton_source_ports(rt, 0,
                             "{\"outputs\": {\"midi1\": {\"to\": \"chain\", \"encoding\": \"mpe\","
                             " \"mpe\": {\"release\": 400}}}}",
                             2000)
              == ANTON_OK,
          "the port map: midi1 to the chain, encoded mpe");

    pthread_t p, l;
    pthread_create(&p, NULL, process, NULL);
    usleep(300000);
    const unsigned long allocBefore = atomic_load(&allocationsInside);
    const unsigned long locksBefore = atomic_load(&locksInside);
    pthread_create(&l, NULL, loads, NULL);

    /* the envelope on the notes in, the LFO, the envelope on the notes the
     * preset sends (stamped ahead), the envelope again */
    command(1);
    play(3);
    command(4);
    play(2);
    command(6);
    usleep(1200000);
    command(1);
    play(2);
    usleep(700000);

    atomic_store(&stopLoads, 1);
    pthread_join(l, NULL);
    atomic_store(&stopProcess, 1);
    pthread_join(p, NULL);

    char line[512];
    snprintf(line, sizeof line, "%lu cycles, %lu errors, %d presets loaded into slot 1 meanwhile",
             cycles, cycleErrors, atomic_load(&loadsDone));
    check(cycles > 1000 && cycleErrors == 0, line);
#if COUNT_INSIDE
    snprintf(line, sizeof line, "no allocation (%lu) and no lock (%lu) inside the cycle",
             atomic_load(&allocationsInside) - allocBefore, atomic_load(&locksInside) - locksBefore);
    check(atomic_load(&allocationsInside) == allocBefore && atomic_load(&locksInside) == locksBefore,
          line);
#else
    (void)allocBefore;
    (void)locksBefore;
    printf("skip the allocation and lock counts (a sanitizer's allocator, or not glibc)\n");
#endif

    /* every member channel's CC 74 after its note on there (a channel's
     * values between a note on and the next note on are that note's) */
    const int n = atomic_load(&outCount);
    int ons = 0, values = 0, before = 0;
    int sounding[16] = { 0 };
    for (int i = 0; i < n; i++) {
        const uint8_t *b = outs[i].bytes;
        const int ch = b[0] & 15;
        if (outs[i].size == 3 && (b[0] & 0xF0) == 0x90 && b[2] > 0) {
            ons++;
            sounding[ch] = 1;
        } else if (outs[i].size == 3 && (b[0] & 0xF0) == 0xB0 && b[1] == 74 && ch != 0) {
            values++;
            before += sounding[ch] ? 0 : 1;
        }
    }
    snprintf(line, sizeof line,
             "%d notes on member channels, %d CC 74 values of their voices, %d before their "
             "channel's first note",
             ons, values, before);
    check(ons > 60 && values > 1000 && before == 0, line);

    char *json = NULL;
    anton_stats(rt, &json);
    const long long unmatched = json ? statOf(json, "\"out\":{\"active\"", "unmatched") : -1;
    const long long dropped = json ? statOf(json, "\"out\":{\"active\"", "dropped") : -1;
    const long long started = json ? statOf(json, "\"voices\"", "started") : -1;
    const long long stolen = json ? statOf(json, "\"voices\"", "stolen") : -1;
    const long long freed = json ? statOf(json, "\"voices\"", "freed") : -1;
    const long long vunmatched = json ? statOf(json, "\"voices\"", "unmatched") : -1;
    const long long missed = json ? statOf(json, "\"modulation\"", "missed") : -1;
    anton_free(json);
    snprintf(line, sizeof line,
             "the encoder: %lld unmatched, %lld without room; the voices: %lld started, %lld "
             "stolen, %lld freed, %lld values to no note (%lld ticks missed)",
             unmatched, dropped, started, stolen, freed, vunmatched, missed);
    check(unmatched == 0 && dropped == 0 && started > 60 && freed > 0 && vunmatched == 0, line);

    anton_hostio_close(io, 10000);
    anton_destroy(rt);
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
