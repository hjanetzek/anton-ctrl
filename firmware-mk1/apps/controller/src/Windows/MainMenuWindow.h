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
 * @file MainMenuWindow.h
 *
 * @brief The window of the main menu (a swipe down on the right, UG p30).
 */

#pragma once

#include "PopupWindow.h"
#include "MainMenu.h"
#include "UiApi.h"

class MainMenuWindow : public PopupWindow
{
private:
    MainMenuWindow(CommandManager &newCommandManager, UiApi &newUiApi)
        : PopupWindow(new MainMenu(newCommandManager, newUiApi), colour, activeColour),
          uiApi(newUiApi)
    {
        setName("MAIN MENU");
        setBounds(0, 250, 1024, 318);
    }

public:
    virtual ~MainMenuWindow() = default;

    void onButtonDown(uint8_t buttonId) override
    {
        if (buttonId == 5) {
            uiApi.mainMenu_close();
        }
    }

    static MainMenuWindow *createMainMenuWindow(CommandManager &newCommandManager,
                                                UiApi &newUiApi)
    {
        return (new MainMenuWindow(newCommandManager, newUiApi));
    }

private:
    UiApi &uiApi;

    static constexpr uint32_t colour = 0x1A1A1A;
    static constexpr uint32_t activeColour = 0x303030;
};
