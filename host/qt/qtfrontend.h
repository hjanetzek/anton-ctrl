/*
 * qtfrontend.h - the Qt side of the host (docs/qt-frontend-plan.md, Q0):
 * the one QGuiApplication, and the Qt Quick front end (--ui qt). Plain
 * C++: main.cpp and control.cpp include it without Qt.
 */
#pragma once

#include <string>

/* the application, on the calling thread (main()), before the firmware
 * thread starts: offscreen for the hi-res display alone (headless, or
 * beside the SDL window), the desktop's platform for the Qt front end
 * (QT_QPA_PLATFORM overrides both). The C locale is kept. Built with
 * Qt 6 Gui (host/qt/qtapp.cpp). */
bool hostQtApplication(int argc, char **argv, bool offscreen);

/* the Qt Quick front end (host/qt/frontend.cpp), built with Qt 6 Quick */
#ifdef HOST_WITH_QTQUICK
/* opens the window (the panel at scale x 1304 x 870, resizable) and runs
 * the event loop on this thread, the firmware on its own (firmware());
 * returns when the window is closed or quit is requested, after the
 * firmware thread has ended. False when there is no window to open. */
struct QtFrontendOptions {
    double scale = 1.0;     /* the panel's size, times its logical size */
    bool compact = false;   /* 6 encoders and 6 row buttons (panelmux.h) */
    bool rowMarker = false; /* a marker beside the active screen row(s) */
    bool rowButton = false; /* the active row's (set's) button lit */
};
bool qtFrontendRun(const QtFrontendOptions &options, void (*firmware)(void));
/* any thread: something new may be there to show (the firmware thread's
 * publish); one queued look at a time */
void qtFrontendWake(void);

/* for the control port (firmware thread), shaped for Q2's winput,
 * wscreenshot and wpixel; X Y are the panel's logical pixels (1304 x 870),
 * as the SDL window's. Return an error text, or "" when done. */
bool qtWindowIsOpen(void);
std::string qtWindowScreenshot(const char *file);
std::string qtWindowInput(const char *arguments);
std::string qtWindowPixel(int x, int y);
/* the frame upload statistics since the last call (wstats) */
std::string qtWindowStats(void);
#endif
