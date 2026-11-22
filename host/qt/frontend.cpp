/*
 * frontend.cpp - the Qt Quick front end, Q0 (docs/qt-frontend-plan.md):
 * Main.qml (compiled in, module Electra) with the ScreenItem, the event
 * loop on the main thread and the firmware on its own, as the SDL window
 * runs them. Selected with --ui qt; the SDL window stays the default.
 *
 * The control port's window commands (firmware thread) are handed to the
 * GUI thread and waited for, with a timeout: winput posts Qt mouse events
 * to the window as a user's would arrive, wscreenshot and wpixel read
 * QQuickWindow::grabWindow() - the window as shown, hi-res included.
 * Shaped for Q2, where they replace the SDL ones.
 */
#include "qtfrontend.h"

#include "ScreenItem.h"
#include "control.h"
#include "hostapi.h"

#include <QGuiApplication>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTimer>
#include <chrono>
#include <functional>
#include <future>
#include <stdio.h>
#include <thread>

static QPointer<QQuickWindow> window;
static std::atomic<bool> open{ false };

/* runs f on the GUI thread and waits for its answer (at most 2 s: a GUI
 * thread that is shutting down does not answer) */
static std::string onGuiThread(std::function<std::string(void)> f)
{
    if (!open || !window) {
        return "error: no window";
    }
    auto promise = std::make_shared<std::promise<std::string>>();
    std::future<std::string> answer = promise->get_future();
    QMetaObject::invokeMethod(
        qApp, [f, promise] { promise->set_value(f()); }, Qt::QueuedConnection);
    if (answer.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
        return "error: the window did not answer";
    }
    return answer.get();
}

bool qtFrontendRun(double scale, void (*firmware)(void))
{
    QQmlApplicationEngine engine;
    engine.setInitialProperties({ { "uiScale", scale } });
    engine.loadFromModule("Electra", "Main");
    if (engine.rootObjects().isEmpty()) {
        fprintf(stderr, "host: the Qt window did not load\n");
        return false;
    }
    window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    if (!window) {
        return false;
    }
    fprintf(stderr, "host: Qt Quick window (%s, scene graph %s)\n",
            qPrintable(QGuiApplication::platformName()),
            qPrintable(QQuickWindow::sceneGraphBackend().isEmpty()
                           ? QString("default")
                           : QQuickWindow::sceneGraphBackend()));
    open = true;

    /* quit from the control port (or a signal): the loop ends */
    QTimer quitPoll;
    QObject::connect(&quitPoll, &QTimer::timeout, [] {
        if (quitRequested) {
            QGuiApplication::quit();
        }
    });
    quitPoll.start(20);

    std::thread thread(firmware);
    QGuiApplication::exec();
    open = false;
    quitRequested = true;
    thread.join();
    return true;
}

bool qtWindowIsOpen(void)
{
    return open;
}

std::string qtWindowScreenshot(const char *file)
{
    std::string name = file;
    return onGuiThread([name]() -> std::string {
        QImage image = window->grabWindow();
        if (image.isNull()) {
            return "error: cannot grab the window";
        }
        return image.save(QString::fromStdString(name), "PNG") ? ""
                                                               : "error: cannot write " + name;
    });
}

std::string qtWindowPixel(int x, int y)
{
    return onGuiThread([x, y]() -> std::string {
        QImage image = window->grabWindow();
        /* window pixels; the grab is in device pixels */
        double ratio = image.devicePixelRatio();
        int px = (int)(x * ratio), py = (int)(y * ratio);
        if (px < 0 || py < 0 || px >= image.width() || py >= image.height()) {
            return "error: wpixel X Y inside the window";
        }
        char text[16];
        snprintf(text, sizeof text, "%06X", image.pixel(px, py) & 0xFFFFFF);
        return text;
    });
}

/* winput press|release|move X Y | click X Y [MS] | resize W H   (window pixels) */
std::string qtWindowInput(const char *arguments)
{
    char verb[16] = "";
    int x = 0, y = 0, ms = 0;
    int got = sscanf(arguments, "%15s %d %d %d", verb, &x, &y, &ms);
    std::string v = verb;
    if (v == "resize" && got >= 3 && x > 0 && y > 0) {
        /* the window's size in window pixels, as a user's drag would */
        return onGuiThread([x, y]() -> std::string {
            window->resize(x, y);
            return "";
        });
    }
    if (got < 3 || (v != "press" && v != "release" && v != "move" && v != "click")) {
        return "error: winput press|release|move X Y | click X Y [MS] | resize W H";
    }
    auto post = [](QEvent::Type type, int px, int py) {
        QPointF local(px, py);
        QPointF global = window->mapToGlobal(local);
        Qt::MouseButton button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
        Qt::MouseButtons buttons =
            type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
        auto *event = new QMouseEvent(type, local, local, global, button, buttons, Qt::NoModifier);
        QCoreApplication::postEvent(window, event);
    };
    if (v == "click") {
        /* pressed now, released MS later (default 100) by the GUI thread:
         * the firmware thread, which serves this command, keeps running */
        int hold = ms > 0 ? ms : 100;
        return onGuiThread([post, x, y, hold]() -> std::string {
            post(QEvent::MouseButtonPress, x, y);
            QTimer::singleShot(hold, qApp, [post, x, y] {
                if (window) {
                    post(QEvent::MouseButtonRelease, x, y);
                }
            });
            return "";
        });
    }
    QEvent::Type type = v == "press"     ? QEvent::MouseButtonPress
                        : v == "release" ? QEvent::MouseButtonRelease
                                         : QEvent::MouseMove;
    return onGuiThread([post, type, x, y]() -> std::string {
        post(type, x, y);
        return "";
    });
}

std::string qtWindowStats(void)
{
    return onGuiThread([]() -> std::string {
        ScreenItem *screen = ScreenItem::instance();
        return screen ? screen->takeStats().toStdString() : "error: no screen";
    });
}
