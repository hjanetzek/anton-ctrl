/*
 * PanelBackend.cpp - see PanelBackend.h.
 */
#include "PanelBackend.h"

#include "control.h"
#include "hostapi.h"

#include <QQmlEngine>
#include <string.h>

static PanelBackend *theInstance = nullptr;

PanelBackend::PanelBackend(QObject *parent) : QObject(parent)
{
}

PanelBackend *PanelBackend::instance(void)
{
    if (!theInstance) {
        theInstance = new PanelBackend();
        QQmlEngine::setObjectOwnership(theInstance, QQmlEngine::CppOwnership);
    }
    return theInstance;
}

PanelBackend *PanelBackend::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

QVariantList PanelBackend::knobAngles(void) const
{
    QVariantList angles;
    for (int k = 0; k < 12; k++) {
        /* degrees, clockwise from twelve */
        angles.append(state.angle[k] * 360.0 / 8192.0);
    }
    return angles;
}

void PanelBackend::poll(void)
{
    HostPanelState now = hostPanelState();
    State next;
    for (int k = 0; k < 12; k++) {
        next.angle[k] = now.knobAngle[k];
    }
    next.knobTouched = now.knobTouched;
    next.buttons = now.buttons;
    next.touching = now.touching;
    next.touchX = now.touchX;
    next.touchY = now.touchY;
    if (!(next == state)) {
        state = next;
        emit panelChanged();
    }
}

static void queue(HostInputEvent::Type type, int a, int b = 0, int c = 0)
{
    HostInputEvent e = {};
    e.type = type;
    e.a = a;
    e.b = b;
    e.c = c;
    hostInputQueue(e);
}

int PanelBackend::step(bool fine) const
{
    return fine ? hostKnobFineStep : hostKnobStep;
}

void PanelBackend::knobPress(int knob)
{
    if (knob < 0 || knob > 11) {
        return;
    }
    if (selected != knob) {
        selected = knob;
        emit selectedKnobChanged();
    }
    queue(HostInputEvent::PotTouch, knob, 1);
}

void PanelBackend::knobRelease(int knob)
{
    if (knob >= 0 && knob <= 11) {
        queue(HostInputEvent::PotTouch, knob, 0);
    }
}

void PanelBackend::knobTurn(int knob, int counts, bool autoTouch)
{
    if (knob >= 0 && knob <= 11 && counts != 0) {
        queue(HostInputEvent::Pot, knob, counts, autoTouch ? 1 : 0);
    }
}

void PanelBackend::wheel(int knob, int clicks, bool fine)
{
    if (clicks != 0) {
        knobTurn(knob >= 0 ? knob : selected, clicks * step(fine), true);
    }
}

void PanelBackend::buttonPress(int button, bool down)
{
    if (button >= 0 && button <= 5) {
        queue(HostInputEvent::Button, button, down ? 1 : 0);
    }
}

/* the SDL window's key map (host/linux/window.cpp) */
bool PanelBackend::key(int key, int modifiers, bool down, bool autoRepeat)
{
    const bool fine = modifiers & Qt::ShiftModifier;
    if (down && key == Qt::Key_Q && (modifiers & Qt::ControlModifier)) {
        quitRequested = true;
        return true;
    }
    static const int knobKeys[12] = { Qt::Key_1, Qt::Key_2, Qt::Key_3, Qt::Key_4,
                                      Qt::Key_5, Qt::Key_6, Qt::Key_Q, Qt::Key_W,
                                      Qt::Key_E, Qt::Key_R, Qt::Key_T, Qt::Key_Y };
    int knob = -1;
    for (int i = 0; i < 12; i++) {
        if (knobKeys[i] == key) {
            knob = i;
        }
    }
    if (key == Qt::Key_Z) {
        knob = 11; /* German layout: Z where Y is */
    }
    /* Shift+1 arrives as "!": the knobs by their keys' places too */
    static const int shifted[6] = { Qt::Key_Exclam, Qt::Key_At, Qt::Key_NumberSign,
                                    Qt::Key_Dollar, Qt::Key_Percent, Qt::Key_AsciiCircum };
    for (int i = 0; i < 6; i++) {
        if (shifted[i] == key) {
            knob = i;
        }
    }
    if (knob >= 0) {
        if (!autoRepeat) {
            if (down) {
                if (selected != knob) {
                    selected = knob;
                    emit selectedKnobChanged();
                }
            }
            queue(HostInputEvent::PotTouch, knob, down ? 1 : 0);
        }
        return true;
    }
    if (key >= Qt::Key_F1 && key <= Qt::Key_F6) {
        if (!autoRepeat) {
            queue(HostInputEvent::Button, key - Qt::Key_F1, down ? 1 : 0);
        }
        return true;
    }
    if (!down) {
        return key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_Left
               || key == Qt::Key_Right || key == Qt::Key_F12;
    }
    if (key == Qt::Key_Up || key == Qt::Key_Right) {
        knobTurn(selected, step(fine), true);
        return true;
    }
    if (key == Qt::Key_Down || key == Qt::Key_Left) {
        knobTurn(selected, -step(fine), true);
        return true;
    }
    if (key == Qt::Key_F12) {
        emit screenshotRequested();
        return true;
    }
    return false;
}
