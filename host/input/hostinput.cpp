/*
 * hostinput.cpp - the panel's inputs on the host (PLAN.md 3.4), injected at
 * the narrowest seams below the firmware's own drivers:
 *
 * - Screen touch: an emulated FT5x16 behind the host i2c_t3 (Wire1). The
 *   firmware's lib/FT5x16 driver reads its registers and makes the Start,
 *   Move, End, Click, DoubleClick and LongHold events itself. A touch down
 *   and a touch up are separate reports, so the shortest touch still spans
 *   two of the firmware's 40 ms polls; while the finger is down every
 *   report is a Move at its current place, as the chip reports contact.
 * - Knobs: each has an angle in the decoder's phase counts (8192 a turn).
 *   ADC::analogSynchronizedRead returns the two gangs of the knob the
 *   multiplexer is set to (GPIOB_PDOR), placed on the diamond as POTS.md
 *   describes, so the firmware's Pot decoder, backlash and scaling run
 *   unchanged.
 * - Knob touch: BU21072::readSensors returns the touched mask; the chip's
 *   interrupt line (GPIOA bit 26) is high while a change is unread.
 * - Buttons: GPIOA bit 29, active low, for the button at the multiplexer's
 *   address (0 to 5).
 *
 * Events come in through a queue from any thread (the window) and are
 * applied on the firmware thread (hostInputPoll), so the firmware's state
 * is only touched there; the control port runs on the firmware thread and
 * calls the same functions.
 */
#include "ADC.h"
#include "BU21072.h"
#include "i2c_t3.h"
#include "Arduino.h"
#include "hostapi.h"

#include <atomic>
#include <string.h>
#include <deque>
#include <mutex>

/* --- the state, on the firmware thread --- */

static const int knobs = 12;
static const int buttonCount = 6;
static const int revolution = 8192;
static const int touchPin = 20; /* CTP_INT, src/Hardware/Touch.h */

/* the knobs start half way into a quadrant, clear of the diamond's corners */
static int32_t knobAngle[knobs] = { 1024, 1024, 1024, 1024, 1024, 1024,
                                    1024, 1024, 1024, 1024, 1024, 1024 };
static uint16_t knobTouchedExplicit = 0;
static uint32_t knobAutoTouchUntil[knobs];
static uint16_t knobTouchedReported = 0;
static bool knobTouchPending = false;
static uint8_t buttonsDown = 0;
static uint8_t buttonUpScheduled = 0;
static uint32_t buttonUpAt[6];

struct TouchFrame {
    uint8_t state; /* the FT5x16's: 0 down, 4 contact, 2 up */
    uint16_t x, y;
};
static std::deque<TouchFrame> touchFrames;
static bool fingerDown = false;
static uint16_t fingerX = 0, fingerY = 0;
static uint32_t touchUpAt = 0;
static bool touchUpScheduled = false;

/* published for the window (any thread) */
static std::atomic<int32_t> publishedAngle[knobs];
static std::atomic<uint16_t> publishedTouched{ 0 };
static std::atomic<uint8_t> publishedButtons{ 0 };
static std::atomic<int32_t> publishedFinger{ -1 }; /* x << 16 | y, -1: none */

static uint16_t knobTouchedNow(void)
{
    uint16_t mask = knobTouchedExplicit;
    uint32_t now = millis();
    for (int i = 0; i < knobs; i++) {
        if ((int32_t)(knobAutoTouchUntil[i] - now) > 0) {
            mask |= 1 << i;
        }
    }
    return mask;
}

static void publish(void)
{
    for (int i = 0; i < knobs; i++) {
        publishedAngle[i] = knobAngle[i];
    }
    publishedTouched = knobTouchedNow();
    publishedButtons = buttonsDown;
    publishedFinger = fingerDown ? (int32_t)((fingerX << 16) | fingerY) : -1;
}

/* --- the injection functions (firmware thread) --- */

void hostInputTouchDown(int x, int y)
{
    x = x < 0 ? 0 : (x > 1023 ? 1023 : x);
    y = y < 0 ? 0 : (y > 599 ? 599 : y);
    if (fingerDown) {
        touchFrames.push_back({ 2, fingerX, fingerY });
    }
    fingerDown = true;
    fingerX = x;
    fingerY = y;
    touchUpScheduled = false;
    touchFrames.push_back({ 0, (uint16_t)x, (uint16_t)y });
}

void hostInputTouchMove(int x, int y)
{
    if (!fingerDown) {
        return;
    }
    fingerX = x < 0 ? 0 : (x > 1023 ? 1023 : x);
    fingerY = y < 0 ? 0 : (y > 599 ? 599 : y);
}

void hostInputTouchUp(void)
{
    if (!fingerDown) {
        return;
    }
    fingerDown = false;
    touchUpScheduled = false;
    touchFrames.push_back({ 2, fingerX, fingerY });
}

void hostInputTouch(int x, int y, int holdMs)
{
    hostInputTouchDown(x, y);
    touchUpAt = millis() + (holdMs > 0 ? holdMs : 0);
    touchUpScheduled = true;
}

/* counts: phase counts, 8192 a turn; a turn touches the knob for a while,
 * as a hand does, unless autoTouch is false */
void hostInputPot(int pot, int counts, bool autoTouch)
{
    if (pot < 0 || pot >= knobs) {
        return;
    }
    knobAngle[pot] = ((knobAngle[pot] + counts) % revolution + revolution) % revolution;
    if (autoTouch) {
        knobAutoTouchUntil[pot] = millis() + 300;
    }
}

void hostInputPotTouch(int pot, bool touched)
{
    if (pot < 0 || pot >= knobs) {
        return;
    }
    if (touched) {
        knobTouchedExplicit |= 1 << pot;
    } else {
        knobTouchedExplicit &= ~(1 << pot);
        knobAutoTouchUntil[pot] = millis();
    }
}

void hostInputButtonPress(int button, int holdMs)
{
    if (button < 0 || button >= buttonCount) {
        return;
    }
    buttonsDown |= 1 << button;
    buttonUpAt[button] = millis() + holdMs;
    buttonUpScheduled |= 1 << button;
}

void hostInputButton(int button, bool down)
{
    if (button < 0 || button >= buttonCount) {
        return;
    }
    buttonUpScheduled &= ~(1 << button);
    if (down) {
        buttonsDown |= 1 << button;
    } else {
        buttonsDown &= ~(1 << button);
    }
}

/* --- the queue from other threads --- */

static std::mutex queueLock;
static std::deque<HostInputEvent> queue;

void hostInputQueue(const HostInputEvent &event)
{
    std::lock_guard<std::mutex> guard(queueLock);
    queue.push_back(event);
}

void hostInputPoll(void)
{
    std::deque<HostInputEvent> events;
    {
        std::lock_guard<std::mutex> guard(queueLock);
        events.swap(queue);
    }
    for (const HostInputEvent &e : events) {
        switch (e.type) {
            case HostInputEvent::TouchDown:
                hostInputTouchDown(e.a, e.b);
                break;
            case HostInputEvent::TouchMove:
                hostInputTouchMove(e.a, e.b);
                break;
            case HostInputEvent::TouchUp:
                hostInputTouchUp();
                break;
            case HostInputEvent::Pot:
                hostInputPot(e.a, e.b, e.c != 0);
                break;
            case HostInputEvent::PotTouch:
                hostInputPotTouch(e.a, e.b != 0);
                break;
            case HostInputEvent::Button:
                hostInputButton(e.a, e.b != 0);
                break;
            case HostInputEvent::TogglePerformance:
                hostTogglePerformance();
                break;
        }
    }

    if (touchUpScheduled && (int32_t)(millis() - touchUpAt) >= 0) {
        hostInputTouchUp();
    }
    for (int i = 0; i < buttonCount; i++) {
        if ((buttonUpScheduled & (1 << i)) && (int32_t)(millis() - buttonUpAt[i]) >= 0) {
            hostInputButton(i, false);
        }
    }

    /* the touch controller's interrupt: a report is waiting, or the finger
     * is down (the chip reports contact continuously) */
    if (!touchFrames.empty() || fingerDown) {
        hostRaisePinInterrupt(touchPin);
    }

    uint16_t touched = knobTouchedNow();
    if (touched != knobTouchedReported) {
        knobTouchPending = true;
    }
    publish();
}

HostPanelState hostPanelState(void)
{
    HostPanelState state;
    for (int i = 0; i < knobs; i++) {
        state.knobAngle[i] = publishedAngle[i];
    }
    state.knobTouched = publishedTouched;
    state.buttons = publishedButtons;
    int32_t finger = publishedFinger;
    state.touching = finger >= 0;
    state.touchX = finger >= 0 ? (finger >> 16) : 0;
    state.touchY = finger >= 0 ? (finger & 0xFFFF) : 0;
    return state;
}

/* --- port A: the buttons and the knob touch interrupt --- */

extern "C" uint32_t host_gpioa_pdir(void)
{
    uint32_t value = 0;
    uint8_t address = GPIOB_PDOR & 0x0F;
    bool pressed = address < buttonCount && (buttonsDown & (1 << address));
    if (!pressed) {
        value |= 0x20000000;
    }
    if (knobTouchPending) {
        value |= 0x04000000;
    }
    return value;
}

/* --- the FT5x16 on I2C --- */

i2c_t3 Wire1;

size_t i2c_t3::write(uint8_t data)
{
    /* the FT5x16 driver only writes DEVICE_MODE at begin(); nothing to do */
    registerPointerSet = true;
    return 1;
}

uint8_t i2c_t3::requestFrom(uint8_t address, size_t count)
{
    static const uint8_t coordRegStart[5] = { 0x03, 0x09, 0x0F, 0x15, 0x1B };
    length = count < sizeof(buffer) ? count : sizeof(buffer);
    position = 0;
    memset(buffer, 0xFF, sizeof(buffer));
    if (address != 0x38) {
        return (uint8_t)length;
    }
    buffer[0] = 0; /* DEVICE_MODE */
    buffer[1] = 0; /* gesture */
    TouchFrame frame;
    bool have = false;
    if (!touchFrames.empty()) {
        frame = touchFrames.front();
        touchFrames.pop_front();
        have = true;
    } else if (fingerDown) {
        frame = { 4, fingerX, fingerY };
        have = true;
    }
    buffer[2] = have ? 1 : 0; /* TD_STATUS: the number of points */
    if (have) {
        /* the panel is mounted rotated: the driver takes 1024 - x, 600 - y */
        uint16_t rawX = 1024 - frame.x, rawY = 600 - frame.y;
        uint8_t r = coordRegStart[0];
        buffer[r] = (uint8_t)((frame.state << 5) | ((rawX >> 8) & 0x0F));
        buffer[r + 1] = (uint8_t)rawX;
        buffer[r + 2] = (uint8_t)((0 << 4) | ((rawY >> 8) & 0x0F)); /* touch id 0 */
        buffer[r + 3] = (uint8_t)rawY;
        buffer[r + 4] = 0;
        buffer[r + 5] = 0;
    }
    return (uint8_t)length;
}

/* --- BU21072, the knob touch sensors --- */

BU21072::BU21072()
{
}

void BU21072::begin(void)
{
}

void BU21072::reset(void)
{
}

/* the calibration succeeds */
bool BU21072::init(void)
{
    return true;
}

void BU21072::clearAllInterrupts(void)
{
    knobTouchPending = false;
}

uint16_t BU21072::readSensors(void)
{
    knobTouchedReported = knobTouchedNow();
    return knobTouchedReported;
}

uint8_t BU21072::readAdc(uint8_t sensor)
{
    return 0;
}

void BU21072::writeRegister(uint8_t regAddress, uint8_t data)
{
}

uint8_t BU21072::readRegister(uint8_t regAddress)
{
    return 0;
}

void BU21072::LED(uint8_t led, bool on)
{
    if (on) {
        registerLED |= led;
    } else {
        registerLED &= ~led;
    }
}

/* --- the ADC: the knobs' gangs --- */

ADC::ADC() : adc0(&module0), adc1(&module1)
{
}

int ADC_Module::analogRead(uint8_t pin)
{
    return 1 << (resolution - 1);
}

int ADC::analogRead(uint8_t pin, int8_t adc_num)
{
    return module0.analogRead(pin);
}

/* The two gangs of a knob at a phase on the diamond (POTS.md): with a and b
 * from each gang's mid-point, |a| + |b| = amplitude, and the decoder's
 * Pot::phaseOf() turns them back into the phase. Mid-point and amplitude
 * are the decoder's seeds (2048 ± 1800 at 12 bits), so its learned
 * calibration is right from the first reading. */
static void gangsAt(int32_t phase, int32_t &gangA, int32_t &gangB)
{
    const int32_t quadrant = revolution / 4, mid = 2048, amplitude = 1800;
    int32_t q = phase / quadrant;
    int32_t part = (phase % quadrant) * amplitude / quadrant;
    int32_t a, b;
    switch (q) {
        case 0:
            b = part;
            a = amplitude - part;
            break;
        case 1:
            a = -part;
            b = amplitude - part;
            break;
        case 2:
            b = -part;
            a = -(amplitude - part);
            break;
        default:
            a = part;
            b = -(amplitude - part);
            break;
    }
    gangA = mid + a;
    gangB = mid + b;
}

ADC::Sync_result ADC::analogSynchronizedRead(uint8_t pin0, uint8_t pin1)
{
    Sync_result result;
    uint8_t address = GPIOB_PDOR & 0x0F;
    int32_t a = 2048, b = 2048 + 1800;
    if (address < knobs) {
        gangsAt(knobAngle[address], a, b);
    }
    /* scaled to the converter's resolution (the firmware sets 12 bits) */
    int shift = 12 - module0.getResolution();
    result.result_adc0 = shift >= 0 ? a >> shift : a << -shift;
    result.result_adc1 = shift >= 0 ? b >> shift : b << -shift;
    return result;
}
