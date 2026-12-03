/*
 * zynelectra.h - the Electra One runtime as a library (libzynelectra.so):
 * the firmware of the Electra One running inside the caller's process, its
 * presets as "sources", driven by calls instead of the control port
 * (docs/zynthian-inprocess-plan.md; README.md "The library").
 *
 * API 6 (this version): API 5 and the leftovers of L2-L4 (docs/zynthian-
 * inprocess-plan.md §17): ZE_POT_KNOB_STEPS (ze_turn_pot scaled as the
 * unit's knob on a source off screen too, "Knob steps"); SysEx in per
 * source like the other messages ("MIDI"); held notes per source
 * (schedule.whenNotes); group:set* checked by the paint purity check;
 * ze_stats "firmware" "longestStallMs", "lastLoadBlockMs",
 * "longestLoadBlockMs", "loadsMeasured" and "midiIn" "sysex",
 * "sysexDropped"; the transport's phase from a master's JackBBTFrameOffset.
 *
 * API 5: API 4 and the paint purity check (ze_options .paint_purity,
 * ze_stats "widgets" "impure"; "Paint purity" below).
 *
 * API 4: several sources in one runtime (up to 16, the
 * firmware's limit of presets in memory), each a pinned preset context
 * with its own JACK client (L2); Lua widgets (Custom controls with a paint
 * callback) recorded as display lists, with their touch and knob input
 * (L3, "Lua widgets" below; docs/electra-display-list.md); the fixes from
 * zynthian's engine (L4 feedback): ze_alive, ZE_EDEAD from the rings,
 * ze_destroy closing a dead runtime's JACK clients, the join at a bar, the
 * Electra's own SysEx dropped on the sources' inputs, ZE_LOG_DEBUG, the
 * page view's hasPotCallback/hasTouchCallback, ZE_POT_TURN and the knob
 * step scale ("Knob steps"). Since then, without a new version (an added
 * key, no new call or event): the page view's "groups", CONTROLS_CHANGED
 * for group changes.
 *
 * Sources and slots
 *   A source is a preset in a slot of the runtime's card, 0-71 (bank
 *   slot / 12 + 1, slot within the bank slot % 12 + 1), loaded with
 *   ze_source_load. Every call that names a slot acts on that source's
 *   preset context alone: its page views, its values, its knobs, its
 *   lanes, its state. The sources run side by side in the background
 *   (pinned): their scripts, timers, clocks and data pipes run, their
 *   pipes reach each other. The firmware's screen (invisible here) shows
 *   an empty slot unless ze_source_foreground puts a source on it; the
 *   one on screen has the window's row and selection (ZE_VIEW_ROW_CHANGED,
 *   ZE_VIEW_SELECTION) and its Lua sees the screen. A load into the slot on
 *   screen moves the screen to another empty slot first. The card starts
 *   empty at ze_create: sources are loaded each time.
 *
 * MIDI
 *   Each source's JACK client (jackname, exactly that name) has M3's ports
 *   in M3's order. Its outputs carry only what that source's context sent
 *   (its script, its values, its clock, its value events on CTRL out);
 *   what the firmware sends for no source goes out of the client of the
 *   source on screen, if any. What comes in on its inputs reaches only
 *   that source's context (its map, its midi.onX, its clock, the notes its
 *   schedule.whenNotes sees held), SysEx too (API 6: midi.onSysex,
 *   midi.onMessage, its devices' patch responses; a long one split over
 *   several JACK events is put together first, up to 256 KiB; ze_stats
 *   "midiIn" "sysex", "sysexDropped"). CTRL in is not read (the SysEx API
 *   would act on the whole runtime; the calls here replace it). SysEx for
 *   the Electra itself (F0 00 21 45 ...) on
 *   Port 1 in or Port 2 in is dropped: the firmware hands any such message
 *   there to its SysEx API, never to a preset, and every command of it acts
 *   on the whole runtime (reboot and update mode stop it for good, uploads,
 *   removals, Lua run in the screen's context, the logger, switches); one
 *   log line a second at most says so (ze_stats "midiIn" "sysexIgnored").
 *   On MIDI 1 in and MIDI 2 in it is a preset's SysEx like any other.
 *
 * Transport (ZE_TRANSPORT_JACK)
 *   One JACK transport follower for the runtime, run in one of the sources'
 *   clients (handed to another when that one goes): Start, Stop, Continue,
 *   Song Position and the clock (24 a quarter note, phase-locked to the
 *   bar) reach every context on clock_port; the tempo is every preset's
 *   transport.getTempo()/getBpm(). A roll that starts at a bar (or less
 *   than a pulse or a JACK cycle after it) is Start, the bar's downbeat
 *   Clock the first after it (MIDI: the first Clock after Start is the
 *   downbeat). A source that runs its onReady while the transport rolls (a
 *   load, a state restore) gets Song Position and Continue for itself
 *   alone, just before the downbeat Clock of the next bar: a preset that
 *   ignores Song Position (Euclidean: its patterns start at step 0) then
 *   plays the same step as the sources that started at a bar, for patterns
 *   of whole bars, on the same pulses. A timebase master whose tick does
 *   not advance within a beat (stock zynseq) is followed from the frames at
 *   its tempo until its BBT moves again. Where in the beat a roll starts
 *   comes from the master's JackBBTFrameOffset when it sets one (bbt_offset:
 *   its BBT was that many frames ago; exact after tempo changes, API 6),
 *   else from the frames at the tempo when they fall into the beat its BBT
 *   names (right for a constant tempo since frame 0), else the beat's start
 *   (put right at the next beat, one relocation).
 *
 * Threads and waiting
 *   Every call is thread-safe. Calls that touch the firmware queue a
 *   command to the firmware thread; those that wait for its answer take
 *   timeout_ms:
 *     > 0  wait at most that long: ZE_ETIMEDOUT when the answer did not come
 *          (the command still runs later; its answer is dropped);
 *     = 0  do not wait: ZE_OK once queued (the answer is dropped; a failure
 *          is logged). Not for the calls that hand back data;
 *     < 0  wait as long as it takes.
 *   ZE_EBUSY: another call that may not overlap (a load, an unload, a state
 *   restore, of any slot) is under way. Nothing calls back into the caller:
 *   events come through rings, read with the ze_read_* calls
 *   (non-blocking). ze_source_load and ze_state_set check and write the
 *   preset's files on the caller's thread before they queue (also with
 *   timeout_ms 0): in-process, a few milliseconds (no child process, no
 *   python3).
 *
 * Strings are UTF-8 (the firmware's own texts are 7-bit). JSON results are
 * returned in buffers the caller frees with ze_free().
 *
 * Errors are negative ZE_E* codes; ze_last_error() tells the calling
 * thread's last failure in words.
 *
 * Nothing is written to stdout or stderr: the log goes to a ring
 * (ze_read_log).
 */
#ifndef ZYNELECTRA_H
#define ZYNELECTRA_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZE_API_VERSION 7

/* --- error codes --- */
#define ZE_OK 0
#define ZE_EINVAL (-1)      /* an argument out of range, a null pointer */
#define ZE_ENOMEM (-2)
#define ZE_EBUSY (-3)       /* a call that may not overlap is under way; 16
                               sources run already; a runtime exists */
#define ZE_ETIMEDOUT (-4)   /* the answer did not come within timeout_ms */
#define ZE_ENOSOURCE (-5)   /* no source in that slot */
#define ZE_EREFUSED (-6)    /* the firmware said no: no such control, value
                               or page, or the change means nothing to it */
#define ZE_EIO (-7)         /* a file could not be read or written; a preset
                               or state could not be loaded */
#define ZE_ENOTIMPL (-8)    /* not in this version */
#define ZE_EDEAD (-9)       /* the firmware thread has stopped (destroyed,
                               or the firmware asked for a reset): every
                               call but ze_read_log, ze_alive and
                               ze_destroy answers it (the rings once they
                               are drained); ze_alive says 0 */
#define ZE_EJACK (-10)      /* no JACK server, or the client name is taken
                               (by another source too) */

/* --- the runtime --- */

typedef struct ze_runtime ze_runtime;

/* where the presets' external clock comes from */
#define ZE_TRANSPORT_INTERNAL 0 /* none: the presets' own clocks; MIDI clock
                                   arriving on the inputs is dropped */
#define ZE_TRANSPORT_JACK 1     /* JACK transport (one follower in the
                                   sources' clients, as M3; MIDI clock
                                   arriving on the inputs is dropped) */
#define ZE_TRANSPORT_MIDI 2     /* MIDI clock arriving on the inputs */

/* the Electra's MIDI ports, for clock_port and jack_out */
#define ZE_PORT_PORT1 0 /* USB device cable 1 (where presets send by default) */
#define ZE_PORT_PORT2 1
#define ZE_PORT_CTRL 2
#define ZE_PORT_DIN1 3 /* MIDI IO port 1 */
#define ZE_PORT_DIN2 4
#define ZE_JACK_OUT_MERGE (-1) /* jack_out: Port 1, Port 2, MIDI 1, MIDI 2 */

typedef struct {
    int struct_size;       /* sizeof(ze_options): set by ze_options_init */
    const char *dir;       /* the instance directory: the card DIR/card and
                              the EEPROM DIR/card.eeprom; created; nothing is
                              written outside it */
    int transport;         /* ZE_TRANSPORT_*, default JACK */
    int lane_rate;         /* lane samples published per second and lane
                              (1-2000), default 200; 0: the default */
    const char *model;     /* "mk2" (default) or "mk1" (the info reply and
                              Lua's controller.getModel only) */
    int clock_port;        /* the input JACK transport's clock arrives on,
                              ZE_PORT_*, default ZE_PORT_DIN1 */
    int timeout_ms;        /* ze_create's wait for the boot, default 30000 */
    const char *tools_dir; /* ignored (optional, NULL): the library used to
                              run tools/load_preset.py and state_tool.py
                              with python3 from here; it does their work
                              in-process now and needs neither python3
                              nor the tools (kept for the struct's
                              layout) */
    int log_trace;         /* 1: the firmware's trace lines into the log ring
                              too (many: they push the others out); default
                              0 */
    /* L3 (API 3; an older caller's struct_size leaves the defaults) */
    int widget_op_cap;     /* drawing calls a widget frame may have before it
                              is recorded as one 1x bitmap instead (per-pixel
                              drawing), default 4096; 0: the default, -1: no
                              cap */
    int widget_rate;       /* re-recordings of a watched widget per second at
                              most (1-240), default 30; 0: the default */
    /* API 5 (an older caller's struct_size leaves the default) */
    int paint_purity;      /* ZE_PAINT_PURITY_*: what a call with a side
                              effect made from a paint callback gets ("Paint
                              purity" below), default ZE_PAINT_PURITY_WARN */
    /* API 7 (an older caller's struct_size leaves the default) */
    int lua_watchdog_ms;   /* the Lua watchdog: a main-loop pass that spends
                              longer than this in a preset's Lua gets a Lua
                              error in the call that ran over (an endless
                              loop no longer stops every source); logged as
                              a warning naming the slot and the function,
                              counted in ze_stats "luaWatchdog". Default
                              250; -1: off; 0: the default */
} ze_options;

/* ze_options.paint_purity */
#define ZE_PAINT_PURITY_OFF 0    /* nothing checked */
#define ZE_PAINT_PURITY_WARN 1   /* counted and logged, the call goes ahead */
#define ZE_PAINT_PURITY_REFUSE 2 /* counted and logged, the call skipped */

/* the defaults into *options */
void ze_options_init(ze_options *options);

/* ZE_API_VERSION of the library: the wrapper's check */
int ze_api_version(void);
/* "0.1.0" and the build's description */
const char *ze_version(void);

/* The runtime: starts the firmware thread and waits until the firmware is
 * in its main loop (options->timeout_ms). One per process, created once:
 * the firmware is one instance of global state, so a second ze_create, or
 * one after ze_destroy, fails (ZE_EBUSY in ze_last_error). NULL on failure;
 * ze_last_error(NULL, ...) says why. */
ze_runtime *ze_create(const ze_options *options);
/* Stops the sources' JACK clients and the firmware thread (it ends at its
 * next main loop pass; the firmware's static state is not torn down) and
 * frees the runtime. A dead runtime (ZE_EDEAD) too: its JACK clients are
 * closed, its parked firmware thread is left (and the runtime's memory with
 * it). The library stays loaded and must not be used again in this
 * process. */
void ze_destroy(ze_runtime *rt);
/* 1 while the runtime runs, 0 once it is dead (the firmware asked for a
 * reset: ze_read_log tells why; then ze_destroy); ZE_EINVAL when rt is not
 * the runtime. Lock-free, for every tick (API 4). */
int ze_alive(ze_runtime *rt);

/* the calling thread's last failure in words into buf (len bytes,
 * terminated); the message's length. rt may be NULL. */
int ze_last_error(ze_runtime *rt, char *buf, int len);
/* frees what a call handed back (the JSON results) */
void ze_free(void *p);

/* --- sources --- */

/* A preset as the source in slot: epr_path an .epr (lua_path its script, or
 * NULL for the .lua beside it) or an .eproj; checked and written
 * (as tools/load_preset.py does, in-process on the caller's thread), then
 * its JACK client made
 * (jackname, of exactly that name, registered before the preset starts;
 * ports as M3: midi_out, Port 1 in, Port 1 out, Port 2 in/out, CTRL in/out,
 * MIDI 1 in/out, MIDI 2 in/out; NULL for none), the slot's old preset ended
 * and the new one loaded as a pinned context. Waits until it has run its
 * onReady (or timeout_ms). jack_out: what midi_out carries (ZE_PORT_* or
 * ZE_JACK_OUT_MERGE). Loading into the slot of a source replaces it (its
 * JACK client is made again when the name or jack_out changed); the other
 * sources run on. A failed load leaves no source in the slot. */
int ze_source_load(ze_runtime *rt, int slot, const char *epr_path, const char *lua_path,
                   const char *jackname, int jack_out, int timeout_ms);
/* The source ends (onExit; the notes it left sounding ended): its files
 * leave the card, then its JACK client closes. The others run on. */
int ze_source_unload(ze_runtime *rt, int slot, int timeout_ms);
/* The source on the firmware's screen (slot; -1: none, an empty slot): it
 * gets onEnter, the one it replaces onLeave (both keep running). Only the
 * row and selection events and the screen's Lua (window.*, the pot touch
 * events) depend on it. */
int ze_source_foreground(ze_runtime *rt, int slot, int timeout_ms);

/* --- page views and input (docs/surface-link.md 6c: 02 52, 14 53-14 56) --- */

/* The page view, 01 52's JSON document, of page (1-based; 0: the current
 * one) into *json (ze_free):
 *   {"version":1,"projectId","page":{"id","name"},"controlSetId","row",
 *    "selectedControlId","pages":[{"id","name","hidden"}],
 *    "controls":[{"id","type","variant","mode","name","color","visible",
 *      "controlSetId","bounds":[x,y,w,h],"cell":{"row","column"},
 *      "span":{"columns","rows"},"inputs":[{"potId","valueId"}],
 *      "activeValueId","values":[{"id","min","max","default","value",
 *      "midiValue","text","message":{...},"items":[{"value","label"}]}],
 *      "custom":bool,"hasPaint":bool,"hasPotCallback":bool,
 *      "hasTouchCallback":bool}],
 *    "groups":[{"id","name","color","variant","visible","bounds":[x,y,w,h],
 *      "cell":{"row","column"},"span":{"columns","rows"}}],
 *    "knobs":[{"potId","controlId","valueId"} x 12]}
 * bounds are Electra pixels (1024 x 600 screen); custom: a Custom control;
 * hasPaint: it has a Lua paint callback (a widget, L3); hasPotCallback:
 * its script set setPotCallback or setPotTouchCallback (ze_pot_control
 * reaches it); hasTouchCallback: setTouchCallback (ze_touch_control) (API
 * 4). Every control of
 * the page, hidden ones included.
 * groups: the page's groups (the labelled frames and label bars around
 * controls), in id order, hidden ones included, from the firmware's live
 * group objects: a script's group:setLabel, setColor, setVisible,
 * setBounds, setSlot, setHorizontalSpan, setVerticalSpan and setVariant
 * show (the preset file does not have them). name is the label (a group
 * whose label Lua empties is hidden, as on the unit); color RGB hex;
 * variant "default", "highlighted" or "buttonlike" (the preset's names);
 * cell and span as a control's (the cell the top left corner is nearest:
 * a frame is in the row of the controls it holds, a label bar, 16 pixels
 * high, in the row of the controls under it; a span at least 1). A change
 * to a group gives CONTROLS_CHANGED (below). For a page other than the current one
 * "knobs" names no controls. ZE_EREFUSED: no such page.
 * A source not on screen: its current page and control set are the ones
 * its script chose; "row" 1, "selectedControlId" 0; a knob is the first
 * shown control of the page and set with an input on it; the active value
 * of a control is the one ze_set_active_value chose, else its first
 * input's. */
int ze_page_view(ze_runtime *rt, int slot, int page, char **json, int timeout_ms);
/* The pages: {"current":N,"pages":[{"id":N,"name":"...","hidden":false}]} */
int ze_pages(ze_runtime *rt, int slot, char **json, int timeout_ms);

/* 14 55: value value_id (NULL: the control's active value) of control set to
 * a display value (rounded; a list's: an overlay item's value), as a fader
 * on the surface: the MIDI goes out, the value's function and callbacks
 * run, a value event follows. */
int ze_set_value(ze_runtime *rt, int slot, int control, const char *value_id,
                 double display_value, int timeout_ms);
/* the same by steps (a relative value takes only steps) */
int ze_step_value(ze_runtime *rt, int slot, int control, const char *value_id, int steps,
                  int timeout_ms);
/* the same to the value's default */
int ze_reset_value(ze_runtime *rt, int slot, int control, const char *value_id,
                   int timeout_ms);

/* Knob steps. The unit's knobs are endless 360-degree potentiometers
 * without detents, read as 8192 counts a turn (src/Hardware/Pot.h). This
 * firmware applies no velocity acceleration: a turn is scaled by what it
 * drives alone (src/Events/ChangeAccumulator.h, whose comment tells why the
 * old acceleration tables, up to 500x, were dropped; the mk2 documents
 * none): a proportional value (a fader, a knob, a long range) spans its
 * whole range in 300 degrees, whatever its resolution; a discrete one (a
 * list, a pad, a range so short that a value would cost more than 45
 * degrees, or no value at all) moves one entry per 45 degrees, encoder
 * fashion. Fractions are banked until the next turn and forgotten at the
 * knob's touch end. A value's "sensitivity" in the preset scales both.
 *
 * One knob step of the API is 1/64 turn (5.6 degrees, 128 counts; with
 * ZE_POT_FINE or ZE_POT_TURN_FINE 1/512 turn): a proportional value spans
 * its range in 53.3 steps (a 0-127 value: 2.4 values a step; the span,
 * max - min, counts), a discrete
 * one moves an entry per 8 steps.
 *   - ze_turn_pot on the source on screen: exactly that, through the same
 *     scaling as the knob (14 53). On a source not on screen (every library
 *     source unless ze_source_foreground put it on screen) the same with
 *     ZE_POT_KNOB_STEPS (API 6): the knob's value (page view "knobs")
 *     scaled as the unit scales it (a list or pad an entry per 8 steps, a
 *     proportional value its span in 53.3), the fractions banked per slot,
 *     knob and control until ze_touch_pot(on 0) or ZE_POT_WITH_TOUCH's end;
 *     a Custom control's turn to its knob callback as ZE_POT_TURN. Without
 *     the flag (the default, kept for API 5 callers) it is a plain value
 *     step per delta (ZE_POT_FINE: delta / 8, at least one), as
 *     ze_step_value: no scaling, nothing banked. A list's knob on screen
 *     steps from the index its component shows, which the repaint pass
 *     brings up to date within 25 ms (the unit's ListControl::stepIndex):
 *     turns of a list faster than that may start from a stale index there,
 *     not off screen.
 *   - ze_pot_control with ZE_POT_CHANGE hands delta to the script's knob
 *     callback as event.delta unchanged. On the unit event.delta is the
 *     scaled change above for the value on that knob, so delta 1 there is
 *     one value of it: 1.5 degrees of the unit's knob for Euclidean's
 *     quick values (-100..100: a span of 200 in 300 degrees, 3.75 a knob
 *     step),
 *     which its script divides by 6 again - one pulse per 6 deltas, 9
 *     degrees on the unit. With ZE_POT_TURN
 *     (ZE_POT_TURN_FINE) delta is knob steps, scaled as the unit scales its
 *     knob for that value (banked per slot, control and knob, forgotten at
 *     ZE_POT_TOUCH_UP); the callback hears ZE_POT_CHANGE with the whole
 *     change, nothing while it is below one.
 *
 * Recommendation for a host encoder with detents (24 a turn, 15 degrees
 * each, as zynthian's): ze_pot_control(ZE_POT_TURN) with 3 steps a detent,
 * 16.9 degrees of the unit's knob, so a widget moves as far per degree as
 * it does on the unit (ZE_POT_TURN_FINE with 3 for fine); ze_turn_pot on a
 * source on screen likewise 3 a detent. ZE_POT_CHANGE with 3 a detent (1
 * fine) also works, but its speed depends on each value's range. */
#define ZE_POT_FINE 1       /* steps of 1/512 turn instead of 1/64 */
#define ZE_POT_WITH_TOUCH 2 /* a touch begin before the turn, an end after */
#define ZE_POT_KNOB_STEPS 4 /* API 6: delta is knob steps on a source off screen
                               too, scaled as the unit's knob (see "Knob
                               steps"); on screen it changes nothing */
/* 14 53: knob pot (1-12, of the current control set) turned by delta steps
 * of 1/64 turn, as the hardware does it (the firmware does the value
 * math). A source not on screen: with ZE_POT_KNOB_STEPS the same scaling
 * (above); without it the knob's value (page view "knobs") stepped by delta
 * (ZE_POT_FINE: delta / 8), as ze_step_value */
int ze_turn_pot(ze_runtime *rt, int slot, int pot, int delta, int flags, int timeout_ms);
/* 14 54: knob pot touched (on 1) or let go (0); for a source not on
 * screen only the end means something: it forgets the knob steps banked
 * towards the next value (ZE_POT_KNOB_STEPS), as the unit's touch end does */
int ze_touch_pot(ze_runtime *rt, int slot, int pot, int on, int timeout_ms);
/* 14 56: the value a control's knob turns (its handle); a control of the
 * current page (not on screen: any value of a multi-value control) */
int ze_set_active_value(ze_runtime *rt, int slot, int control, const char *value_id,
                        int timeout_ms);
/* the next (direction > 0) or previous handle */
int ze_step_active_value(ze_runtime *rt, int slot, int control, int direction,
                         int timeout_ms);

/* --- rings (non-blocking; each returns the number of entries read, or an
 * error; *overflow, when not NULL, gets 1 if entries were lost since the
 * last read, and the flag is cleared). A dead runtime's values, lanes and
 * view rings hand out what is left, then answer ZE_EDEAD; ze_read_log keeps
 * working, so the cause can be read (API 4). Each ring drains on its own:
 * one poll may still get entries from one ring while another already
 * answers ZE_EDEAD (use ze_alive for the runtime's state). --- */

/* the origin of a value change (7E 63's "origin") */
#define ZE_ORIGIN_INTERNAL 0 /* the panel, the surface calls */
#define ZE_ORIGIN_MIDI 1
#define ZE_ORIGIN_LUA 2
#define ZE_ORIGIN_MODULATION 3
#define ZE_ORIGIN_FILE 4

/* a value of a source changed (7E 63, every source's, slot its own; at
 * most one per value every 20 ms, the last always) */
typedef struct {
    int32_t slot;
    int32_t control;
    double value;       /* the display value (a list's: the index) */
    int32_t midi_value; /* -1: not set */
    int32_t origin;     /* ZE_ORIGIN_* */
    char value_id[32];
    char text[48];      /* what the screen shows (formatter, overlay label) */
} ze_value_event;
/* 1024 entries */
int ze_read_values(ze_runtime *rt, ze_value_event *events, int max, int *overflow);

/* a data pipe's latest sample (pipe.send): the lanes are a table of up to
 * 64, each with the number of samples published so far (seq). A lane is
 * read when its seq has grown since the last ze_read_lanes; *overflow: a
 * 65th lane was not kept. */
typedef struct {
    uint64_t seq;
    int32_t slot;
    float value; /* the raw float the script sent (ze_lanes: the range) */
    char name[64];
} ze_lane_sample;
int ze_read_lanes(ze_runtime *rt, ze_lane_sample *lanes, int max, int *overflow);
/* the lanes of slot (-1: all) as JSON (ze_free): [{"slot","bank","bankSlot",
 * "name","samples","min","max","range":"0..1"|"-1..1"|"raw"|"unknown"}],
 * every pipe the presets acquired; min, max and the range are what has been
 * seen (pipes declare no range; null before the first sample) */
int ze_lanes(ze_runtime *rt, int slot, char **json, int timeout_ms);

/* view events: what the page views of the source in slot show has
 * changed. The source on screen's come from the window (7E 60-7E 62) at
 * once; the others' CHANGED and PAGE_SWITCHED from their page views
 * (structure, page, control set, colours, variants, active values) polled
 * ten times a second; CONTROLS_CHANGED for every source from the same
 * poll: a hash of the preset's structure (every page's pages, controls -
 * names, visibility, bounds, inputs, ranges, overlays - and groups - label,
 * colour, variant, visibility, bounds), so a change made any way (Lua,
 * SysEx, any page) is seen; no hooks in the setters. A group change of the
 * source on screen's current page also gives the window's CHANGED (7E 62).
 * Values are not part of them: those are value events. */
#define ZE_VIEW_CHANGED 1          /* re-read the page view of page */
#define ZE_VIEW_PAGE_SWITCHED 2    /* the current page is now page */
#define ZE_VIEW_CONTROLS_CHANGED 3 /* the preset's controls or groups
                                      changed (Lua renamed, recoloured,
                                      hid, moved, re-ranged; a load):
                                      regenerate what is made of them;
                                      page 0 */
#define ZE_VIEW_ROW_CHANGED 4      /* 7E 60: arg the active row (1-6); the
                                      source on screen only */
#define ZE_VIEW_SELECTION 5        /* 7E 61: arg the selected control (0:
                                      none); the source on screen only */
#define ZE_VIEW_FRAME_READY 6      /* arg the control whose widget frame is
                                      ready (ze_widget_frame); page the
                                      control's page */
typedef struct {
    int32_t slot;
    int32_t kind; /* ZE_VIEW_* */
    int32_t page;
    int32_t arg;
} ze_view_event;
/* 256 entries; on overflow re-read the page views instead of trusting the
 * events */
int ze_read_view(ze_runtime *rt, ze_view_event *events, int max, int *overflow);

/* log lines: the firmware's and the host's (256 lines). The level is the
 * line's kind; its severity for a logger:
 *   ZE_LOG_ERROR    error: a failure (a load, a Lua error, the firmware
 *                   saying failed/cannot/invalid/refused, a JACK client
 *                   shut down)
 *   ZE_LOG_WARNING  warning: something missing or ignored
 *   ZE_LOG_INFO     info: no longer used (the firmware's info lines are
 *                   sorted like its error-level lines since API 4)
 *   ZE_LOG_HOST     info: no longer used (the host's lines are sorted too:
 *                   a failed child is an error, SysEx ignored a warning,
 *                   the rest debug)
 *   ZE_LOG_DEBUG    debug: routine output: the firmware's (it writes nearly
 *                   everything at its "error" level, the one its logger
 *                   always shows: a Euclidean load gives about 500 lines,
 *                   its script probing for controls), its info lines (a
 *                   preset loaded, "lua: transport enabled"), the host's
 *                   (clients made, a child exiting with 0) and the missing
 *                   setup file of a fresh card (API 4)
 *   ZE_LOG_LUA      debug: the scripts' print(), logger.write() and Lua's
 *                   own writes ("lua: ...")
 *   ZE_LOG_TRACE    debug: the firmware's trace lines (only with
 *                   ze_options.log_trace) */
#define ZE_LOG_ERROR 0
#define ZE_LOG_WARNING 1
#define ZE_LOG_INFO 2
#define ZE_LOG_TRACE 3
#define ZE_LOG_LUA 4
#define ZE_LOG_HOST 5
#define ZE_LOG_DEBUG 6
typedef struct {
    int32_t level;    /* ZE_LOG_* */
    uint32_t time_ms; /* since the runtime started */
    char text[160];   /* cut to fit */
} ze_log_line;
int ze_read_log(ze_runtime *rt, ze_log_line *lines, int max, int *overflow);

/* --- state (the M3 electra-state JSON, README "Running as a zynthian
 * engine") --- */

/* the source's state written to the file at path: its preset, script, Lua
 * data, performance and values (made on the firmware thread, written on the
 * caller's: timeout_ms 0 is refused) */
int ze_state_get(ze_runtime *rt, int slot, const char *path, int timeout_ms);
/* a state file restored into slot: the state's foreground preset (else its
 * first, so a state saved from one slot comes back in another) written
 * (as tools/state_tool.py restore does, in-process on the caller's thread),
 * the slot's old preset
 * ended, the state's files into the card, the preset loaded as a pinned
 * context with the state's values recalled at its load and set once more
 * after its onReady. The other sources are left as they are (nothing
 * unpinned, nothing reloaded); the slot keeps its JACK client (a slot that
 * had no source becomes one without a client). Waits until it has run its
 * onReady (allow 30 s). */
int ze_state_set(ze_runtime *rt, int slot, const char *path, int timeout_ms);

/* --- statistics --- */

/* JSON (ze_free): {"api","version","firmware":{"running","passes",
 * "longestPassUs","load","shownSlot","longestStallMs","lastLoadBlockMs",
 * "longestLoadBlockMs","loadsMeasured"},"rings":{"values":{"queued",
 * "overflows"},"view":{...},"log":{...},"lanes":{"count","overflows"}},
 * "midiIn":{"tagged","dropped","sysex","sysexDropped","sysexIgnored"},
 * "jack":{"running","clients","xruns",
 * "following","client","bpm","rolling","quarter","pulses","starts","stops",
 * "continues","relocations","joins","interpolatedCycles","stalls"},
 * "widgets":{"watched","frames","bitmaps","largestOps","impure":{"mode",
 * "total","byApi":{API:N},"byControl":[{"slot","control","api","count",
 * "where"}]}} ("Paint purity" below),
 * "sources":[{"slot","jackname","jackOut","loaded","foreground",
 * "jack":{"running","shutDown","client","xruns","cycles","eventsIn",
 * "eventsOut","droppedIn","droppedOut"}}]}. "jack" is the runtime's: its
 * clients and the transport follower ("client" the one that runs it);
 * each source's "jack" its own client's (absent without one).
 * The firmware thread's stalls (API 6): a stall is the time between two
 * chances for its MIDI interrupt (which takes the clock and every source's
 * input in) to run; "longestStallMs" the longest since ze_create's boot;
 * "lastLoadBlockMs" the longest while the last load, unload or state
 * restore was under way (its parsing and main chunk hold up every other
 * source's clock that long: 2-10 ms for the presets in data/ on a desktop
 * x86), "longestLoadBlockMs" the longest of all "loadsMeasured" of them.
 * "midiIn": "tagged" channel messages taken from the sources' inputs,
 * "dropped" for a full queue, "sysex" SysEx messages taken, "sysexDropped"
 * those that did not fit (over 256 KiB, a full ring, unterminated),
 * "sysexIgnored" the Electra's own on Port 1/2 (above). */
int ze_stats(ze_runtime *rt, char **json);

/* --- Lua widgets (L3; docs/electra-display-list.md) ---
 *
 * A widget is a Custom control whose script gave it a paint callback (the
 * page view's "hasPaint"). The library never rasterises one for the caller:
 * the paint callback runs on the firmware thread, in its source's context,
 * against a recorder, and every graphics.* call it makes becomes an op of a
 * display list in the control's logical coordinates (its Electra bounds:
 * the list's header has the width and height). getTextWidth/getTextHeight
 * answer from the Electra's own fonts, and each print op carries the
 * firmware's glyph positions, so a replayer lays text out as the unit does.
 * A frame of more drawing calls than ze_options.widget_op_cap (per-pixel
 * drawing) is rasterised at 1x by the firmware's own renderer and handed
 * over as one bitmap op instead. Replayers: the ElectraWidget QML module
 * (a QQuickPaintedItem, built with -DWIDGET=ON) and the Python replayer
 * (zynlibs/zynelectra/zynelectra_widget.py).
 *
 * Each recording is published into the widget's double buffer with the
 * next generation number (1, 2, ...) and a ZE_VIEW_FRAME_READY view event
 * (slot, the control's page, arg the control) follows.
 *
 * When frames are made:
 *   - ze_request_paint: now, once;
 *   - a watched widget (ze_widget_watch, the "visible set": the widgets the
 *     caller shows): once when it is watched, then whenever it is dirty,
 *     at most ze_options.widget_rate times a second. Dirty: one of its own
 *     values changed (a value event of the control: MIDI, Lua, the calls)
 *     or its script called control:repaint() (Euclidean repaints its grid
 *     that way when another control changes it). Widgets that are not
 *     watched are never recorded on their own.
 * A source's widgets go with the source (ze_source_unload); a reload of the
 * slot (a load, a state restore) keeps them watched and dirty.
 *
 * Paint purity (API 5)
 *   Recording assumes a paint callback only draws: only watched widgets
 *   are re-recorded, on their own value changes and control:repaint(), and
 *   a list replayed at another size runs no Lua. A paint that also changes
 *   things (sets a value, sends MIDI, starts a timer, ...) behaves
 *   differently here than on the unit, where every visible control paints
 *   whenever the screen needs it. So while a paint callback runs (in the
 *   recorder and on the firmware's screen alike: the check sits in the
 *   firmware's runPaintCallback) every Lua binding with a side effect is
 *   noticed:
 *     values and the model: value:setValue, setDefault, setMin, setMax,
 *       setRange, setSensitivity, setOverlayId, overrideValue,
 *       cancelOverride, updateValue; parameterMap.set, apply, modulate,
 *       send, updateValue, resetAll, resetDevice, map, keep, recall,
 *       forget; control:setVisible, setName, setColor, setVariant, setPot,
 *       setBounds, setSlot, setActiveValueId, setOverride, cancelOverride,
 *       set*Callback; message:set*; devices.create, device:set*;
 *       overlays.create, overlay:addItem; page:setName, setHidden,
 *       lockActiveControlSet; info.setText;
 *     MIDI: midi.send* (SysEx too), midi.flush, midi.at; patch.requestAll;
 *     persistence: persist, persistJson, snapshots.save, load, remove,
 *       move;
 *     time and transport: timer.enable, disable, setPeriod, setBpm;
 *       transport.enable, disable, setTempo, enableClock, disableClock,
 *       startClock, stopClock, continueClock, setClockSource,
 *       clearClockSource, setClockOutputs; schedule.after, every, cancel,
 *       whenNotes; helpers.delay;
 *     the screen and the rest: pages.display, setActiveControlSet,
 *       setControlSetIndicatorVisible; surface.setRow, select; window.*
 *       (addAndMakeVisible, clear, stop, resume, repaint); pipe.acquire,
 *       send, release, subscribe, unsubscribe; events.subscribe, setPort;
 *       commands.run;
 *     control:repaint() of another control (its own is harmless: one
 *       repaint request, one re-recording);
 *     groups (API 6): group:setLabel, setColor, setVisible, setBounds,
 *       setSlot, setHorizontalSpan, setVerticalSpan, setVariant.
 *   Not checked: fields a script keeps on its own objects, print and
 *   logger.write. A call a checked call causes
 *   (an onChange function a setValue runs) still counts as the paint's.
 *   ze_options.paint_purity:
 *     ZE_PAINT_PURITY_WARN (default): the call goes ahead; a ZE_LOG_WARNING
 *       line "paint purity: slot S control C paint calls API at LUA:LINE
 *       (let through)" the first time for a control and API, then at most
 *       every 10 s "...: N more in 10 s"; counted in ze_stats "widgets"
 *       "impure": "total", "byApi" (calls per API) and "byControl" (one
 *       entry per slot, control and API: its "count" and "where", the Lua
 *       line of its first call);
 *     ZE_PAINT_PURITY_REFUSE: the same, "(refused)", and the call is
 *       skipped: the binding does nothing and returns nil. It does not
 *       raise a Lua error: that would end the paint where it stands and
 *       record half a widget; skipped, the paint draws to its end;
 *     ZE_PAINT_PURITY_OFF: nothing counted or logged.
 *   The check costs one flag test per call outside a paint. */

/* The widget's paint callback recorded now (whether watched or not); a
 * FRAME_READY follows. timeout_ms 0: queued; else waits until the frame is
 * published. ZE_EREFUSED: no such control, or it has no paint callback. */
int ze_request_paint(ze_runtime *rt, int slot, int control, int timeout_ms);
/* Adds the widget to the visible set (on 1; recorded at once, then when
 * dirty) or takes it out (on 0). control 0 with on 0: every widget of the
 * slot out. ZE_EREFUSED as ze_request_paint (then it is not watched). */
int ze_widget_watch(ze_runtime *rt, int slot, int control, int on, int timeout_ms);
/* The widget's latest frame: *ops its display list, *len bytes, its
 * *generation. Nothing is copied: the list stays valid (unchanged) until
 * the next ze_widget_frame call for the same widget, or the source's
 * unload, or ze_destroy; read a widget from one thread at a time. No frame
 * yet: ZE_OK with *ops NULL, *len 0, *generation 0. Does not wait. */
int ze_widget_frame(ze_runtime *rt, int slot, int control, const void **ops, int *len,
                    uint32_t *generation);

/* touch events, as the mk2's Lua API names them (DOWN, MOVE, UP, CLICK,
 * DOUBLECLICK) */
#define ZE_TOUCH_DOWN 1
#define ZE_TOUCH_MOVE 2
#define ZE_TOUCH_UP 3
#define ZE_TOUCH_LONG_HOLD 4
#define ZE_TOUCH_CLICK 5
#define ZE_TOUCH_DOUBLECLICK 6
/* A touch on the widget to its touch callback (setTouchCallback), in its
 * slot's context, as the unit delivers one: x, y in the control's logical
 * coordinates (rounded; Lua gets integers, negative ones are held at 0), id
 * the touch point (0-9); the callback's touchDownX/Y are where that touch's
 * DOWN was. The library makes no gestures: send DOWN, MOVE..., UP, and
 * after the UP of a tap CLICK (DOUBLECLICK for the second tap of a double
 * one), as the unit's touch layer does (the ElectraWidget item emits them
 * so). ZE_EREFUSED: no such control, or no touch callback. */
int ze_touch_control(ze_runtime *rt, int slot, int control, int event, float x, float y,
                     int id, int timeout_ms);

/* knob events, as the mk2's Lua API names them (the event table's type);
 * ZE_POT_TURN and ZE_POT_TURN_FINE are the API's: a turn in knob steps
 * (see "Knob steps" above ze_turn_pot) */
#define ZE_POT_TOUCH_DOWN 1
#define ZE_POT_CHANGE 2
#define ZE_POT_TOUCH_UP 3
/* API 4: a turn given in knob steps, scaled as the unit scales a turn of its
 * knob (see "Knob steps" above ze_turn_pot); the callback hears
 * ZE_POT_CHANGE with the result */
#define ZE_POT_TURN 4      /* delta knob steps of 1/64 turn */
#define ZE_POT_TURN_FINE 5 /* delta knob steps of 1/512 turn */
/* A knob on the widget to its knob callbacks, in its slot's context: pot
 * 1-12, one of the control's inputs (the page view's "inputs"[].potId:
 * the callback's event.id is pot - 1 and event.valueId that input's value);
 * a turn (ZE_POT_CHANGE) of delta to setPotCallback as event.delta, a turn
 * of delta knob steps (ZE_POT_TURN, ZE_POT_TURN_FINE) scaled as the unit
 * does first, a touch to setPotTouchCallback when the script has one, else
 * to setPotCallback with delta 0 (CustomControl's rule). ZE_EREFUSED: no
 * such control, the pot is not one of its inputs, or no callback takes the
 * event. A caller that queues (timeout_ms 0) learns nothing of that: the
 * page view's "hasPotCallback" and "hasTouchCallback" say beforehand
 * whether the script set knob or touch callbacks (API 4). */
int ze_pot_control(ze_runtime *rt, int slot, int control, int pot, int event, int delta,
                   int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* ZYNELECTRA_H */
