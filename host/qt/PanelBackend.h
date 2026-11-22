/*
 * PanelBackend.h - the panel around the screen in the Qt Quick front end
 * (docs/qt-frontend-plan.md §3, Q1): what QML shows of the knobs, buttons
 * and the touch (from hostPanelState(), as the SDL window reads it) and
 * the slots QML's input calls (into the host's input queue, as the SDL
 * window's). One instance, a QML singleton.
 */
#pragma once

#include <QObject>
#include <QVariantList>
#include <string.h>
#include <QtQml/qqmlregistration.h>

class QJSEngine;
class QQmlEngine;

class PanelBackend : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QVariantList knobAngles READ knobAngles NOTIFY panelChanged)
    Q_PROPERTY(int knobTouched READ knobTouched NOTIFY panelChanged)
    Q_PROPERTY(int buttons READ buttons NOTIFY panelChanged)
    Q_PROPERTY(bool touching READ touching NOTIFY panelChanged)
    Q_PROPERTY(int touchX READ touchX NOTIFY panelChanged)
    Q_PROPERTY(int touchY READ touchY NOTIFY panelChanged)
    Q_PROPERTY(int selectedKnob READ selectedKnob NOTIFY selectedKnobChanged)

public:
    /* the panel's geometry, logical pixels (as host/linux/window.cpp) */
    static constexpr int logicalWidth = 1304, logicalHeight = 870;

    static PanelBackend *instance(void);
    static PanelBackend *create(QQmlEngine *, QJSEngine *);

    QVariantList knobAngles(void) const;
    int knobTouched(void) const { return state.knobTouched; }
    int buttons(void) const { return state.buttons; }
    bool touching(void) const { return state.touching; }
    int touchX(void) const { return state.touchX; }
    int touchY(void) const { return state.touchY; }
    int selectedKnob(void) const { return selected; }

    /* GUI thread: the panel's state again (on a publish) */
    void poll(void);

    /* QML's input */
    Q_INVOKABLE void knobPress(int knob);
    Q_INVOKABLE void knobRelease(int knob);
    /* counts: 1/8192 of a turn */
    Q_INVOKABLE void knobTurn(int knob, int counts, bool autoTouch);
    /* wheel clicks over a knob (or the selected one: knob < 0) */
    Q_INVOKABLE void wheel(int knob, int clicks, bool fine);
    Q_INVOKABLE void buttonPress(int button, bool down);
    /* keys the root item did not take: true when taken here */
    Q_INVOKABLE bool key(int key, int modifiers, bool down, bool autoRepeat);
    Q_INVOKABLE int step(bool fine) const;

signals:
    void panelChanged(void);
    void selectedKnobChanged(void);
    /* F12: the window wants a PNG of itself */
    void screenshotRequested(void);

private:
    explicit PanelBackend(QObject *parent = nullptr);
    struct State {
        int angle[12] = {};
        int knobTouched = 0, buttons = 0;
        bool touching = false;
        int touchX = 0, touchY = 0;
        bool operator==(const State &other) const
        {
            return memcmp(angle, other.angle, sizeof angle) == 0
                   && knobTouched == other.knobTouched && buttons == other.buttons
                   && touching == other.touching && touchX == other.touchX
                   && touchY == other.touchY;
        }
    } state;
    int selected = 0;
};
