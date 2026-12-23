/*
 * rt_inside.h - counting a thread's allocations and locks while it is
 * "inside" (the audio thread's cycle): malloc, calloc, realloc, the aligned
 * allocators, pthread_mutex_lock, the rwlocks, pthread_cond_wait and
 * sem_wait interposed by the executable that includes it (glibc only, not
 * under a sanitizer: COUNT_INSIDE 0 there). One translation unit per
 * executable includes it: tests/timing_rt_test.c, tests/note_ring_in_test.c.
 * Call lookUpLocks() before any thread starts (dlsym may lock); set
 * `inside` around the cycle; allocationsInside and locksInside count.
 */
#pragma once

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stddef.h>

#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__) || !defined(__GLIBC__)
#define COUNT_INSIDE 0
#else
#define COUNT_INSIDE 1
#endif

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
