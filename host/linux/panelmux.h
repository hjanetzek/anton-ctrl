/*
 * panelmux.h - the compact panel's row muxing (--panel compact), in the
 * host, not the firmware: 6 encoders and 6 row buttons stand for the
 * firmware's 12 pots and 3 control sets.
 *
 * Row buttons 1-6 are the mk2 6 x 6 grid's screen rows: rows 1/2 are
 * control set 1, 3/4 set 2, 5/6 set 3. For the firmware a row button is
 * the left button of its set (as F1-F3), and only when the set changes;
 * within a set the host keeps the half: an odd row is the upper half (the
 * firmware's pots 1-6), an even row the lower (pots 7-12). The 6 encoders
 * and their touch go to the 6 pots of the active half. When the firmware
 * changes the set or the page itself (a page's default set, Lua, a
 * control-set event), the half goes back to the upper row.
 *
 * Any thread (a lock inside); the poll on the firmware thread.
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

/* firmware thread: follow the firmware's own set and page changes */
void panelMuxPoll(void);
