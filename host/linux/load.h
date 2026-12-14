/*
 * load.h - a preset into a card slot, checked first: build/anton --load,
 * the control port's "load" and the library's anton_source_load. The work is
 * presetfiles.cpp's (the C++ port of tools/load_preset.py); no child
 * process.
 */
#pragma once

#include <string>

/* file (.epr with its .lua, or .eproj) into slot (1-72) of the card; lua: an
 * explicit script or ""; eeprom: the file to make the slot the last active
 * one in, or ""; layout: an .eproj's layout, "auto" (or ""), "mk2" or
 * "mini" (eproj.h). Answers "" when done, or what went wrong; both go to
 * the log (hostLogf). Any thread. */
std::string loadPreset(const std::string &file, int slot, const std::string &lua,
                       const std::string &card, const std::string &eeprom,
                       const std::string &layout = "");
