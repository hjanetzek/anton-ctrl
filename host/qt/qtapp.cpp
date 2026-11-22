/*
 * qtapp.cpp - the host's one QGuiApplication (qtfrontend.h): created in
 * main(), on the main thread, before the firmware thread starts. The
 * hi-res display (host/hires) paints with QPainter and QFont, which need
 * it; the Qt Quick front end runs its event loop.
 */
#include "qtfrontend.h"

#include "hostapi.h"

#include <QGuiApplication>
#include <locale.h>
#include <stdio.h>
#include <string>

bool hostQtApplication(int argc, char **argv, bool offscreen)
{
    if (QCoreApplication::instance()) {
        return true;
    }
    /* Qt's own memory is not the firmware's (the RAM model counts every
     * thread's allocations until the firmware thread is known) */
    HostHeapUncounted host;
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
        if (offscreen) {
            qputenv("QT_QPA_PLATFORM", "offscreen");
        } else if (!qEnvironmentVariableIsSet("DISPLAY")
                   && !qEnvironmentVariableIsSet("WAYLAND_DISPLAY")) {
            /* Qt would abort without a display: say so instead */
            fprintf(stderr, "host: no display for the Qt window (QT_QPA_PLATFORM=offscreen "
                            "runs it without one)\n");
            return false;
        }
    }
    /* Qt's warnings (a QML error among them) into the log with ours, not
     * to the journal */
    if (!qEnvironmentVariableIsSet("QT_FORCE_STDERR_LOGGING")) {
        qputenv("QT_FORCE_STDERR_LOGGING", "1");
    }
    static int qtArgc = 1;
    static char *qtArgv[] = { argc > 0 ? argv[0] : (char *)"electra", nullptr };
    /* QCoreApplication sets the locale from the environment
     * (setlocale(LC_ALL, "")): printf would write "5,1" for the firmware
     * and the control port. Put back what was there. */
    std::string locale = setlocale(LC_ALL, nullptr);
    new QGuiApplication(qtArgc, qtArgv);
    setlocale(LC_ALL, locale.c_str());
    return QCoreApplication::instance() != nullptr;
}
