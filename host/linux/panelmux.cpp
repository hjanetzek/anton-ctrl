/*
 * panelmux.cpp - see panelmux.h.
 */
#include "panelmux.h"

#include "hostapi.h"

#include <atomic>
#include <chrono>
#include <mutex>

static std::atomic<bool> enabled{ false };
static std::mutex lock;
static int half = 0;          /* 0 upper (pots 1-6), 1 lower (pots 7-12) */
static int seenSet = -1;      /* the firmware's set at the last poll */
static int seenPage = -1;
static int expectedSet = -1;  /* a set change the host asked for */
static std::chrono::steady_clock::time_point expectedSince;
static int touchedPot[6] = { -1, -1, -1, -1, -1, -1 };

void panelMuxEnable(bool on)
{
    enabled = on;
}

bool panelMuxEnabled(void)
{
    return enabled;
}

static void queue(HostInputEvent::Type type, int a, int b)
{
    HostInputEvent e = {};
    e.type = type;
    e.a = a;
    e.b = b;
    hostInputQueue(e);
}

/* the set the firmware has, or the one the host asked for and the
 * firmware has not taken yet */
static int setNow(void)
{
    int current = hostCurrentControlSet();
    if (expectedSet >= 0) {
        return expectedSet;
    }
    return current < 0 ? 0 : current;
}

/* under the lock: true when the set changes (the left button is due) */
static bool select(int row)
{
    int set = row / 2;
    half = row % 2;
    if (set != setNow()) {
        expectedSet = set;
        expectedSince = std::chrono::steady_clock::now();
        return true;
    }
    return false;
}

void panelMuxRowButton(int row, bool down)
{
    if (row < 0 || row > 5) {
        return;
    }
    static bool buttonDown[3] = {};
    int set = row / 2;
    std::lock_guard<std::mutex> guard(lock);
    if (down) {
        if (select(row)) {
            buttonDown[set] = true;
            queue(HostInputEvent::Button, set, 1);
        }
    } else if (buttonDown[set]) {
        buttonDown[set] = false;
        queue(HostInputEvent::Button, set, 0);
    }
}

void panelMuxRowPress(int row, int holdMs)
{
    if (row < 0 || row > 5) {
        return;
    }
    std::lock_guard<std::mutex> guard(lock);
    if (select(row)) {
        hostInputButtonPress(row / 2, holdMs);
    }
}

int panelMuxPot(int encoder)
{
    if (encoder < 0 || encoder > 5) {
        return -1;
    }
    std::lock_guard<std::mutex> guard(lock);
    return half * 6 + encoder;
}

void panelMuxEncoderTouch(int encoder, bool touched)
{
    if (encoder < 0 || encoder > 5) {
        return;
    }
    std::lock_guard<std::mutex> guard(lock);
    if (touched) {
        if (touchedPot[encoder] >= 0) {
            return;
        }
        touchedPot[encoder] = half * 6 + encoder;
        queue(HostInputEvent::PotTouch, touchedPot[encoder], 1);
    } else if (touchedPot[encoder] >= 0) {
        queue(HostInputEvent::PotTouch, touchedPot[encoder], 0);
        touchedPot[encoder] = -1;
    }
}

int panelMuxActiveRow(void)
{
    std::lock_guard<std::mutex> guard(lock);
    return setNow() * 2 + half;
}

void panelMuxPoll(void)
{
    if (!enabled) {
        return;
    }
    int set = hostCurrentControlSet();
    int page = hostCurrentPage();
    if (set < 0) {
        return;
    }
    std::lock_guard<std::mutex> guard(lock);
    if (set != seenSet || page != seenPage) {
        bool ours = expectedSet >= 0 && set == expectedSet && page == seenPage;
        if (!ours && seenSet >= 0) {
            /* the firmware changed the set or the page itself */
            half = 0;
        }
        seenSet = set;
        seenPage = page;
    }
    /* taken, or refused (a page whose set is locked): after a second the
     * firmware's set is the one again */
    if (expectedSet >= 0
        && (set == expectedSet
            || std::chrono::steady_clock::now() - expectedSince > std::chrono::seconds(1))) {
        expectedSet = -1;
    }
}
