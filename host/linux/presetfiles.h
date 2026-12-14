/*
 * presetfiles.h - the card's files for a preset or a state, in C++: what
 * tools/load_preset.py and tools/state_tool.py restore write, byte for
 * byte (tests/presetfiles_test.py runs both over every preset in data/ and
 * the fixtures and compares the cards). The library and build/anton use
 * these (load.cpp, state.cpp); the Python tools stay for the command line.
 * No firmware, no host state, no child processes: any thread (the library
 * calls them on the caller's thread, into its staging card). The input is
 * untrusted (a file from zynthian's preset browser, a state from its
 * snapshots): JSON is parsed with limits (pyjson.h) and nothing is written
 * when it does not check.
 */
#pragma once

#include <string>

/* load_preset.py FILE --card CARD --slot SLOT [--lua LUA] [--eeprom EEPROM]
 * [--layout LAYOUT]:
 * FILE (an .epr with LUA or the .lua beside it, or an .eproj converted as
 * tools/eproj_convert.py does, LAYOUT "auto" (or ""), "mk2" or "mini"
 * choosing its layout, its Lua from the project) checked and
 * written as CARD/ctrlv2/pNNN.epr and .lua (an old .lua removed when there
 * is none); with EEPROM the slot made the last active preset. Answers ""
 * when done (*note: the tool's stderr line, "load: FILE -> ..."), or the
 * tool's complaint ("load: FILE: version 1, not 2 or 3"). */
std::string presetFilesLoad(const std::string &file, int slot, const std::string &lua,
                            const std::string &card, const std::string &eeprom,
                            std::string *note = nullptr, const std::string &layout = "");

/* state_tool.py restore FILE --card CARD [--slot INTO]: the state's presets'
 * files (.epr, .lua, .json, .prf; ctrlv2/host/restore-pNNN.map, the values)
 * written into CARD, each removed where the state has none; INTO (1-72, 0:
 * every preset at its own slot): only the state's foreground preset (else
 * its first) into that slot. *plan: the tool's stdout, a line per preset,
 * "preset SLOT [foreground] [pinned] [suspended]". Answers "" when done, or
 * the complaint ("state: version 2, not 1"); nothing written then. */
std::string presetFilesRestore(const std::string &file, const std::string &card, int intoSlot,
                               std::string *plan);
