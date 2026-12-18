/*
 * lane_tryread_test.c - anton_lane_reader_try_read (API next, include/anton.h
 * "Lane lookahead") from C, as a JACK process callback calls it:
 *
 * - a "process" thread (SCHED_OTHER here: no JACK) reads a reader of horizon
 *   8 ms every millisecond with try_read, while another thread changes that
 *   reader's rules and horizon in a loop (the contention): ANTON_EBUSY
 *   answers (none blocked: the longest call is measured), the rest reads, no
 *   error;
 * - no allocation inside try_read: malloc, calloc, realloc and the aligned
 *   allocators are interposed by this executable and counted while the
 *   process thread is inside the call (not under a sanitizer, which has its
 *   own allocator: there the count is skipped and TSan checks the races);
 * - what it read: lane by lane in order, each lane's lane_seq consecutive
 *   (markers counted) but where rules left records out, markers before
 *   their revision's samples, no sample further ahead than the horizon.
 *
 *   build/lane_tryread_test [--fixture tests/fixtures/modulation/lookahead.epr]
 */
#define _GNU_SOURCE
#include "anton.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* the counter wraps glibc's __libc_malloc and friends: not under a
 * sanitizer's allocator, and not on musl (Alpine), which has no such entry
 * points; the glibc builds (arch, the host) check it */
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__) || !defined(__GLIBC__)
#define COUNT_ALLOCATIONS 0
#else
#define COUNT_ALLOCATIONS 1
#endif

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

/* --- the allocation counter: this thread's allocations while inside --- */

static __thread int inside = 0;
static atomic_ulong allocationsInside = 0;

#if COUNT_ALLOCATIONS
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
#endif

/* --- the process thread --- */

#define ROOM 2048
#define MAX_LANES 64

static anton_lane_reader *reader;
static atomic_int stop = 0;
static atomic_int stopProcess = 0;
static struct {
    unsigned long calls, busy, reads, errors, samples, markers, aheadOfHorizon, seqGaps,
        markerAfter, longestUs;
    uint32_t lastRev[MAX_LANES + 1];
    uint64_t lastSeq[MAX_LANES + 1];
    int seen[MAX_LANES + 1];
} proc;

static void *process(void *arg)
{
    (void)arg;
    static anton_lane_slim buffer[ROOM];
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    while (!atomic_load(&stopProcess)) {
        next.tv_nsec += 1000000;
        if (next.tv_nsec >= 1000000000) {
            next.tv_nsec -= 1000000000;
            next.tv_sec++;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        int overflow = 0;
        const uint64_t before = nowUs();
        inside = 1;
        const int n = anton_lane_reader_try_read(reader, buffer, ROOM, &overflow);
        inside = 0;
        const uint64_t after = nowUs();
        proc.calls++;
        if (after - before > proc.longestUs) {
            proc.longestUs = (unsigned long)(after - before);
        }
        if (n == ANTON_EBUSY) {
            proc.busy++;
            continue;
        }
        if (n < 0) {
            proc.errors++;
            continue;
        }
        proc.reads++;
        /* the widest horizon set at any time is 8 ms (the churn's 2 ms and 8) */
        for (int i = 0; i < n; i++) {
            const anton_lane_slim *s = &buffer[i];
            const uint32_t lane = s->lane_id <= MAX_LANES ? s->lane_id : 0;
            if (s->flags & ANTON_LANE_MARKER) {
                proc.markers++;
            } else {
                proc.samples++;
                if (s->time_us > after + 8000 + 100) {
                    proc.aheadOfHorizon++;
                }
                if (s->rev > proc.lastRev[lane] && proc.seen[lane]) {
                    /* a revision's sample before its marker */
                    proc.markerAfter++;
                }
            }
            /* (a marker may follow a gap: the reader's held records it
             * revised were dropped, not lost) */
            if (proc.seen[lane] && s->lane_seq != proc.lastSeq[lane] + 1
                && !(s->flags & (ANTON_LANE_LOST | ANTON_LANE_MARKER))) {
                proc.seqGaps++;
            }
            if (s->rev > proc.lastRev[lane]) {
                proc.lastRev[lane] = s->rev;
            }
            proc.lastSeq[lane] = s->lane_seq;
            proc.seen[lane] = 1;
        }
    }
    return NULL;
}

/* --- the contention: the reader's rules and horizon changed in a loop --- */

static void *churn(void *arg)
{
    unsigned long *changes = arg;
    anton_lane_rule rules[64];
    memset(rules, 0, sizeof rules);
    for (int i = 0; i < 64; i++) {
        rules[i].slot = -1;
    }
    while (!atomic_load(&stop)) {
        /* every lane either way: the rules only cost time under the lock */
        anton_lane_reader_rules(reader, rules, 64);
        anton_lane_reader_rules(reader, NULL, 0);
        anton_lane_reader_horizon(reader, (*changes & 2) ? 2000 : 8000);
        (*changes)++;
        usleep(20); /* (a host's rate of changes is far lower; the reads must meet them) */
    }
    return NULL;
}

static void command(anton_runtime *rt, int value)
{
    anton_set_value(rt, 0, 6, "value", 0, 2000);
    usleep(40000);
    anton_set_value(rt, 0, 6, "value", value, 2000);
    usleep(40000);
}

int main(int argc, char **argv)
{
    const char *fixture = "tests/fixtures/modulation/lookahead.epr";
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--fixture") == 0) {
            fixture = argv[i + 1];
        }
    }
    char dir[] = "/tmp/lane_tryread_test.XXXXXX";
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    anton_options options;
    anton_options_init(&options);
    options.dir = dir;
    options.transport = ANTON_TRANSPORT_INTERNAL;
    anton_runtime *rt = anton_create(&options);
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
    reader = anton_lane_reader_open(rt);
    check(reader != NULL, "a reader opened");
    check(anton_lane_reader_horizon(reader, 8000) == ANTON_OK, "its horizon 8 ms");
    check(anton_lane_reader_try_read(NULL, NULL, 0, NULL) == ANTON_EINVAL,
          "try_read of no reader: ANTON_EINVAL");
    command(rt, 1); /* the six free generators */
    command(rt, 13); /* and eight sines */

    pthread_t p, c;
    unsigned long changes = 0;
    pthread_create(&p, NULL, process, NULL);
    usleep(300000);
    const unsigned long allocBefore = atomic_load(&allocationsInside);
    pthread_create(&c, NULL, churn, &changes);
    /* revisions meanwhile */
    for (int i = 0; i < 5; i++) {
        command(rt, 5); /* sine:set{} */
        usleep(150000);
    }
    usleep(500000);
    /* the process thread's cadence (1 kHz) meets the changes by chance
     * (rarely in a VM): then back to back from here, the changes still
     * running, until some meet them */
    atomic_store(&stopProcess, 1);
    pthread_join(p, NULL);
    {
        static anton_lane_slim buffer[ROOM];
        const uint64_t until = nowUs() + 3000000;
        unsigned long spins = 0, spinBusy = 0;
        while (spinBusy < 10 && nowUs() < until) {
            int overflow = 0;
            const int n = anton_lane_reader_try_read(reader, buffer, ROOM, &overflow);
            spins++;
            if (n == ANTON_EBUSY) {
                spinBusy++;
            } else if (n < 0) {
                proc.errors++;
            }
        }
        proc.busy += spinBusy;
        printf("(back to back: %lu calls, %lu ANTON_EBUSY)\n", spins, spinBusy);
    }
    atomic_store(&stop, 1);
    pthread_join(c, NULL);

    char line[512];
    snprintf(line, sizeof line,
             "%lu calls: %lu ANTON_EBUSY, %lu reads, %lu errors (%lu rules/horizon changes)",
             proc.calls, proc.busy, proc.reads, proc.errors, changes);
    check(proc.busy > 0 && proc.reads > 500 && proc.errors == 0, line);
    snprintf(line, sizeof line, "the longest try_read %lu us (none waited for the lock)",
             proc.longestUs);
    /* (a 2048-record read is some hundred us; a wait would be the churn's
     * whole 64-rule change and more) */
    check(proc.longestUs < 20000, line);
#if COUNT_ALLOCATIONS
    snprintf(line, sizeof line, "no allocation inside try_read (%lu)",
             atomic_load(&allocationsInside) - allocBefore);
    check(atomic_load(&allocationsInside) == allocBefore, line);
#else
    (void)allocBefore;
    printf("skip the allocation count (a sanitizer's allocator, or not glibc)\n");
#endif
    snprintf(line, sizeof line,
             "%lu samples, %lu markers; none beyond the horizon (%lu), every lane's lane_seq "
             "consecutive (%lu gaps), no revision's sample before its marker (%lu)",
             proc.samples, proc.markers, proc.aheadOfHorizon, proc.seqGaps, proc.markerAfter);
    check(proc.samples > 10000 && proc.markers >= 5 && proc.aheadOfHorizon == 0
              && proc.seqGaps == 0 && proc.markerAfter == 0,
          line);
    anton_lane_reader_close(reader);
    check(anton_lane_reader_try_read(reader, NULL, 0, NULL) == ANTON_EINVAL,
          "try_read of a closed reader: ANTON_EINVAL");
    anton_destroy(rt);
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
