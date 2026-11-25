/*
 * PanelBackend.cpp - see PanelBackend.h.
 */
#include "PanelBackend.h"

#include "control.h"
#include "hostapi.h"
#include "panelmux.h"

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

void PanelBackend::configure(bool compact, bool rowMarker, bool rowButton)
{
    compactPanel = compact;
    markRow = rowMarker;
    lightRow = rowButton;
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
    int set = hostCurrentControlSet();
    next.set = set < 0 ? 0 : set;
    next.row = compactPanel ? panelMuxActiveRow() : next.set * 2;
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

/* the compact panel's knobs are its 6 encoders, on the pots of the active
 * row (panelmux.h); the normal panel's are the firmware's 12 pots */
void PanelBackend::knobPress(int knob)
{
    if (knob < 0 || knob > (compactPanel ? 5 : 11)) {
        return;
    }
    if (selected != knob) {
        selected = knob;
        emit selectedKnobChanged();
    }
    if (compactPanel) {
        panelMuxEncoderTouch(knob, true);
    } else {
        queue(HostInputEvent::PotTouch, knob, 1);
    }
}

void PanelBackend::knobRelease(int knob)
{
    if (knob < 0 || knob > (compactPanel ? 5 : 11)) {
        return;
    }
    if (compactPanel) {
        panelMuxEncoderTouch(knob, false);
    } else {
        queue(HostInputEvent::PotTouch, knob, 0);
    }
}

void PanelBackend::knobTurn(int knob, int counts, bool autoTouch)
{
    if (knob < 0 || knob > (compactPanel ? 5 : 11) || counts == 0) {
        return;
    }
    int pot = compactPanel ? panelMuxPot(knob) : knob;
    queue(HostInputEvent::Pot, pot, counts, autoTouch ? 1 : 0);
}

void PanelBackend::rowPress(int row, bool down)
{
    if (compactPanel) {
        panelMuxRowButton(row, down);
        poll();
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

/* the key map (README's key table; the SDL window's, which it replaced) */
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
    if (compactPanel && knob >= 6) {
        knob -= 6; /* Q-Y: the 6 encoders too */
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
            if (compactPanel) {
                panelMuxEncoderTouch(knob, down);
            } else {
                queue(HostInputEvent::PotTouch, knob, down ? 1 : 0);
            }
        }
        return true;
    }
    /* the compact panel: F1-F3 the upper row of a set, Shift the lower */
    if (compactPanel && key >= Qt::Key_F1 && key <= Qt::Key_F3) {
        if (!autoRepeat) {
            rowPress((key - Qt::Key_F1) * 2 + (fine ? 1 : 0), down);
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
               || key == Qt::Key_Right || key == Qt::Key_F12 || key == Qt::Key_P;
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
    /* P: Toggle Performance (the togglePerformance command, an emulator
     * convenience: the mk2 has a swipe and assignable buttons for it) */
    if (key == Qt::Key_P) {
        if (!autoRepeat) {
            queue(HostInputEvent::TogglePerformance, 0, 0);
        }
        return true;
    }
    return false;
}
