/*
 * load.h - a preset into a card slot, checked first: build/electra --load and
 * the control port's "load" (tools/load_preset.py does the work).
 */
#pragma once

#include <string>

/* file (.epr with its .lua, or .eproj) into slot (1-72) of the card; lua: an
 * explicit script or ""; eeprom: the file to make the slot the last active
 * one in, or "". Answers "" when done, or what went wrong. */
std::string loadPreset(const std::string &file, int slot, const std::string &lua,
                       const std::string &card, const std::string &eeprom);
