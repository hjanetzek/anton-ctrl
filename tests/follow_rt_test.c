/*
 * follow_rt_test.c - parents followed and one note on per id (API 27,
 * docs/modulation.md "Parents followed", docs/note-ids-plan.md "As built:
 * one note on per id") through a host-I/O port (anton_hostio_cycle: the same
 * MidiCycle::cycle as a JACK client's process callback; no JACK here), the
 * output encoded MPE, the cycle under the allocation and lock counters
 * (tests/rt_inside.h, as tests/pernote_rt_test.c):
 *
 * - MPE Arp (presets/MPE/MPE_Arp.eproj: the engine's arp, 32 steps a
 *   second) over MPE notes in (an MCM, chords of three notes on member
 *   channels every 250 ms, each gliding and pressing all the time), for
 *   seconds, while other presets load into slot 1 over and over;
 * - the port map: midi1 and usbhost1 (the arp's notes go out on every
 *   interface of port 1) both into the chain: every arp note arrives twice,
 *   one note on per id kept;
 * - no allocation and no lock inside the cycle; the arp's notes each on
 *   their own member channel (no member with two notes at once: the copies
 *   dropped), their bends and pressure (the held notes' passed on),
 *   anton_stats "follow" and "dedupe" counting, nothing beyond the table;
 * - the release (docs/note-ids-plan.md "As built: children after their
 *   parent's end"): one held note gliding (+2 semitones) on a member
 *   channel, released after a hold that moves the release across the
 *   arp's step (36 holds, the release a step before, on or after an arp
 *   step made ahead): no arp note with its note on and off at one frame
 *   (zynthian's scenario 101), every arp note placed starting at the held
 *   note's pitch (its bend right after its note on), the children made
 *   ahead past the release dropped with their note offs and counted
 *   ("follow" "afterEnd", "afterEndOffs"), the firmware's steps of the
 *   ended note not made ("modulation" "afterParent").
 *
 *   build/follow_rt_test [--preset presets/MPE/MPE_Arp.eproj]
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
/* the note offs in: their frames (the process thread's) */
#define MAX_OFFS 256
static uint64_t offFrames[MAX_OFFS];
static atomic_int offCount = 0;

static anton_hostio *io;
static anton_runtime *rt;
static atomic_int stopProcess = 0;
static unsigned long cycles = 0, cycleErrors = 0;
static uint64_t framesRun = 0;
/* the cycles' own time (us): their sum and the longest */
static uint64_t cycleUsSum = 0, cycleUsMax = 0;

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
            in[n].size = (ins[k].bytes[0] & 0xF0) == 0xD0 ? 2 : 3;
            in[n].data = ins[k].bytes;
            if ((ins[k].bytes[0] & 0xF0) == 0x80 && atomic_load(&offCount) < MAX_OFFS) {
                offFrames[atomic_load(&offCount)] = framesRun + (uint64_t)n;
                atomic_fetch_add(&offCount, 1);
            }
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
        const uint64_t t0 = nowUs();
        inside = 1;
        const int result = anton_hostio_cycle(io, &args);
        inside = 0;
        const uint64_t took = nowUs() - t0;
        cycleUsSum += took;
        if (took > cycleUsMax) {
            cycleUsMax = took;
        }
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

/* chords of three notes on member channels every 250 ms, each held 400 ms,
 * gliding (a bend every 5 ms) and pressing */
static void play(int seconds)
{
    const uint64_t until = nowUs() + (uint64_t)seconds * 1000000;
    int round = 0;
    uint8_t heldKey[2][3], heldCh[2][3];
    int have[2] = { 0, 0 };
    uint64_t nextChord = nowUs();
    int t = 0;
    while (nowUs() < until) {
        if (nowUs() >= nextChord) {
            const int slot = round % 2;
            if (have[slot]) {
                for (int i = 0; i < 3; i++) {
                    noteIn((uint8_t)(0x80 | heldCh[slot][i]), heldKey[slot][i], 0);
                }
            }
            for (int i = 0; i < 3; i++) {
                heldCh[slot][i] = (uint8_t)(1 + (round * 3 + i) % 15);
                heldKey[slot][i] = (uint8_t)(48 + (round * 5 + i * 4) % 24);
                noteIn((uint8_t)(0x90 | heldCh[slot][i]), heldKey[slot][i], (uint8_t)(60 + 20 * i));
            }
            have[slot] = 1;
            round++;
            nextChord += 250000;
        }
        /* each held note's channel: a bend and pressure */
        for (int slot = 0; slot < 2; slot++) {
            for (int i = 0; have[slot] && i < 3; i++) {
                const int v = 8192 + (int)(1200.0 * ((t + i * 7) % 40 - 20) / 20.0);
                noteIn((uint8_t)(0xE0 | heldCh[slot][i]), (uint8_t)(v & 0x7F), (uint8_t)(v >> 7));
                noteIn((uint8_t)(0xD0 | heldCh[slot][i]), (uint8_t)((t * 3 + i * 20) % 128), 0);
            }
        }
        t++;
        usleep(5000);
    }
    for (int slot = 0; slot < 2; slot++) {
        for (int i = 0; have[slot] && i < 3; i++) {
            noteIn((uint8_t)(0x80 | heldCh[slot][i]), heldKey[slot][i], 0);
        }
    }
}

/* the release: one note held on member channel 2 (key 64), gliding to +2
 * semitones right after its note on, released after a hold that sweeps
 * across the arp's step (32 a second: 31.25 ms), rounds times */
static const int releaseBend = 8192 + 341; /* +2 semitones over 48 */
static void releases(int rounds)
{
    for (int i = 0; i < rounds; i++) {
        noteIn(0x91, 64, 100);
        noteIn(0xE1, (uint8_t)(releaseBend & 0x7F), (uint8_t)(releaseBend >> 7));
        /* 120 ms and a part of the step that grows by 0.9 ms a round */
        usleep((useconds_t)(120000 + (i * 900) % 31250));
        noteIn(0x81, 64, 0);
        usleep(90000);
    }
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
    char dir[] = "/tmp/follow_rt_test.XXXXXX";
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
    if (anton_source_load(rt, 0, preset, NULL, NULL, 0, 30000) != ANTON_OK) {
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
    check(anton_source_ports(rt, 0,
                             "{\"merge\": true, \"outputs\": {"
                             "\"midi1\": {\"to\": \"chain\", \"encoding\": \"mpe\", \"mpe\": {\"release\": 20}},"
                             " \"usbhost1\": {\"to\": \"chain\", \"encoding\": \"mpe\"}}}",
                             2000)
              == ANTON_OK,
          "the port map: midi1 and usbhost1 to the chain, encoded mpe");
    /* Rate 32 steps a second, Gate 50 % */
    anton_set_value(rt, 0, 1, "value", 32, 2000);
    anton_set_value(rt, 0, 2, "value", 50, 2000);

    pthread_t p, l;
    pthread_create(&p, NULL, process, NULL);
    usleep(300000);
    /* the MCM: the lower zone, 15 members */
    noteIn(0xB0, 101, 0);
    noteIn(0xB0, 100, 6);
    noteIn(0xB0, 6, 15);
    usleep(100000);
    const unsigned long allocBefore = atomic_load(&allocationsInside);
    const unsigned long locksBefore = atomic_load(&locksInside);
    pthread_create(&l, NULL, loads, NULL);
    play(5);
    usleep(500000);

    atomic_store(&stopLoads, 1);
    pthread_join(l, NULL);
    /* the first part's output and figures */
    usleep(100000);
    const int n = atomic_load(&outCount);
    char *json = NULL;
    anton_stats(rt, &json);
    /* the release */
    const int offsBefore = atomic_load(&offCount);
    releases(36);
    usleep(300000);
    const int n2 = atomic_load(&outCount);
    char *json2 = NULL;
    anton_stats(rt, &json2);
    atomic_store(&stopProcess, 1);
    pthread_join(p, NULL);

    char line[512];
    snprintf(line, sizeof line, "%lu cycles, %lu errors, %d presets loaded into slot 1 meanwhile",
             cycles, cycleErrors, atomic_load(&loadsDone));
    check(cycles > 1000 && cycleErrors == 0, line);
    printf("   the cycle: %.1f us on average, %llu us at most (a period: %d us)\n",
           cycles ? (double)cycleUsSum / cycles : 0.0, (unsigned long long)cycleUsMax,
           (int)(1e6 * FRAMES / RATE));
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

    /* the arp's notes on member channels, none with two at once; their
     * bends and pressure */
    int ons = 0, clash = 0, bends = 0, press = 0;
    int sounding[16] = { 0 };
    for (int i = 0; i < n; i++) {
        const uint8_t *b = outs[i].bytes;
        const int ch = b[0] & 15;
        if (outs[i].size != 3 && !(outs[i].size == 2 && (b[0] & 0xF0) == 0xD0)) {
            continue;
        }
        if ((b[0] & 0xF0) == 0x90 && b[2] > 0) {
            ons++;
            clash += sounding[ch];
            sounding[ch] = 1;
        } else if ((b[0] & 0xF0) == 0x80 || (b[0] & 0xF0) == 0x90) {
            sounding[ch] = 0;
        } else if ((b[0] & 0xF0) == 0xE0 && ch != 0 && sounding[ch]) {
            bends++;
        } else if ((b[0] & 0xF0) == 0xD0 && ch != 0 && sounding[ch]) {
            press++;
        }
    }
    snprintf(line, sizeof line,
             "%d arp notes on member channels (%d with a note there already), %d bends and %d "
             "pressure values while they sound",
             ons, clash, bends, press);
    check(ons > 100 && clash == 0 && bends > 500 && press > 500, line);

    const long long passed = json ? statOf(json, "\"follow\"", "passed") : -1;
    const long long children = json ? statOf(json, "\"follow\"", "children") : -1;
    const long long starts = json ? statOf(json, "\"follow\"", "starts") : -1;
    const long long overflow = json ? statOf(json, "\"follow\"", "overflow") : -1;
    const long long full = json ? statOf(json, "\"follow\"", "full") : -1;
    const long long dupOns = json ? statOf(json, "\"dedupe\"", "ons") : -1;
    const long long dupOffs = json ? statOf(json, "\"dedupe\"", "offs") : -1;
    const long long dropped = json ? statOf(json, "\"out\":{\"active\"", "dropped") : -1;
    snprintf(line, sizeof line,
             "follow: %lld children, %lld starting values, %lld passed on, %lld beyond the "
             "cycle's table, %lld refused; dedupe: %lld note ons and %lld offs dropped; %lld "
             "without room",
             children, starts, passed, overflow, full, dupOns, dupOffs, dropped);
    check(children > 100 && starts > 100 && passed > 500 && overflow == 0 && full == 0
              && dupOns >= ons - 2 && dupOffs >= ons - 2 && dropped == 0,
          line);

    /* the release: the arp notes after the first part, each channel's note
     * on and off (none at one frame), its bend right after its note on */
    {
        int relOns = 0, zero = 0, started = 0, wrongStart = 0, orphanOffs = 0;
        int64_t onFrame[16];
        for (int c = 0; c < 16; c++) {
            onFrame[c] = -1;
        }
        /* the last placed note on before each release, off the release's
         * end on the outputs (the input's frame + two periods: the firmware
         * path), in frames: [-64, 0), [0, 64), else */
        int lastBefore = 0, lastNear = 0;
        int offIndex = offsBefore;
        int64_t lastOn = -1;
        for (int i = n; i < n2; i++) {
            const uint8_t *b = outs[i].bytes;
            const int ch = b[0] & 15;
            if (outs[i].size != 3) {
                continue;
            }
            while (offIndex < atomic_load(&offCount)
                   && (int64_t)offFrames[offIndex] + 2 * FRAMES <= (int64_t)outs[i].frame
                   && lastOn >= 0) {
                const int64_t d = lastOn - ((int64_t)offFrames[offIndex] + 2 * FRAMES);
                lastBefore += (d >= -64 && d < 0) ? 1 : 0;
                lastNear += (d >= 0 && d < 64) ? 1 : 0;
                offIndex++;
                lastOn = -1;
            }
            if ((b[0] & 0xF0) == 0x90 && b[2] > 0) {
                relOns++;
                onFrame[ch] = (int64_t)outs[i].frame;
                lastOn = (int64_t)outs[i].frame;
                /* its starting bend: the last bend on its channel at its frame */
                int bend = -1;
                for (int j = i + 1; j < n2 && outs[j].frame == outs[i].frame; j++) {
                    if (outs[j].size == 3 && outs[j].bytes[0] == (0xE0 | ch)) {
                        bend = outs[j].bytes[1] | (outs[j].bytes[2] << 7);
                    }
                }
                if (bend >= 0 && abs(bend - releaseBend) <= 1) {
                    started++;
                } else {
                    wrongStart++;
                    printf("   an arp note at %llu on channel %d starting at bend %d\n",
                           (unsigned long long)outs[i].frame, ch + 1, bend);
                }
            } else if ((b[0] & 0xF0) == 0x80 || (b[0] & 0xF0) == 0x90) {
                if (onFrame[ch] < 0) {
                    orphanOffs++;
                } else if (onFrame[ch] == (int64_t)outs[i].frame) {
                    zero++;
                }
                onFrame[ch] = -1;
            }
        }
        snprintf(line, sizeof line,
                 "the release: %d arp notes over 36 holds, %d with their note on and off at "
                 "one frame, %d starting at the held note's +2 semitones (%d not), %d note offs "
                 "without a note on",
                 relOns, zero, started, wrongStart, orphanOffs);
        check(relOns > 36 * 3 && zero == 0 && wrongStart == 0 && orphanOffs == 0, line);
        printf("   the last arp note before a release's end: %d within 64 frames before it, "
               "%d within 64 frames after it (none: dropped)\n",
               lastBefore, lastNear);
        const long long after1 = json ? statOf(json, "\"follow\"", "afterEnd") : -1;
        const long long after2 = json2 ? statOf(json2, "\"follow\"", "afterEnd") : -1;
        const long long offs2 = json2 ? statOf(json2, "\"follow\"", "afterEndOffs") : -1;
        const long long offs1 = json ? statOf(json, "\"follow\"", "afterEndOffs") : -1;
        const long long gone2 = json2 ? statOf(json2, "\"modulation\"", "afterParent") : -1;
        snprintf(line, sizeof line,
                 "the release: %lld note ons made after their parent's end dropped (%lld note "
                 "offs with them); the firmware's steps of an ended note not made: %lld",
                 after2 - after1, offs2 - offs1, gone2);
        check(after2 - after1 > 0 && offs2 - offs1 == after2 - after1 && gone2 >= 0, line);
    }
    anton_free(json);
    anton_free(json2);

    anton_hostio_close(io, 10000);
    anton_destroy(rt);
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
