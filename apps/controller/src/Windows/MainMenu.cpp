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

#include "MainMenu.h"
#include "CommandManager.h"
#include "UiApi.h"

namespace
{
    struct Item {
        const char *label;
        UiCommand::Type command; /* None: not on this model, dimmed */
        bool red;
    };

    const Item menu[] = {
        { "PRESETS", UiCommand::Type::OpenPresetsMenu, false },
        { "PAGES", UiCommand::Type::OpenPagesMenu, false },
        { "DEVICES", UiCommand::Type::None, false },
        { "SNAPSHOTS", UiCommand::Type::OpenSnapshots, false },
        { "CAPTURES", UiCommand::Type::None, false },
        { "PATCH REQUEST", UiCommand::Type::RequestPatch, false },
        { "ROUTER", UiCommand::Type::None, false },
        { "USB HOST", UiCommand::Type::OpenUsbHost, false },
        { "SETTINGS", UiCommand::Type::None, false },
        { "REBOOT", UiCommand::Type::Reboot, true },
        { "SLEEP", UiCommand::Type::Sleep, true },
    };
} // namespace

MainMenu::MainMenu(CommandManager &newCommandManager, UiApi &newUiApi)
    : items{ nullptr }, commandManager(newCommandManager), uiApi(newUiApi)
{
    setName("MainMenu");

    for (uint8_t i = 0; i < numItems; i++) {
        ActionButton *item = new ActionButton();

        if (!item) {
            continue;
        }
        item->setId(300 + i);
        item->setName(menu[i].label);
        item->setLabel(menu[i].label);
        if (menu[i].red) {
            item->setColours(0xA32F2F, 0xC03838);
        } else {
            item->setColours(0x262626, 0x3A3A3A);
        }
        if (menu[i].command == UiCommand::Type::None) {
            item->setDimmed(true);
        } else {
            const UiCommand::Type command = menu[i].command;
            item->onClick = [this, command]() {
                /* the menu goes first: the command may open a window of its
                 * own, or end the preset (patch request answers later) */
                /* this lambda dies with the menu: what it needs is copied
                 * out first */
                CommandManager &manager = commandManager;
                const UiCommand::Type what = command;
                uiApi.mainMenu_close();
                manager.run(what);
            };
        }
        items[i] = item;
        addAndMakeVisible(item);
    }
}

void MainMenu::paint(Graphics &g)
{
    g.fillAll(Colours565::black);
}

void MainMenu::resized(void)
{
    /* three rows of three, then REBOOT and SLEEP at the right (UG p31) */
    constexpr uint16_t width = 248;
    constexpr uint16_t height = 40;
    constexpr uint16_t gap = 12;
    const uint16_t left = (getWidth() - (3 * width + 2 * gap)) / 2;

    for (uint8_t i = 0; i < 9; i++) {
        if (items[i]) {
            items[i]->setBounds(left + (i % 3) * (width + gap), 16 + (i / 3) * (height + gap),
                                width, height);
        }
    }
    const uint16_t smallWidth = 176;
    const uint16_t right = left + 3 * width + 2 * gap;
    for (uint8_t i = 9; i < numItems; i++) {
        if (items[i]) {
            items[i]->setBounds(right - (numItems - i) * smallWidth - (numItems - 1 - i) * gap,
                                16 + 3 * (height + gap) + 20,
                                smallWidth,
                                height);
        }
    }
}
