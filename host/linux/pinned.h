/*
 * pinned.h - pinned presets (--pin SLOT[:PORT]): another preset running in
 * the background, as on the mk2, whose data pipes reach the one on screen.
 *
 * The firmware holds one preset (its model, parameter map, Lua state and
 * tasks are global), so a pinned preset runs in an instance of its own: this
 * program again, headless, without ALSA, on the same card, booted into the
 * pinned slot, with its pipes sent to this instance's control port
 * (--pipe-peer). docs/mk2-lua-gaps.md, "Data pipes".
 */
#pragma once

#include <string>

/* the slot (1-72) the firmware boots into: the EEPROM's last active
 * preset, as tools/load_preset.py --eeprom writes it; false if the file
 * cannot be written */
bool hostWriteBootSlot(const std::string &eeprom, int slot);

/* --pin SLOT[:PORT] (PORT 0: no control port, the pipes go one way) */
bool pinnedAdd(const char *spec);
bool pinnedAny(void);
/* starts the instances (once the card is there): this program with the
 * options it needs; their log in CARD.pinN.log */
void pinnedStart(const std::string &card, const std::string &model, unsigned controlPort);
/* ends them (SIGTERM; they also end when this one dies) */
void pinnedStop(void);
