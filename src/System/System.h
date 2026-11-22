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

/**
 * @file System.h
 *
 * @brief A representation of the system layer running on the
 *  Hardware.
 */

#pragma once

#include "Hardware.h"
#include "SystemTasks.h"
#include "WindowManager.h"
#include "RepaintManager.h"
#include "Context.h"
#include "RuntimeInfo.h"
#include "Logger.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

class System
{
public:
    System() = delete;

    static void initialise(void);

    static SystemTasks tasks;
    static WindowManager windowManager;
    static RepaintManager repaintManager;
    static Context context;
    static RuntimeInfo runtimeInfo;
    static Logger logger;
    static lua_State *L;

    /** A repaint pass (repaintGraphics) is in progress. */
    static bool repaintActive;
    static bool sysExBusy;

    /**
     * @brief Whether the MIDI interrupt has the main loop stopped part way
     * through drawing.
     *
     * A repaint pass, or (host build) a timer run from inside one of the
     * display's operations: the host's RA8876 calls the due timers between
     * two of them, as the timer interrupt preempts a repaint on the unit.
     * The drawing has the display's registers set up for itself then, so
     * the interrupt must not use the display - and the SysEx pool is in its
     * memory: a SysEx arriving meanwhile waits (SysexCallbacks.cpp).
     */
    static bool displayBusy(void);
};
