/*
 * load.h - a preset into a card slot, checked first: build/electra --load and
 * the control port's "load" (tools/load_preset.py does the work).
 */
#pragma once

#include <string>
#include <vector>

/* file (.epr with its .lua, or .eproj) into slot (1-72) of the card; lua: an
 * explicit script or ""; eeprom: the file to make the slot the last active
 * one in, or "". Answers "" when done, or what went wrong. */
std::string loadPreset(const std::string &file, int slot, const std::string &lua,
                       const std::string &card, const std::string &eeprom);

/* a tool of tools/ (beside the binary's build directory, or $ELECTRA_TOOLS)
 * run with python3 -I and the arguments; its stdout into *output (when not
 * null). Answers "" when it exits with 0, or its stderr. */
std::string runTool(const char *script, const std::vector<std::string> &arguments,
                    std::string *output);
/* where runTool finds the tools (the library: beside libzynelectra.so, or
 * ze_options.tools_dir); "" for the default ($ELECTRA_TOOLS, else beside the
 * binary's build directory) */
void runToolSetDirectory(const std::string &directory);
