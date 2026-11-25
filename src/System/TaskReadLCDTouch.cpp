/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*
* This product includes software developed by the
* Electra One Project (http://electra.one/).
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.
*/

#include "TaskReadLCDTouch.h"
#include "Hardware.h"
#include "App.h"

/*
 * Read LCD capacitive touch
 */
void readLCDTouch(void)
{
    static Window *previousWindow = System::windowManager.getActiveWindow();
    static bool waitingForStart = false;

    if (Hardware::touch.readTouch() == 0) {
        return;
    }

    Window *originatingWindow = System::windowManager.getActiveWindow();

    // Detect a window change or window content change.
    // All events will be thrown away till next start
    // comes in.
    if ((originatingWindow != previousWindow)
        || !originatingWindow->areUiEventsValid()) {
        waitingForStart = true;
    }

    previousWindow = originatingWindow;

#ifdef DEBUG
    System::logger.write(
        ERROR,
        "received touch from active window: address=%x, window=%s",
        originatingWindow,
        originatingWindow->getName());
#endif

    while ((originatingWindow == System::windowManager.getActiveWindow())
           && Hardware::touch.eventsAvailable()) {
        TouchPoint touchPoint = Hardware::touch.readEvents();

        if (waitingForStart && touchPoint.event != TouchPoint::Start) {
            continue;
        }

        if (touchPoint.event != TouchPoint::None) {
            if (touchPoint.event == TouchPoint::Start) {
                waitingForStart = false;
                originatingWindow->setUiEventsValid();
                if (!Component::isInside(touchPoint.xStart,
                                         touchPoint.yStart,
                                         originatingWindow->getX(),
                                         originatingWindow->getY(),
                                         originatingWindow->getWidth(),
                                         originatingWindow->getHeight())) {
                    originatingWindow->onTouchOutside();
                    return;
                }
            }

            std::vector<TouchEvent> touchEvents =
                originatingWindow->processTouch(touchPoint);

            for (auto &touchEvent : touchEvents) {
                Component *eventComponent = nullptr;
                uint8_t id = touchEvent.getId();

                if (originatingWindow->getActiveComponent(id)) {
                    eventComponent = originatingWindow->getActiveComponent(id);
                    touchEvent.setEventCompoment(eventComponent);
                } else {
                    eventComponent = touchEvent.getEventComponent();
                    originatingWindow->setActiveComponent(eventComponent, id);
                }

                triggerComponentCallbacks(
                    originatingWindow, eventComponent, touchEvent);
                if (originatingWindow != System::windowManager.getActiveWindow()
                    || !originatingWindow->areUiEventsValid()) {
                    break;
                }
                if (touchEvent.getEvent() == TouchPoint::End) {
                    originatingWindow->resetActiveComponent(id);
                    detectSwipe(touchPoint);
                }
            }
        }
    }
}

/*
 * A vertical swipe (UG p30: the status bar's dots mark the left, centre and
 * right zones): at least 120 px up or down, at most half as far sideways,
 * within 800 ms, never a long hold. A tap, a long press and a fader's
 * sideways drag are not swipes; the touch's own events went out first.
 */
void detectSwipe(const TouchPoint &touchPoint)
{
    constexpr int16_t minTravel = 120;
    constexpr uint32_t maxDuration = 800;

    const int16_t dx = (int16_t)touchPoint.x - (int16_t)touchPoint.xStart;
    const int16_t dy = (int16_t)touchPoint.y - (int16_t)touchPoint.yStart;
    const int16_t travel = (dy < 0) ? -dy : dy;
    const int16_t sideways = (dx < 0) ? -dx : dx;

    if (touchPoint.longHold || (travel < minTravel) || (sideways * 2 > travel)
        || ((millis() - touchPoint.tsStart) > maxDuration)) {
        return;
    }
    const uint8_t zone = (touchPoint.xStart < 341) ? 0 : ((touchPoint.xStart < 683) ? 1 : 2);
    System::logger.write(LOG_INFO,
                         "touch: swipe %s, zone %d (%d,%d -> %d,%d)",
                         (dy > 0) ? "down" : "up",
                         zone,
                         touchPoint.xStart,
                         touchPoint.yStart,
                         touchPoint.x,
                         touchPoint.y);
    App::get()->handleSwipe(dy > 0, zone);
}

void triggerComponentCallbacks(Window *window,
                               Component *component,
                               const TouchEvent &touchEvent)
{
    TouchPoint::Event state = touchEvent.getEvent();

    for (Component *c = component; c; c = c->getParentComponent()) {
        /* A callback that deletes components without closing the window or
         * replacing its content (which the checks below catch) may have
         * deleted c or a parent: the walk ends there rather than read them. */
        const uint32_t destroyedBefore = Component::getDestroyedCount();

        if (c->overrideTouch(touchEvent)) {
            break;
        }
        if (state == TouchPoint::Start) {
            c->onTouchDown(touchEvent);
        } else if (state == TouchPoint::Move) {
            c->onTouchMove(touchEvent);
        } else if (state == TouchPoint::End) {
            c->onTouchUp(touchEvent);
        } else if (state == TouchPoint::LongHold) {
            c->onTouchLongHold(touchEvent);
        } else if (state == TouchPoint::Click) {
            c->onTouchClick(touchEvent);
        } else if (state == TouchPoint::DoubleClick) {
            c->onTouchDoubleClick(touchEvent);
        }

        if (window != System::windowManager.getActiveWindow()
            || !window->areUiEventsValid()
            || (Component::getDestroyedCount() != destroyedBefore)) {
            break;
        }
    }
}
