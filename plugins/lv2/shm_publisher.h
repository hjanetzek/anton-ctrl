/*
 * shm_publisher.h - anton.lv2's publisher thread (docs/lv2-shm-protocol.md
 * §7): one per process, the only reader of libanton's value and view rings
 * in it, writing each instance's shared memory files (shm_writer.h) and
 * executing their command rings.
 *
 *   - attach(rt, slot, link, log): the instance's files made (the shm_slot
 *     port's value set in link once they are), the instance in the thread's
 *     list; the first one starts the thread. From activate() or a state
 *     restore (the runtime exists), never from run().
 *   - detach(slot): the instance out of the list (under the mutex, so the
 *     thread is done with it), its widgets unwatched, its two files
 *     cleaned up and unlinked; the last one stops and joins the thread.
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
