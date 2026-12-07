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

#include "TaskRunScheduled.h"
#include "App.h"
#include "luaMidi.h"
#include "luaTransport.h"

/*
 * runScheduled
 */
void runScheduled(void)
{
    App::get()->runScheduled();
}

/*
 * runMidiClock: what has to be on time to the sub-millisecond, from a timer
 * interrupt (SystemTasks::timerMidiClock): the mk2 internal clock's pulses
 * and the midi.at() messages that are due. No Lua and no display here; the
 * Lua callbacks the clock owes run from runScheduled.
 */
void (*runMidiClockHook)(void) = nullptr;

void runMidiClock(void)
{
    midi_sendDue(millis());
    transport_tick();
    /* the application's (the modulation engine's samples) */
    if (runMidiClockHook) {
        runMidiClockHook();
    }
}
