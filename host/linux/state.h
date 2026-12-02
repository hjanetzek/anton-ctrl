/*
 * state.h - the control port's "state get" and "state set" (README "Running
 * as a zynthian engine"): the presets in memory, their files, their Lua data
 * and their values as one JSON document, and back. Firmware thread.
 */
#pragma once

#include <string>

/* the state as JSON into *json; "" when done, or what went wrong. onlySlot
 * (1-72): only that slot's preset (the library's per-source state) */
std::string stateCollect(std::string *json, int onlySlot = 0);
/* a state file restored: its presets' files written into the card, their
 * values to be recalled at their loads, the one on screen switched to; ""
 * when under way (stateRestorePoll says when it is done), or what went
 * wrong. intoSlot (1-72): only the state's foreground preset, into that
 * slot (state_tool.py restore --slot) */
std::string stateRestoreBegin(const std::string &file, int intoSlot = 0);
/* while a restore is under way: 0 still going, 1 done, -1 failed; *reply
 * what to answer */
int stateRestorePoll(std::string *reply);
