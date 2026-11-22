/*
 * panelmux.h - the compact panel's row muxing (--panel compact): 6 encoders
 * and 6 row buttons stand for the firmware's 12 pots and its 6 rows.
 *
 * The rows are the firmware's (the surface contract, docs/surface-link.md
 * 6b): row r is control set (r - 1) / 2, its upper half (pots 1-6) for odd
 * r, its lower half (pots 7-12) for even r. A row button asks the firmware
 * for its row (the device's own change, origin 0); the 6 encoders and
 * their touch go to the 6 pots of the firmware's active row, which follows
 * whatever else changes it (a page switch, SysEx, Lua, the left buttons).
 *
 * Any thread.
 */
#pragma once

/* on (--panel compact) */
void panelMuxEnable(bool on);
bool panelMuxEnabled(void);

/* a row button (0-5) pressed or released */
void panelMuxRowButton(int row, bool down);
/* a row button pressed and released after holdMs (the control port) */
void panelMuxRowPress(int row, int holdMs);

/* the firmware pot (0-11) an encoder (0-5) drives now */
int panelMuxPot(int encoder);
/* an encoder's touch, kept on the pot it touched until released */
void panelMuxEncoderTouch(int encoder, bool touched);

/* the active row (0-5): the firmware's set and the host's half */
int panelMuxActiveRow(void);
