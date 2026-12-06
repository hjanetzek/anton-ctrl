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
 * slot (as state_tool.py restore --slot) */
std::string stateRestoreBegin(const std::string &file, int intoSlot = 0);
/* while a restore is under way: 0 still going, 1 done, -1 failed; *reply
 * what to answer */
int stateRestorePoll(std::string *reply);

/* The library's per-source restore (anton_state_set), the other presets in
 * memory left as they are (nothing unpinned, nothing switched), in steps:
 *   1. stateStageSlot (any thread): the state's foreground preset (else its
 *      first) written for slot intoSlot (1-72) into the card at stageCard
 *      (a staging card beside the real one: presetFilesRestore, as
 *      tools/state_tool.py restore --slot does), its files and its values
 *      (ctrlv2/host/restore-pNNN.map);
 *   2. the caller ends the slot's old context (its onExit may persist into
 *      the real card), moves the staged files into the real card, asks for
 *      the values at the next load (hostRequestMapRestore) and loads the
 *      slot pinned;
 *   3. once it has run its onReady: stateApplyValues.
 * "" when done, or what went wrong. */
std::string stateStageSlot(const std::string &file, int intoSlot, const std::string &stageCard);
/* the state's values set once more into the slot's preset in memory (as if
 * they came in: for a script that sets its values in onReady) */
void stateApplyValues(int slot);
