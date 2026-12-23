/*
 * timing_rt_test.c - MidiCycle::cycle as the audio thread runs it, through a
 * host-I/O port (anton_hostio_cycle, include/anton_hostio.h: the same cycle
 * as a JACK client's process callback; no JACK here), and the MIDI it
 * places (docs/native-timing-plan.md T0, T1, T2, T5):
 *
 * - T0: no allocation and no lock inside the cycle: malloc, calloc,
 *   realloc, the aligned allocators, pthread_mutex_lock, the rwlocks,
 *   pthread_cond_wait and sem_wait are interposed by this executable and
 *   counted while the process thread is inside anton_hostio_cycle (glibc
 *   only, not under a sanitizer: skipped there, as lane_tryread_test does),
 *   idle and while other presets load into another slot; the library's
 *   real-time guard (anton_stats "rtGuard") aborts the test if Lua ran there;
 * - T1: midi.at's notes (tests/fixtures/timing: a note every 12.5 ms, each
 *   sent ahead with midi.at) at their times' frames: each onset on the
 *   12.5 ms grid within MAX_SPREAD_MS (idle; during the loads most of
 *   them), none placed after its cycle when idle (anton_stats "sources"[0]
 *   "hostio" "aheadLate"), every one there;
 * - T2: a modulation's square at 10 Hz on CC 74 (an edge every 50 ms) on
 *   its grid the same way, also across revisions (:set{} while it runs),
 *   and a saw on a 14-bit CC: each pair (CC 1, CC 33) at one frame;
 * - a note handed ahead and the preset ended before it played: its note off
 *   after it.
 *
 *   build/timing_rt_test [--fixture tests/fixtures/timing/timing.epr]
 *                        [--horizon US] [--load-dir DIR]
 *
 * --horizon: anton_options.midi_horizon_us (-1: the output timer, API 20's
 * behaviour: the figures only, for comparison; the grid checks are for the
 * timed output). The figures are printed: "grid ..." lines.
 */
#define _GNU_SOURCE
#include "anton.h"
#include "anton_hostio.h"

#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__) || !defined(__GLIBC__)
#define COUNT_INSIDE 0
#else
#define COUNT_INSIDE 1
#endif

#define RATE 48000
#define FRAMES 256
#define MAX_SPREAD_MS 0.1
#define STEP_US 12500.0
#define EDGE_US 50000.0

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

/* --- the counters: this thread's allocations and locks while inside --- */

static __thread int inside = 0;
static atomic_ulong allocationsInside = 0;
static atomic_ulong locksInside = 0;

#if COUNT_INSIDE
extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void *__libc_memalign(size_t, size_t);

void *malloc(size_t n)
{
    if (inside) {
        atomic_fetch_add(&allocationsInside, 1);
    }
    return __libc_malloc(n);
}

void *calloc(size_t n, size_t size)
{
    if (inside) {
        atomic_fetch_add(&allocationsInside, 1);
    }
    return __libc_calloc(n, size);
}

void *realloc(void *p, size_t n)
{
    if (inside) {
        atomic_fetch_add(&allocationsInside, 1);
    }
    return __libc_realloc(p, n);
}

void *memalign(size_t alignment, size_t n)
{
    if (inside) {
        atomic_fetch_add(&allocationsInside, 1);
    }
    return __libc_memalign(alignment, n);
}

void *aligned_alloc(size_t alignment, size_t n)
{
    return memalign(alignment, n);
}

int posix_memalign(void **out, size_t alignment, size_t n)
{
    void *p = memalign(alignment, n);
    if (!p) {
        return ENOMEM;
    }
    *out = p;
    return 0;
}

/* the lock calls: looked up before any thread starts (dlsym may lock) */
static int (*realMutexLock)(pthread_mutex_t *);
static int (*realRdLock)(pthread_rwlock_t *);
static int (*realWrLock)(pthread_rwlock_t *);
static int (*realCondWait)(pthread_cond_t *, pthread_mutex_t *);
static int (*realSemWait)(sem_t *);

static void lookUpLocks(void)
{
    realMutexLock = dlsym(RTLD_NEXT, "pthread_mutex_lock");
    realRdLock = dlsym(RTLD_NEXT, "pthread_rwlock_rdlock");
    realWrLock = dlsym(RTLD_NEXT, "pthread_rwlock_wrlock");
    realCondWait = dlsym(RTLD_NEXT, "pthread_cond_wait");
    realSemWait = dlsym(RTLD_NEXT, "sem_wait");
}

int pthread_mutex_lock(pthread_mutex_t *m)
{
    if (inside) {
        atomic_fetch_add(&locksInside, 1);
    }
    if (!realMutexLock) {
        lookUpLocks(); /* (a library's constructor, before main) */
    }
    return realMutexLock(m);
}

int pthread_rwlock_rdlock(pthread_rwlock_t *l)
{
    if (inside) {
        atomic_fetch_add(&locksInside, 1);
    }
    if (!realRdLock) {
        lookUpLocks(); /* (a library's constructor, before main) */
    }
    return realRdLock(l);
}

int pthread_rwlock_wrlock(pthread_rwlock_t *l)
{
    if (inside) {
        atomic_fetch_add(&locksInside, 1);
    }
    if (!realWrLock) {
        lookUpLocks(); /* (a library's constructor, before main) */
    }
    return realWrLock(l);
}

int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m)
{
    if (inside) {
        atomic_fetch_add(&locksInside, 1);
    }
    if (!realCondWait) {
        lookUpLocks(); /* (a library's constructor, before main) */
    }
    return realCondWait(c, m);
}

int sem_wait(sem_t *s)
{
    if (inside) {
        atomic_fetch_add(&locksInside, 1);
    }
    if (!realSemWait) {
        lookUpLocks(); /* (a library's constructor, before main) */
    }
    return realSemWait(s);
}
#else
static void lookUpLocks(void)
{
}
#endif

/* --- the process thread: a cycle every FRAMES frames --- */

#define MAX_EVENTS 200000
static struct {
    double timeUs; /* the frame's time on CLOCK_MONOTONIC */
    uint8_t bytes[3];
    uint8_t size;
} events[MAX_EVENTS];
static atomic_int eventCount = 0;
static anton_hostio *io;
static atomic_int stopProcess = 0;
static unsigned long cycles = 0, cycleErrors = 0, longestUs = 0;
/* the process thread's own lateness: woken more than a period after its
 * time (a starved machine; JACK would call it an xrun) */
static atomic_ulong lateWakes = 0;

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
        {
            const uint64_t due = (uint64_t)next.tv_sec * 1000000 + (uint64_t)next.tv_nsec / 1000;
            if (nowUs() > due + (uint64_t)periodNs / 1000) {
                atomic_fetch_add(&lateWakes, 1);
            }
        }
        anton_hostio_cycle_args args;
        memset(&args, 0, sizeof args);
        args.struct_size = sizeof args;
        args.nframes = FRAMES;
        args.out = out;
        args.out_max = 512;
        args.out_bytes = outBytes;
        args.out_bytes_size = sizeof outBytes;
        const uint64_t before = nowUs();
        inside = 1;
        const int result = anton_hostio_cycle(io, &args);
        inside = 0;
        const uint64_t after = nowUs();
        cycles++;
        if (after - before > longestUs) {
            longestUs = (unsigned long)(after - before);
        }
        if (result != ANTON_OK) {
            cycleErrors++;
            continue;
        }
        for (int i = 0; i < args.out_count; i++) {
            const int n = atomic_load(&eventCount);
            if (n >= MAX_EVENTS || out[i].size > 3) {
                continue;
            }
            events[n].timeUs = args.start_us + out[i].frame * args.us_per_frame;
            events[n].size = (uint8_t)out[i].size;
            memcpy(events[n].bytes, out[i].data, out[i].size);
            atomic_store(&eventCount, n + 1);
        }
    }
    return NULL;
}

/* --- other presets loaded into slot 1 over and over --- */

static anton_runtime *rt;
static const char *loadPresets[8];
static int loadPresetCount = 0;
static atomic_int stopLoads = 0;
static atomic_int loadsDone = 0;

static void *loads(void *arg)
{
    (void)arg;
    int k = 0;
    while (!atomic_load(&stopLoads)) {
        if (anton_source_load(rt, 1, loadPresets[k % loadPresetCount], NULL, NULL, 0, 60000)
            == ANTON_OK) {
            atomic_fetch_add(&loadsDone, 1);
        }
        k++;
        usleep(30000);
    }
    return NULL;
}

/* --- the analysis --- */

static void command(int value)
{
    anton_set_value(rt, 0, 6, "value", 0, 2000);
    usleep(20000);
    anton_set_value(rt, 0, 6, "value", value, 2000);
    usleep(20000);
}

static int waitLog(const char *text, int ms)
{
    static anton_log_line lines[256];
    const uint64_t until = nowUs() + (uint64_t)ms * 1000;
    while (nowUs() < until) {
        int overflow = 0;
        const int n = anton_read_log(rt, lines, 256, &overflow);
        for (int i = 0; i < n; i++) {
            if (strstr(lines[i].text, text)) {
                return 1;
            }
        }
        usleep(5000);
    }
    return 0;
}

static int cmpDouble(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/* the times in [from, to) of the events match() takes; how far each is from
 * a grid of step (us) through their median: the largest (ms), how many,
 * how many off by more than limit, the missing grid points */
typedef struct {
    int count, off, missing;
    double spread, p99;
} Grid;

static Grid gridOf(int from, int to, int (*match)(int i, void *state), void *state, double step,
                   double limitMs)
{
    static double times[MAX_EVENTS], residuals[MAX_EVENTS];
    Grid g = { 0, 0, 0, 0, 0 };
    int n = 0;
    for (int i = from; i < to; i++) {
        if (match(i, state)) {
            times[n++] = events[i].timeUs;
        }
    }
    g.count = n;
    if (n < 2) {
        return g;
    }
    /* the phase: the median of the times modulo the step */
    for (int i = 0; i < n; i++) {
        residuals[i] = fmod(times[i] - times[0], step);
        if (residuals[i] > step / 2) {
            residuals[i] -= step;
        }
    }
    qsort(residuals, n, sizeof(double), cmpDouble);
    const double phase = residuals[n / 2];
    long lastK = -1;
    for (int i = 0; i < n; i++) {
        const double x = times[i] - times[0] - phase;
        const long k = lround(x / step);
        const double r = fabs(x - k * step) / 1000.0;
        residuals[i] = r;
        if (r > g.spread) {
            g.spread = r;
        }
        if (r > limitMs) {
            g.off++;
        }
        if (lastK >= 0 && k > lastK + 1) {
            g.missing += (int)(k - lastK - 1);
        }
        lastK = k;
    }
    qsort(residuals, n, sizeof(double), cmpDouble);
    g.p99 = residuals[(n * 99) / 100 < n ? (n * 99) / 100 : n - 1];
    return g;
}

static int isGridNote(int i, void *state)
{
    (void)state;
    return events[i].size == 3 && events[i].bytes[0] == 0x90 && events[i].bytes[2] > 0;
}

/* a CC 74 whose value differs from the last one's (an edge of the square) */
static int isEdge(int i, void *state)
{
    int *last = state;
    if (events[i].size != 3 || events[i].bytes[0] != 0xB0 || events[i].bytes[1] != 74) {
        return 0;
    }
    const int value = events[i].bytes[2];
    const int edge = *last >= 0 && value != *last;
    *last = value;
    return edge;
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

static char *stats(void)
{
    char *json = NULL;
    anton_stats(rt, &json);
    return json;
}

/* the longest any load held the firmware thread (ms) */
static double loadBlockMs(void)
{
    char *json = stats();
    const char *p = json ? strstr(json, "\"longestLoadBlockMs\":") : NULL;
    const double ms = p ? atof(p + strlen("\"longestLoadBlockMs\":")) : 0;
    anton_free(json);
    return ms;
}

/* a loads phase's disturbance: the firmware thread held by a load longer
 * than the horizon and a period (2 periods + 2 ms: a message handed over
 * that late misses its cycle; a stall of half the square's cycle skips an
 * edge), or the process thread itself starved. Then the late and missing
 * ones are the machine's (a loaded CI runner): said, and only most of them
 * checked */
static int disturbed(unsigned long wakesBefore, const char *what)
{
    const double block = loadBlockMs();
    const unsigned long wakes = atomic_load(&lateWakes) - wakesBefore;
    const double limit = 2.0 * FRAMES * 1000.0 / RATE + 2.0;
    char *json = stats();
    const char *p = json ? strstr(json, "\"longestStallMs\":") : NULL;
    const double stall = p ? atof(p + strlen("\"longestStallMs\":")) : 0;
    const long long missed = json ? statOf(json, "\"modulation\"", "missed") : -1;
    const long long late = json ? statOf(json, "\"hostio\":{\"cycles\"", "aheadLate") : -1;
    anton_free(json);
    const int yes = block > limit || wakes > 0;
    printf("(%s: the longest load held the firmware thread %.1f ms (the horizon and a period: "
           "%.1f), the process thread woke a period late %lu times; the firmware's longest "
           "stall %.1f ms, %lld ticks missed, %lld placed late so far%s)\n",
           what, block, limit, wakes, stall, missed, late,
           yes ? ": late and missing ones are the machine's" : "");
    return yes;
}

static void printGrid(const char *what, Grid g)
{
    printf("grid %s: %d onsets, largest %.3f ms off the grid, p99 %.3f ms, %d over %.1f ms, "
           "%d missing\n",
           what, g.count, g.spread, g.p99, g.off, MAX_SPREAD_MS, g.missing);
}

int main(int argc, char **argv)
{
    const char *fixture = "tests/fixtures/timing/timing.epr";
    const char *loadDir = getenv("ANTON_DATA");
    int horizon = 0;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--fixture") == 0) {
            fixture = argv[i + 1];
        } else if (strcmp(argv[i], "--horizon") == 0) {
            horizon = atoi(argv[i + 1]);
        } else if (strcmp(argv[i], "--load-dir") == 0) {
            loadDir = argv[i + 1];
        }
    }
    lookUpLocks();
    const int timed = horizon >= 0;
    /* the presets loaded meanwhile: the tests' fixtures, and data/'s when
     * there (the larger loads) */
    static char paths[8][512];
    const char *own[] = { "tests/fixtures/engine/source.epr", "tests/fixtures/modulation/modtest.epr",
                          "tests/fixtures/patterns/pattest.epr" };
    for (int i = 0; i < 3; i++) {
        if (access(own[i], R_OK) == 0) {
            loadPresets[loadPresetCount++] = own[i];
        }
    }
    const char *large[] = { "CARTESIAN 1.0.eproj", "Euclidean 1.2.eproj" };
    for (int i = 0; i < 2 && loadDir; i++) {
        snprintf(paths[i], sizeof paths[i], "%s/%s", loadDir, large[i]);
        if (access(paths[i], R_OK) == 0) {
            loadPresets[loadPresetCount++] = paths[i];
        }
    }

    char dir[] = "/tmp/timing_rt_test.XXXXXX";
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    anton_options options;
    anton_options_init(&options);
    options.dir = dir;
    options.transport = ANTON_TRANSPORT_INTERNAL;
    options.midi_horizon_us = horizon;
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
    char *json = stats();
    check(json && strstr(json, "\"rtGuard\":"), "anton_stats says whether the real-time guard is built in");
    printf("(rtGuard %s, midi horizon option %d)\n",
           json && strstr(json, "\"rtGuard\":true") ? "on" : "off", horizon);
    anton_free(json);

    pthread_t p;
    pthread_create(&p, NULL, process, NULL);
    usleep(300000);
    const unsigned long allocBefore = atomic_load(&allocationsInside);
    const unsigned long locksBefore = atomic_load(&locksInside);

    /* T1 idle: midi.at's grid for 2 s */
    command(1);
    check(waitLog("TIM at on", 3000), "midi.at's grid started");
    usleep(300000);
    int from = atomic_load(&eventCount);
    usleep(2000000);
    int to = atomic_load(&eventCount);
    Grid idle = gridOf(from, to, isGridNote, NULL, STEP_US, MAX_SPREAD_MS);
    printGrid("midi.at idle", idle);
    json = stats();
    const long long lateIdle = statOf(json, "\"hostio\":{\"cycles\"", "aheadLate");
    const long long placedIdle = statOf(json, "\"hostio\":{\"cycles\"", "aheadPlaced");
    anton_free(json);
    if (timed) {
        char line[256];
        snprintf(line, sizeof line,
                 "midi.at idle: %d notes each within %.3f ms of the 12.5 ms grid (at most %.1f), "
                 "%d missing; %lld placed ahead, %lld after their cycle",
                 idle.count, idle.spread, MAX_SPREAD_MS, idle.missing, placedIdle, lateIdle);
        /* (late: half a frame or more after its cycle; the delay-locked
         * loop's corrections move a cycle's frames by a frame now and then,
         * so one in a hundred is allowed: the grid says the rest) */
        check(idle.count >= 140 && idle.spread <= MAX_SPREAD_MS && idle.missing == 0
                  && placedIdle >= idle.count && lateIdle * 100 <= placedIdle,
              line);
    }

    /* T1 during loads */
    pthread_t l;
    if (loadPresetCount) {
        pthread_create(&l, NULL, loads, NULL);
    }
    from = atomic_load(&eventCount);
    unsigned long wakesBefore = atomic_load(&lateWakes);
    usleep(3000000);
    to = atomic_load(&eventCount);
    Grid loaded = gridOf(from, to, isGridNote, NULL, STEP_US, MAX_SPREAD_MS);
    printGrid("midi.at during loads", loaded);
    const int rough = loadPresetCount && disturbed(wakesBefore, "midi.at during loads");
    if (timed && rough) {
        char line[256];
        snprintf(line, sizeof line,
                 "midi.at during %d loads on a disturbed machine: %d notes, %d off the grid, %d "
                 "missing (most on it)",
                 atomic_load(&loadsDone), loaded.count, loaded.off, loaded.missing);
        check(loaded.count >= 180 && loaded.off * 5 <= loaded.count, line);
    } else if (timed) {
        char line[256];
        snprintf(line, sizeof line,
                 "midi.at during %d loads: %d notes, %d over %.1f ms off the grid (p99 %.3f ms), "
                 "%d missing",
                 atomic_load(&loadsDone), loaded.count, loaded.off, MAX_SPREAD_MS, loaded.p99,
                 loaded.missing);
        /* (the firmware thread stalls longer than the horizon and a period
         * now and then under a loaded CI machine: a few late ones allowed) */
        check(loaded.count >= 200 && loaded.off * 20 <= loaded.count && loaded.missing == 0, line);
    }
    if (loadPresetCount) {
        atomic_store(&stopLoads, 1);
        pthread_join(l, NULL);
        anton_source_unload(rt, 1, 30000);
    }
    command(2);
    check(waitLog("TIM at off", 3000), "midi.at's grid stopped");

    /* T2: the square's edges, idle, then across revisions */
    command(3);
    check(waitLog("TIM mod on", 3000), "the modulations made");
    usleep(200000);
    from = atomic_load(&eventCount);
    usleep(2000000);
    to = atomic_load(&eventCount);
    int last = -1;
    Grid edges = gridOf(from, to, isEdge, &last, EDGE_US, MAX_SPREAD_MS);
    printGrid("CC square idle", edges);
    /* the 14-bit pairs: each CC 1 followed by its CC 33 at the same frame */
    int pairs = 0, split = 0;
    for (int i = from; i + 1 < to; i++) {
        if (events[i].size == 3 && events[i].bytes[0] == 0xB0 && events[i].bytes[1] == 1) {
            pairs++;
            if (!(events[i + 1].bytes[0] == 0xB0 && events[i + 1].bytes[1] == 33
                  && events[i + 1].timeUs == events[i].timeUs)) {
                split++;
            }
        }
    }
    if (timed) {
        char line[256];
        snprintf(line, sizeof line,
                 "CC 74 square at 10 Hz: %d edges each within %.3f ms of the 50 ms grid, %d "
                 "missing; the 14-bit CC 1: %d pairs, %d not at one frame",
                 edges.count, edges.spread, edges.missing, pairs, split);
        check(edges.count >= 35 && edges.spread <= MAX_SPREAD_MS && edges.missing == 0
                  && pairs >= 150 && split == 0,
              line);
    }
    /* T2 during loads */
    atomic_store(&stopLoads, 0);
    if (loadPresetCount) {
        pthread_create(&l, NULL, loads, NULL);
    }
    from = atomic_load(&eventCount);
    wakesBefore = atomic_load(&lateWakes);
    usleep(3000000);
    to = atomic_load(&eventCount);
    last = -1;
    Grid edgesLoaded = gridOf(from, to, isEdge, &last, EDGE_US, MAX_SPREAD_MS);
    printGrid("CC square during loads", edgesLoaded);
    const int roughCc = loadPresetCount && disturbed(wakesBefore, "the square during loads");
    if (timed && roughCc) {
        char line[256];
        snprintf(line, sizeof line,
                 "CC 74 square during loads on a disturbed machine: %d edges, %d off the grid, %d "
                 "missing (most on it)",
                 edgesLoaded.count, edgesLoaded.off, edgesLoaded.missing);
        check(edgesLoaded.count >= 40 && edgesLoaded.off * 5 <= edgesLoaded.count, line);
    } else if (timed) {
        char line[256];
        snprintf(line, sizeof line,
                 "CC 74 square during loads: %d edges, %d over %.1f ms off the grid (p99 %.3f "
                 "ms), %d missing",
                 edgesLoaded.count, edgesLoaded.off, MAX_SPREAD_MS, edgesLoaded.p99,
                 edgesLoaded.missing);
        check(edgesLoaded.count >= 50 && edgesLoaded.off * 20 <= edgesLoaded.count
                  && edgesLoaded.missing == 0,
              line);
    }
    if (loadPresetCount) {
        atomic_store(&stopLoads, 1);
        pthread_join(l, NULL);
        anton_source_unload(rt, 1, 30000);
    }
    json = stats();
    const long long droppedBefore = statOf(json, "\"hostio\":{\"cycles\"", "aheadDropped");
    const long long revisionsBefore = statOf(json, "\"modulation\"", "aheadRevisions");
    anton_free(json);
    from = atomic_load(&eventCount);
    for (int i = 0; i < 20; i++) {
        command(4); /* :set{depth = 1}: a revision, the same curve */
        usleep(30000);
    }
    to = atomic_load(&eventCount);
    last = -1;
    Grid revised = gridOf(from, to, isEdge, &last, EDGE_US, MAX_SPREAD_MS);
    printGrid("CC square across revisions", revised);
    json = stats();
    const long long droppedAfter = statOf(json, "\"hostio\":{\"cycles\"", "aheadDropped");
    const long long revisionsAfter = statOf(json, "\"modulation\"", "aheadRevisions");
    anton_free(json);
    if (timed) {
        char line[256];
        snprintf(line, sizeof line,
                 "across %lld revisions (%lld messages dropped by them): %d edges within %.3f "
                 "ms of the grid, %d missing",
                 revisionsAfter - revisionsBefore, droppedAfter - droppedBefore, revised.count,
                 revised.spread, revised.missing);
        check(revisionsAfter - revisionsBefore >= 20 && revised.count >= 20
                  && revised.spread <= MAX_SPREAD_MS && revised.missing == 0,
              line);
    }
    command(5);
    check(waitLog("TIM mod off", 3000), "the modulations stopped");

    /* a note handed ahead, the preset ended before it played: its off after it */
    usleep(100000);
    from = atomic_load(&eventCount);
    anton_set_value(rt, 0, 6, "value", 0, 2000);
    usleep(20000);
    anton_set_value(rt, 0, 6, "value", 6, 2000);
    anton_source_load(rt, 0, fixture, NULL, NULL, 0, 30000);
    usleep(300000);
    to = atomic_load(&eventCount);
    double onAt = -1, offAt = -1;
    for (int i = from; i < to; i++) {
        if (events[i].size == 3 && (events[i].bytes[0] & 0x0F) == 1 && events[i].bytes[1] == 50) {
            const int on = (events[i].bytes[0] & 0xF0) == 0x90 && events[i].bytes[2] > 0;
            if (on && onAt < 0) {
                onAt = events[i].timeUs;
            } else if (!on && offAt < 0 && onAt >= 0) {
                offAt = events[i].timeUs;
            }
        }
    }
    if (timed) {
        char line[256];
        snprintf(line, sizeof line,
                 "a note on ahead, its preset ended before it played: its off after it (on %s, "
                 "off %.3f ms later)",
                 onAt >= 0 ? "placed" : "missing", (offAt - onAt) / 1000.0);
        check(onAt >= 0 && offAt >= onAt, line);
    } else {
        /* the output timer: still held at the end, dropped (the mk2's) */
        check(onAt < 0, "a note held, its preset ended before it was due: dropped (the timer's)");
    }

    atomic_store(&stopProcess, 1);
    pthread_join(p, NULL);
    {
        char line[256];
        snprintf(line, sizeof line, "%lu cycles, %lu errors, the longest %lu us", cycles,
                 cycleErrors, longestUs);
        check(cycles > 1000 && cycleErrors == 0, line);
    }
#if COUNT_INSIDE
    {
        char line[256];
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
    anton_hostio_close(io, 10000);
    anton_destroy(rt);
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
