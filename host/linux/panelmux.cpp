/*
 * panelmux.cpp - see panelmux.h.
 */
#include "panelmux.h"

#include "hostapi.h"

#include <atomic>
#include <mutex>

static std::atomic<bool> enabled{ false };
static std::mutex lock;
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

/* the active row, 0-5 */
static int activeRow(void)
{
    int row = hostCurrentRow();
    return row >= 1 && row <= 6 ? row - 1 : 0;
}

void panelMuxRowButton(int row, bool down)
{
    if (row >= 0 && row <= 5 && down) {
        hostRequestRow(row + 1);
    }
}

void panelMuxRowPress(int row, int holdMs)
{
    (void)holdMs;
    panelMuxRowButton(row, true);
}

int panelMuxPot(int encoder)
{
    if (encoder < 0 || encoder > 5) {
        return -1;
    }
    return (activeRow() % 2) * 6 + encoder;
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
        touchedPot[encoder] = (activeRow() % 2) * 6 + encoder;
        queue(HostInputEvent::PotTouch, touchedPot[encoder], 1);
    } else if (touchedPot[encoder] >= 0) {
        queue(HostInputEvent::PotTouch, touchedPot[encoder], 0);
        touchedPot[encoder] = -1;
    }
}

int panelMuxActiveRow(void)
{
    return activeRow();
}
