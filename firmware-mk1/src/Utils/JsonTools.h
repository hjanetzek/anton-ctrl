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
 * @file JsonTools.h
 *
 * @brief A collection of helper functions for processing JSON.
 */

#pragma once
#include "LocalFile.h"

bool findElement(File &file,
                 const char *elementName,
                 ElementType elementType,
                 size_t endPosition = 0);
bool isElementEmpty(File &file);

/**
 * @brief Whether a file on the card is one well-formed JSON document.
 *
 * Parsed with a filter that keeps nothing, so the size of the file does not
 * matter. On failure @p reason says why (ArduinoJson's error).
 */
bool jsonFileIsValid(const char *path, const char **reason);

