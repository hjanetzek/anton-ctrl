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
 * @file MainMenu.h
 *
 * @brief The mk2's main menu (UG p30-31): PRESETS, PAGES, DEVICES,
 * SNAPSHOTS, CAPTURES, PATCH REQUEST, ROUTER, USB HOST, SETTINGS, REBOOT,
 * SLEEP. What this model has no window for (DEVICES, CAPTURES, ROUTER,
 * SETTINGS) is shown dimmed and does nothing.
 */

#pragma once

#include "ActionButton.h"
#include "Component.h"

class CommandManager;
class UiApi;

class MainMenu : public Component
{
public:
    MainMenu(CommandManager &newCommandManager, UiApi &newUiApi);
    virtual ~MainMenu() = default;

    void paint(Graphics &g) override;
    void resized(void) override;

private:
    static constexpr uint8_t numItems = 11;
    ActionButton *items[numItems];
    CommandManager &commandManager;
    UiApi &uiApi;
};
