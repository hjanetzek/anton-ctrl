/*
 * window.h - the SDL2 window (PLAN.md 3.4): the screen with a schematic
 * panel around it, 12 knobs in two rows under the screen and the 6 buttons
 * at its sides. Runs on the main thread; the firmware runs on its own and
 * gets the input through hostInputQueue(). The structure follows
 * cynthian/port host/linux/hostwindow.cpp, at 11dc641.
 */
#pragma once

#include <string>

/* opens the window at scale (logical size times scale); false without a
 * video device */
bool windowOpen(double scale);
/* events and drawing until the window is closed or quit is requested */
void windowRun(void);
void windowClose(void);

/* the key map, for --help and the log */
extern const char windowHelp[];

/* for the control port (firmware thread): a PNG of the whole window, and
 * SDL events pushed into the window's queue as if from the user
 * (wscreenshot, winput). Return an error text, or "" when done. */
std::string windowScreenshot(const char *file);
std::string windowInput(const char *arguments);
bool windowIsOpen(void);
std::string windowPixel(int x, int y);
