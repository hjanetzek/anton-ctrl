/*
 * zynelectra.h - the Electra One runtime as a library (libzynelectra.so):
 * the firmware of the Electra One running inside the caller's process, its
 * presets as "sources", driven by calls instead of the control port
 * (docs/zynthian-inprocess-plan.md; README.md "The library").
 *
 * L1 (this version): one source at a time. The API is shaped by slot for
 * several (L2); a call for a second source answers ZE_EBUSY until then.
 * The Lua widget calls (L3) answer ZE_ENOTIMPL.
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
 *   ZE_EBUSY: another call that may not overlap (a load, a state restore)
 *   is under way. Nothing calls back into the caller: events come through
 *   rings, read with the ze_read_* calls (non-blocking).
 *
 * Strings are UTF-8 (the firmware's own texts are 7-bit). JSON results are
 * returned in buffers the caller frees with ze_free().
 *
 * Slots: a source lives in a preset slot of the runtime's card, 0-71 (bank
 * slot / 12 + 1, slot within the bank slot % 12 + 1). Lane samples and
 * value events carry the slot of the preset they come from.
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

#define ZE_API_VERSION 1

/* --- error codes --- */
#define ZE_OK 0
#define ZE_EINVAL (-1)      /* an argument out of range, a null pointer */
#define ZE_ENOMEM (-2)
#define ZE_EBUSY (-3)       /* a call that may not overlap is under way; one
                               source runs already (L1); a runtime exists */
#define ZE_ETIMEDOUT (-4)   /* the answer did not come within timeout_ms */
#define ZE_ENOSOURCE (-5)   /* no source in that slot */
#define ZE_EREFUSED (-6)    /* the firmware said no: no such control, value
                               or page, or the change means nothing to it */
#define ZE_EIO (-7)         /* a file could not be read or written; a preset
                               or state could not be loaded */
#define ZE_ENOTIMPL (-8)    /* not in this version (the L3 calls) */
#define ZE_EDEAD (-9)       /* the firmware thread has stopped (destroyed,
                               or the firmware asked for a reset) */
#define ZE_EJACK (-10)      /* no JACK server, or the client name is taken */

/* --- the runtime --- */

typedef struct ze_runtime ze_runtime;

/* where the presets' external clock comes from */
#define ZE_TRANSPORT_INTERNAL 0 /* none: the presets' own clocks; MIDI clock
                                   arriving on the inputs is dropped */
#define ZE_TRANSPORT_JACK 1     /* JACK transport (the source's JACK client
                                   follows it, as M3; MIDI clock arriving on
                                   the inputs is dropped) */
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
    const char *tools_dir; /* the repository's tools/ (load_preset.py,
                              state_tool.py, run with python3); NULL:
                              $ELECTRA_TOOLS, else ../tools beside the
                              library's directory, else
                              /usr/share/electra-one/tools */
    int log_trace;         /* 1: the firmware's trace lines into the log ring
                              too (many: they push the others out); default
                              0 */
} ze_options;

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
/* Stops the source's JACK client and the firmware thread (it ends at its
 * next main loop pass; the firmware's static state is not torn down) and
 * frees the runtime. The library stays loaded and must not be used again
 * in this process. */
void ze_destroy(ze_runtime *rt);

/* the calling thread's last failure in words into buf (len bytes,
 * terminated); the message's length. rt may be NULL. */
int ze_last_error(ze_runtime *rt, char *buf, int len);
/* frees what a call handed back (the JSON results) */
void ze_free(void *p);

/* --- sources --- */

/* A preset as the source in slot: epr_path an .epr (lua_path its script, or
 * NULL for the .lua beside it) or an .eproj; checked and written into the
 * card, then loaded and shown. Waits until it has run its onReady (or
 * timeout_ms). jackname: the source's JACK client, of exactly that name
 * (registered before the preset starts; ports as M3: midi_out, Port 1 in,
 * Port 1 out, Port 2 in/out, CTRL in/out, MIDI 1 in/out, MIDI 2 in/out);
 * NULL for none (no JACK). jack_out: what midi_out carries (ZE_PORT_* or
 * ZE_JACK_OUT_MERGE). Loading into the slot of the running source replaces
 * it (its JACK client is made again when the name or jack_out changed). */
int ze_source_load(ze_runtime *rt, int slot, const char *epr_path, const char *lua_path,
                   const char *jackname, int jack_out, int timeout_ms);
/* The source ends: its JACK client closes, its files leave the card and the
 * firmware shows the empty slot. */
int ze_source_unload(ze_runtime *rt, int slot, int timeout_ms);
/* The source the page views and view events speak of (the one on screen).
 * L1: the one source; ZE_ENOSOURCE for another slot. */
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
 *      "custom":bool,"hasPaint":bool}],
 *    "knobs":[{"potId","controlId","valueId"} x 12]}
 * bounds are Electra pixels (1024 x 600 screen); custom: a Custom control;
 * hasPaint: it has a Lua paint callback (a widget, L3). Every control of
 * the page, hidden ones included. For a page other than the current one
 * "knobs" names no controls. ZE_EREFUSED: no such page. */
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

#define ZE_POT_FINE 1       /* steps of 1/512 turn instead of 1/64 */
#define ZE_POT_WITH_TOUCH 2 /* a touch begin before the turn, an end after */
/* 14 53: knob pot (1-12, of the current control set) turned by delta steps
 * of 1/64 turn, as the hardware does it (the firmware does the value
 * math) */
int ze_turn_pot(ze_runtime *rt, int slot, int pot, int delta, int flags, int timeout_ms);
/* 14 54: knob pot touched (on 1) or let go (0) */
int ze_touch_pot(ze_runtime *rt, int slot, int pot, int on, int timeout_ms);
/* 14 56: the value a control's knob turns (its handle); a control of the
 * current page */
int ze_set_active_value(ze_runtime *rt, int slot, int control, const char *value_id,
                        int timeout_ms);
/* the next (direction > 0) or previous handle */
int ze_step_active_value(ze_runtime *rt, int slot, int control, int direction,
                         int timeout_ms);

/* --- rings (non-blocking; each returns the number of entries read, or an
 * error; *overflow, when not NULL, gets 1 if entries were lost since the
 * last read, and the flag is cleared) --- */

/* the origin of a value change (7E 63's "origin") */
#define ZE_ORIGIN_INTERNAL 0 /* the panel, the surface calls */
#define ZE_ORIGIN_MIDI 1
#define ZE_ORIGIN_LUA 2
#define ZE_ORIGIN_MODULATION 3
#define ZE_ORIGIN_FILE 4

/* a value changed (7E 63; of the source on screen; at most one per value
 * every 20 ms, the last always) */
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

/* view events: what the page views show has changed */
#define ZE_VIEW_CHANGED 1          /* 7E 62: re-read the page view of page */
#define ZE_VIEW_PAGE_SWITCHED 2    /* the current page is now page */
#define ZE_VIEW_CONTROLS_CHANGED 3 /* the preset's controls changed (Lua
                                      renamed, hid, moved, re-ranged; a
                                      load): regenerate what is made of
                                      them; page 0 */
#define ZE_VIEW_ROW_CHANGED 4      /* 7E 60: arg the active row (1-6) */
#define ZE_VIEW_SELECTION 5        /* 7E 61: arg the selected control (0:
                                      none) */
#define ZE_VIEW_FRAME_READY 6      /* L3: arg the control whose widget frame
                                      is ready */
typedef struct {
    int32_t slot;
    int32_t kind; /* ZE_VIEW_* */
    int32_t page;
    int32_t arg;
} ze_view_event;
/* 256 entries; on overflow re-read the page views instead of trusting the
 * events */
int ze_read_view(ze_runtime *rt, ze_view_event *events, int max, int *overflow);

/* log lines: the firmware's and the host's (256 lines) */
#define ZE_LOG_ERROR 0
#define ZE_LOG_WARNING 1
#define ZE_LOG_INFO 2
#define ZE_LOG_TRACE 3
#define ZE_LOG_LUA 4
#define ZE_LOG_HOST 5
typedef struct {
    int32_t level;    /* ZE_LOG_* */
    uint32_t time_ms; /* since the runtime started */
    char text[160];   /* cut to fit */
} ze_log_line;
int ze_read_log(ze_runtime *rt, ze_log_line *lines, int max, int *overflow);

/* --- state (the M3 electra-state JSON, README "Running as a zynthian
 * engine") --- */

/* the source's state written to the file at path: the preset, its script,
 * its Lua data, its values. L1: every preset in memory (the one source) */
int ze_state_get(ze_runtime *rt, int slot, const char *path, int timeout_ms);
/* a state file restored: the presets' files into the card, their values
 * recalled, loaded, shown; waits until they have run their onReady (allow
 * 30 s) */
int ze_state_set(ze_runtime *rt, int slot, const char *path, int timeout_ms);

/* --- statistics --- */

/* JSON (ze_free): {"api","version","firmware":{"running","passes",
 * "longestPassUs","load"},"rings":{"values":{"queued","overflows"},
 * "view":{...},"log":{...},"lanes":{"count","overflows"}},"jack":{"running",
 * "client","xruns","cycles","eventsIn","eventsOut","droppedIn","droppedOut",
 * "bpm","rolling"},"sources":[{"slot","name","jackname"}]} */
int ze_stats(ze_runtime *rt, char **json);

/* --- Lua widgets (L3; ZE_ENOTIMPL in this version) --- */

int ze_request_paint(ze_runtime *rt, int slot, int control);
int ze_widget_frame(ze_runtime *rt, int slot, int control, const void **ops, int *len,
                    uint32_t *generation);
int ze_touch_control(ze_runtime *rt, int slot, int control, int event, float x, float y,
                     int id);
int ze_pot_control(ze_runtime *rt, int slot, int control, int event, int delta);

#ifdef __cplusplus
}
#endif

#endif /* ZYNELECTRA_H */
