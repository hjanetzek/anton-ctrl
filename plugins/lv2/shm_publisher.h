/*
 * shm_publisher.h - anton.lv2's publisher thread and view worker
 * (docs/lv2-shm-protocol.md §7; protocol 1): one of each per
 * process. The publisher is the only reader of libanton's value and view
 * rings in it, writes each instance's VALUES, PAGES, PAGE_GENS, WIDGETS and
 * header and executes their command rings; the worker makes every
 * anton_page_view call and writes VIEW, DETAIL_VIEW and PAGE_VIEWS.
 *
 *   - attach(rt, slot, link, log): the instance's files made (the shm_slot
 *     port's value set in link once they are), the instance in the threads'
 *     lists; the first one starts the threads. From activate() or a state
 *     restore (the runtime exists), never from run().
 *   - detach(slot): the instance out of the lists (under their mutexes, the
 *     worker waited for until it left the slot), its widgets unwatched,
 *     its two files cleaned up and unlinked; the last one stops and joins
 *     the threads (the worker first).
 *     The runtime lives on.
 *   - sweep(): the stale files of processes that are gone (instantiate).
 *   - At exit every instance left has its files cleaned up and unlinked.
 *
 * The directory: $ANTON_SHM_DIR (tests), else /dev/shm.
 */
#pragma once

#include "anton.h"

#include <atomic>
#include <string>

namespace antonshm
{

/* what an LV2 instance shares with the thread */
struct Link {
    std::atomic<int> shmSlot{ -1 };      /* the shm_slot port: the slot once the files are ready */
    std::atomic<bool> loading{ false };  /* a preset or state load under way (status LOADING) */
    std::atomic<bool> loaded{ false };   /* a source in the slot (else NO_PRESET) */
    std::atomic<uint32_t> loads{ 0 };    /* loads and restores ended (a short one the
                                            thread's pass didn't see still counts) */
    std::atomic<uint32_t> lanesFed{ 0 }; /* run(): bit o, output o got samples (the
                                            publisher looks at the lanes then) */
};

/* a log line from the thread or the calls (level: 0 error, 1 warning,
 * 2 note); ctx the caller's */
typedef void (*LogFn)(void *ctx, int level, const char *message);

std::string shmDir(void);
/* the stale files swept (logged through log) */
void sweep(LogFn log, void *ctx);
/* 0, or -errno (logged) */
int attach(anton_runtime *rt, int slot, Link *link, LogFn log, void *ctx);
void detach(int slot);

} // namespace antonshm
