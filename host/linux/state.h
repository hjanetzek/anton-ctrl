/*
 * state.h - the control port's "state get" and "state set" (README "Running
 * as a zynthian engine"): the presets in memory, their files, their Lua data
 * and their values as one JSON document, and back. Firmware thread.
 */
#pragma once

#include <string>

/* the state as JSON into *json; "" when done, or what went wrong */
std::string stateCollect(std::string *json);
/* a state file restored: its presets' files written into the card, their
 * values to be recalled at their loads, the one on screen switched to; ""
 * when under way (stateRestorePoll says when it is done), or what went
 * wrong */
std::string stateRestoreBegin(const std::string &file);
/* while a restore is under way: 0 still going, 1 done, -1 failed; *reply
 * what to answer */
int stateRestorePoll(std::string *reply);
