/*
 * frontend.cpp - the Qt Quick front end (docs/qt-frontend-plan.md, Q0-Q1):
 * Main.qml (compiled in, module Anton) with the panel - ScreenItem, the
 * knobs and buttons (PanelBackend) - the event loop on the main thread and
 * the firmware on its own. The window of the host (the SDL window it
 * replaced is gone since Q3); --headless runs without it.
 *
 * The window wakes when there is something new to show: the firmware
 * thread's publish (60 times a second at most) and the hi-res renderer's
 * (hiresSetPublishCallback), each a queued call to the GUI thread, never
 * more than one waiting.
 *
 * The control port's window commands (firmware thread) are handed to the
 * GUI thread and waited for, with a timeout. Coordinates are the panel's
 * logical pixels (1304 x 870): winput posts Qt mouse,
 * wheel and key events to the window where that point is shown, at any
 * window size; wscreenshot and wpixel read QQuickWindow::grabWindow() -
 * the window as shown, hi-res included.
 */
#include "qtfrontend.h"

#include "PanelBackend.h"
#include "ScreenItem.h"
#include "control.h"
#include "hostapi.h"
#include "hostlocale.h"
#include "hosthires.h"

#include <QGuiApplication>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMetaObject>
#include <QMouseEvent>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScreen>
#include <QTimer>
#include <stdlib.h>
#include <QWheelEvent>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <stdio.h>
#include <thread>

static QPointer<QQuickWindow> window;
static QPointer<QQuickItem> panel;
static std::atomic<bool> open{ false };
static std::atomic<bool> wakePending{ false };
static int screenshots = 0;
static bool softwareChosen = false; /* preferSoftwareOnSoftwareGl() did */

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

/* GUI thread: what there is new to show */
static void refresh(void)
{
    wakePending = false;
    if (ScreenItem *screen = ScreenItem::instance()) {
        screen->poll();
    }
    PanelBackend::instance()->poll();
}

void qtFrontendWake(void)
{
    if (!open || wakePending.exchange(true)) {
        return;
    }
    QMetaObject::invokeMethod(qApp, refresh, Qt::QueuedConnection);
}

/*
 * Qt Quick on OpenGL picks whatever the driver offers, and without a GPU
 * that is Mesa's llvmpipe: a CPU rasteriser behind the GL API, far slower
 * than Qt's own software scene graph (docs/qt-frontend-plan.md, Q0 result:
 * 146% against 18% CPU at 3x). Asked once before the window exists, as the
 * backend cannot change afterwards; QT_QUICK_BACKEND and QSG_RHI_BACKEND
 * still decide when they are set.
 */
static void preferSoftwareOnSoftwareGl(void)
{
    if (qEnvironmentVariableIsSet("QT_QUICK_BACKEND") || qEnvironmentVariableIsSet("QSG_RHI_BACKEND")
        || QGuiApplication::platformName() == "offscreen") {
        return;
    }
    QOpenGLContext context;
    if (!context.create()) {
        return;
    }
    QOffscreenSurface surface;
    surface.setFormat(context.format());
    surface.create();
    if (!context.makeCurrent(&surface)) {
        return;
    }
    const char *renderer = (const char *)context.functions()->glGetString(GL_RENDERER);
    QString name = renderer ? QString::fromLatin1(renderer) : QString();
    context.doneCurrent();
    if (name.contains("llvmpipe", Qt::CaseInsensitive)
        || name.contains("softpipe", Qt::CaseInsensitive)
        || name.contains("Software Rasterizer", Qt::CaseInsensitive)
        || name.contains("swrast", Qt::CaseInsensitive)) {
        fprintf(stderr, "host: OpenGL is a software rasteriser (%s): Qt Quick's software "
                        "scene graph instead\n",
                qPrintable(name));
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
        softwareChosen = true;
    }
}

bool qtFrontendRun(const QtFrontendOptions &options, void (*firmware)(void))
{
    double scale = options.scale;
    PanelBackend::instance()->configure(options.compact, options.rowMarker, options.rowButton);
    const int logicalHeight =
        options.compact ? PanelBackend::compactHeight : PanelBackend::logicalHeight;
    preferSoftwareOnSoftwareGl();

    /* not larger than the desktop (a hi-res window asks for N times) */
    if (QScreen *screen = QGuiApplication::primaryScreen()) {
        QRect usable = screen->availableGeometry();
        if (usable.width() > 0 && usable.height() > 0
            && QGuiApplication::platformName() != "offscreen") {
            double fit = qMin((double)usable.width() / PanelBackend::logicalWidth,
                              (double)usable.height() / logicalHeight);
            if (scale > fit) {
                scale = fit;
            }
        }
    }

    QQmlApplicationEngine engine;
    engine.setInitialProperties({ { "uiScale", scale } });
    engine.loadFromModule("Anton", "Main");
    if (engine.rootObjects().isEmpty()) {
        fprintf(stderr, "host: the Qt window did not load\n");
        return false;
    }
    window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    if (!window) {
        return false;
    }
    panel = window->findChild<QQuickItem *>("panel");
    QObject::connect(PanelBackend::instance(), &PanelBackend::screenshotRequested, [] {
        /* in the working directory, or in ANTON_SCREENSHOT_DIR */
        char file[1024];
        const char *dir = getenv("ANTON_SCREENSHOT_DIR");
        snprintf(file, sizeof file, "%s%swindow-%d.png", dir ? dir : "", dir ? "/" : "",
                 ++screenshots);
        if (window && window->grabWindow().save(file, "PNG")) {
            /* stderr, and the firmware log (a script waits for it) */
            std::string line = std::string("window: ") + file;
            hostLogHost(line.c_str());
        }
    });
    fprintf(stderr,
            "host: Qt Quick window %dx%d (scale %.2f, %s, scene graph %s)\n"
            "window: mouse on the screen = touch; on a knob = knob touch, drag up/down or "
            "wheel = turn;\n"
            "  on a button = press. Keys 1-6, Q-Y = knobs 1-12 (held = touched), arrows = "
            "turn the\n"
            "  selected knob, Shift = fine steps; F1-F3 left buttons (top to bottom), F4-F6 "
            "right\n"
            "  buttons; F12 = window-N.png; Ctrl+Q = quit\n",
            window->width(), window->height(), scale,
            qPrintable(QGuiApplication::platformName()),
            (softwareChosen || QQuickWindow::sceneGraphBackend() == "software"
             || qgetenv("QT_QUICK_BACKEND") == "software" || QGuiApplication::platformName() == "offscreen")
                ? "software"
                : "hardware");
    open = true;
    hiresSetPublishCallback(qtFrontendWake);
    refresh();

    /* quit from the control port (or a signal): the loop ends */
    QTimer quitPoll;
    QObject::connect(&quitPoll, &QTimer::timeout, [] {
        if (quitRequested) {
            QGuiApplication::quit();
        }
    });
    quitPoll.start(20);

    std::thread thread = hostThread(firmware);
    QGuiApplication::exec();
    open = false;
    hiresSetPublishCallback(nullptr);
    quitRequested = true;
    thread.join();
    return true;
}

bool qtWindowIsOpen(void)
{
    return open;
}

/* GUI thread: a logical panel pixel's centre in window coordinates */
static QPointF toWindow(int x, int y)
{
    if (!panel) {
        return QPointF(x, y);
    }
    return panel->mapToScene(QPointF(x + 0.5, y + 0.5));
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
    if (x < 0 || y < 0 || x >= PanelBackend::logicalWidth || y >= PanelBackend::logicalHeight) {
        return "error: wpixel X Y (0-1303, 0-869, window mode)";
    }
    return onGuiThread([x, y]() -> std::string {
        QImage image = window->grabWindow();
        /* the grab is in device pixels (its own ratio is not always set:
         * the sizes say it) */
        double ratio = window->width() > 0 ? (double)image.width() / window->width() : 1.0;
        QPointF at = toWindow(x, y) * ratio;
        int px = (int)at.x(), py = (int)at.y();
        if (px < 0 || py < 0 || px >= image.width() || py >= image.height()) {
            return "error: that point is not in the window";
        }
        char text[16];
        snprintf(text, sizeof text, "%06X", image.pixel(px, py) & 0xFFFFFF);
        return text;
    });
}

/* GUI thread: a mouse event where logical x, y is shown */
static void postMouse(QEvent::Type type, int x, int y, Qt::KeyboardModifiers modifiers)
{
    if (!window) {
        return;
    }
    QPointF local = toWindow(x, y);
    QPointF global = window->mapToGlobal(local);
    Qt::MouseButton button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    Qt::MouseButtons buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    QCoreApplication::postEvent(
        window, new QMouseEvent(type, local, local, global, button, buttons, modifiers));
}

static void postKey(QEvent::Type type, int key, Qt::KeyboardModifiers modifiers, const QString &text)
{
    if (window) {
        QCoreApplication::postEvent(window, new QKeyEvent(type, key, modifiers, text));
    }
}

/* a key by name, as Qt names them ("F1", "Up", "1", "Q"; SDL's names
 * "up", "return" … too, which older scripts use) */
static int keyByName(const char *name, QString &text)
{
    QString n = QString::fromLatin1(name);
    static const struct {
        const char *name;
        int key;
    } aliases[] = { { "up", Qt::Key_Up },       { "down", Qt::Key_Down },
                    { "left", Qt::Key_Left },   { "right", Qt::Key_Right },
                    { "return", Qt::Key_Return }, { "escape", Qt::Key_Escape },
                    { "space", Qt::Key_Space } };
    for (const auto &alias : aliases) {
        if (n.compare(alias.name, Qt::CaseInsensitive) == 0) {
            text.clear();
            return alias.key;
        }
    }
    QKeySequence sequence = QKeySequence::fromString(n.length() == 1 ? n.toUpper() : n);
    if (sequence.isEmpty()) {
        return 0;
    }
    int key = sequence[0].key();
    text = n.length() == 1 ? n.toLower() : QString();
    return key;
}

/*
 * winput click X Y [MS] | press X Y | release X Y | move X Y [fine]
 *        | wheel X Y N [fine] | key NAME | keydown NAME | keyup NAME
 *        | resize W H
 * X Y: the panel's logical pixels; fine holds
 * Shift; W H: the window's size in window pixels.
 */
std::string qtWindowInput(const char *arguments)
{
    char verb[16] = "", name[32] = "";
    int x = 0, y = 0, n = 0, fine = 0;
    sscanf(arguments, "%15s", verb);
    std::string v = verb;
    if (v == "resize") {
        if (sscanf(arguments, "%*s %d %d", &x, &y) != 2 || x <= 0 || y <= 0) {
            return "error: winput resize W H";
        }
        return onGuiThread([x, y]() -> std::string {
            window->resize(x, y);
            return "";
        });
    }
    if (v == "press" || v == "release" || v == "move" || v == "click") {
        n = 0;
        if (sscanf(arguments, "%*s %d %d %d", &x, &y, &n) < 2) {
            return "error: winput click|press|release|move X Y [MS|fine]";
        }
        if (v == "click") {
            /* pressed now, released MS later (default 100) by the GUI
             * thread: the firmware thread, which serves this command, keeps
             * running */
            int hold = n > 0 ? n : 100;
            return onGuiThread([x, y, hold]() -> std::string {
                postMouse(QEvent::MouseButtonPress, x, y, Qt::NoModifier);
                QTimer::singleShot(hold, qApp,
                                   [x, y] { postMouse(QEvent::MouseButtonRelease, x, y, Qt::NoModifier); });
                return "";
            });
        }
        QEvent::Type type = v == "press"     ? QEvent::MouseButtonPress
                            : v == "release" ? QEvent::MouseButtonRelease
                                             : QEvent::MouseMove;
        Qt::KeyboardModifiers modifiers = (v == "move" && n) ? Qt::ShiftModifier : Qt::NoModifier;
        return onGuiThread([type, x, y, modifiers]() -> std::string {
            postMouse(type, x, y, modifiers);
            return "";
        });
    }
    if (v == "wheel") {
        if (sscanf(arguments, "%*s %d %d %d %d", &x, &y, &n, &fine) < 3) {
            return "error: winput wheel X Y N [fine]";
        }
        return onGuiThread([x, y, n, fine]() -> std::string {
            QPointF local = toWindow(x, y);
            QPointF global = window->mapToGlobal(local);
            QCoreApplication::postEvent(
                window, new QWheelEvent(local, global, QPoint(), QPoint(0, n * 120), Qt::NoButton,
                                        fine ? Qt::ShiftModifier : Qt::NoModifier,
                                        Qt::NoScrollPhase, false));
            return "";
        });
    }
    if (v == "key" || v == "keydown" || v == "keyup") {
        if (sscanf(arguments, "%*s %31s", name) != 1) {
            return "error: winput key NAME";
        }
        QString text;
        int key = keyByName(name, text);
        if (!key) {
            return std::string("error: unknown key ") + name;
        }
        return onGuiThread([v, key, text]() -> std::string {
            if (v != "keyup") {
                postKey(QEvent::KeyPress, key, Qt::NoModifier, text);
            }
            if (v == "keyup") {
                postKey(QEvent::KeyRelease, key, Qt::NoModifier, text);
            } else if (v == "key") {
                /* a key: released 120 ms later */
                QTimer::singleShot(120, qApp, [key, text] {
                    postKey(QEvent::KeyRelease, key, Qt::NoModifier, text);
                });
            }
            return "";
        });
    }
    return "error: winput click|press|release|move|wheel|key|keydown|keyup|resize ...";
}

std::string qtWindowStats(void)
{
    return onGuiThread([]() -> std::string {
        ScreenItem *screen = ScreenItem::instance();
        return screen ? screen->takeStats().toStdString() : "error: no screen";
    });
}
