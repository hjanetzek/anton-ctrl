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
 * @file PresetFunctions.cpp
 *
 * @brief What a preset can be asked to do, laid out under the knobs.
 */

#include "PresetFunctions.h"

#include "CommandManager.h"
#include "System.h"
#include "Window.h"

PresetFunctions::PresetFunctions(CommandManager &newCommandManager,
                                 UiApi &newUiApi,
                                 const char *newPresetName,
                                 uint32_t newColour,
                                 uint32_t newActiveColour)
    /* No entry starts out chosen: these are things to do, not a state to show,
     * so an id no button has keeps every one of them unlit. */
    : Selection(0xff, newColour, newActiveColour),
      commandManager(newCommandManager),
      uiApi(newUiApi),
      presetName(newPresetName),
      sendCurrentButton(nullptr),
      defaultsButton(nullptr),
      allDefaultsButton(nullptr),
      randomizeButton(nullptr),
      restartButton(nullptr),
      pinButton(nullptr)
{
    setName("PresetFunctions");

    labelFunctions();
    addActions();
    addPinButton();

    for (uint8_t i = 0; i < numUserFunctions; i++) {
        if (!button[i]) {
            continue;
        }

        if (label[i][0] == '\0') {
            /* A knob with nothing behind it keeps its blank face and stops
             * listening, so turning it does not light an empty button. */
            button[i]->releasePot();
            continue;
        }

        button[i]->setLabel(label[i]);
        /* an assigned function is blue (UG p73) */
        button[i]->setColours(0x1550A8, 0x1D64CC);
        button[i]->onClick = [this, i]() {
            commandManager.run(UiCommand::Type::RunUserFunction,
                               (int16_t)(i + 1));
        };
    }
}

/*
 * The names the script wrote, read once when the window opens rather than on
 * every repaint: a script is free to rewrite the table, and a paint that ran
 * Lua would run it from the repaint task.
 */
void PresetFunctions::labelFunctions(void)
{
    for (uint8_t i = 0; i < numUserFunctions; i++) {
        getUserFunctionName(i, label[i], sizeof(label[i]));
    }
}

ActionButton *PresetFunctions::addAction(uint16_t id,
                                         const char *actionLabel,
                                         uint32_t buttonColour,
                                         uint32_t buttonActiveColour)
{
    ActionButton *action = new ActionButton();

    if (action) {
        action->setId(id);
        action->setName(actionLabel);
        action->setLabel(actionLabel);
        action->setColours(buttonColour, buttonActiveColour);
        addAndMakeVisible(action);
    }

    return (action);
}

/*
 * The mk2's row (UG p71-72): SEND CONTROLS, SET DEFAULTS, SET ALL DEFAULTS,
 * RANDOMIZE, and PIN PRESET in the last cell (addPinButton). The fifth cell,
 * empty on the mk2, holds RESTART (this firmware's: the preset reloaded);
 * the mk2's patch request is in the main menu (PATCH REQUEST). Each is run
 * through the command manager, so what the screen does and what a button
 * or a host asks for are the same thing.
 */
void PresetFunctions::addActions(void)
{
    sendCurrentButton = addAction(sendCurrentId, "SEND CONTROLS", 0x262626, 0x3A3A3A);

    if (sendCurrentButton) {
        sendCurrentButton->onClick = [this]() {
            commandManager.run(UiCommand::Type::SendCurrent);
            uiApi.presetFunctions_close();
        };
    }

    defaultsButton = addAction(defaultsId, "SET DEFAULTS", 0xA32F2F, 0xC03838);

    if (defaultsButton) {
        defaultsButton->onClick = [this]() {
            commandManager.run(UiCommand::Type::SetDefaultValues);
        };
    }

    allDefaultsButton = addAction(allDefaultsId, "SET ALL DEFAULTS", 0xA32F2F, 0xC03838);

    if (allDefaultsButton) {
        allDefaultsButton->onClick = [this]() {
            commandManager.run(UiCommand::Type::SetAllDefaultValues);
        };
    }

    randomizeButton = addAction(randomizeId, "RANDOMIZE", 0xA32F2F, 0xC03838);

    if (randomizeButton) {
        randomizeButton->onClick = [this]() {
            commandManager.run(UiCommand::Type::RandomizeValues);
        };
    }

    restartButton = addAction(restartId, "RESTART", 0x262626, 0x3A3A3A);

    if (restartButton) {
        restartButton->onClick = [this]() {
            /* The window belongs to the preset that is about to be thrown
             * away, so it goes first - and this with it: the manager is
             * taken before (it was read from the freed window, ASan) */
            CommandManager &manager = commandManager;
            uiApi.presetFunctions_close();
            manager.run(UiCommand::Type::ReloadPreset);
        };
    }
}

/* PIN PRESET, in the action row's last cell (UG p71, p73) */
void PresetFunctions::addPinButton(void)
{
    pinButton = new PinButton();

    if (pinButton) {
        pinButton->setId(pinId);
        pinButton->onClick = [this]() {
            commandManager.run(UiCommand::Type::TogglePinPreset);
            pinButton->repaint();
        };
        addAndMakeVisible(pinButton);
    }
}

void PresetFunctions::paint(Graphics &g)
{
    g.fillAll(Colours565::black);

    if (presetName && (presetName[0] != '\0')) {
        g.system().printText(12,
                             8,
                             presetName,
                             TextStyle::mediumTransparent,
                             getWidth() - 24,
                             TextAlign::left);
    }
}

void PresetFunctions::resized(void)
{
    /* The twelve are placed where Selection puts them, under the knobs they
     * belong to, and the four actions take the row above. */
    Selection::resized();

    constexpr uint16_t actionHeight = 40;
    constexpr uint16_t actionY = 36;

    /* one to a column, as the knobs' buttons below */
    ActionButton *actions[] = { sendCurrentButton, defaultsButton, allDefaultsButton,
                                randomizeButton,   restartButton };

    for (uint8_t i = 0; i < 5; i++) {
        if (actions[i]) {
            actions[i]->setBounds(button[i]->getX(), actionY, button[i]->getWidth(), actionHeight);
        }
    }
    if (pinButton) {
        /* in the column of the last function, as on the mk2 */
        pinButton->setBounds(button[5]->getX(), actionY, button[5]->getWidth(), actionHeight);
    }
}
