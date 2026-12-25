/*
 * hostapi.h - the host board layer as the Linux front end (host/linux) sees
 * it. Plain types only: the front end is compiled without the firmware's
 * flags and headers.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string>

/* --- the firmware (src/main.cpp) --- */
void initialise(void);
void processEvents(void);

/* --- the firmware thread and the cooperative timers (hostcore.cpp) --- */

/* the calling thread is the firmware's: __disable_irq and the timers check */
void hostSetFirmwareThread(void);
bool hostOnFirmwareThread(void);
/* until hostSetFirmwareThread(), no thread is the firmware's: the window's
 * set-up on the main thread is not counted as the firmware's heap */
void hostSetNoFirmwareThreadYet(void);
/* runs the due IntervalTimer callbacks ("ISRs"); returns how many ran */
int hostRunDueTimers(void);
/* microseconds until the next timer is due (large when none is) */
double hostNextTimerDueIn(void);
/* the due timers from inside a display operation, rate-limited (the host
 * RA8876); and whether that is what is running now (System::displayBusy) */
void hostPreemptPoint(void);
/* the same for Lua's long stretches (the count hook, the collector, the
 * lexer), checked every 250 us */
void hostPreemptPointLua(void);
/* the time the timer runs at preempt points took so far (firmware thread) */
uint64_t hostPreemptedUs(void);
bool hostTimersPreempting(void);
/* a timer of the host's own, as an IntervalTimer: an "interrupt" on the
 * firmware thread, also from inside the display's operations */
void hostAddTimer(void (*callback)(void), double periodUs);
/* the callback the firmware thread runs while it waits in delay() and
 * between main loop passes: the control port's queued commands */
void hostSetIdleHandler(void (*handler)(void));
/* the command line, for a restart (_reboot_Teensyduino_, CPU_RESTART) */
void hostSetCommandLine(int argc, char **argv);

struct HostStats {
    uint64_t timerCalls;    /* IntervalTimer callbacks run */
    uint64_t delayCalls;    /* delay() and delayMicroseconds() */
    uint32_t irqDepthMax;   /* deepest __disable_irq nesting */
    uint64_t preemptRuns;   /* display operations the timers preempted */
};
HostStats hostStats(void);

/* --- the card and the EEPROM --- */
void hostCardSetRoot(const char *directory);
const char *hostCardRoot(void);
void hostEepromSetFile(const char *path);

/* --- memory (hostmemory.cpp) --- */
enum class HostRamModel { Teensy, Unlimited };
void hostSetRamModel(HostRamModel model);
/* bytes the firmware thread holds on the heap now, and at most */
size_t hostHeapUsed(void);
size_t hostHeapPeak(void);
/* while one exists, the thread's allocations are the host's, not the
 * firmware's (the control port, the window's frame copies); an allocation
 * must be freed under one too */
struct HostHeapUncounted {
    HostHeapUncounted();
    ~HostHeapUncounted();
};

/* --- the firmware's tasks (hosttasks.cpp) --- */
/* one line per task: name, runs, milliseconds since the last run */
std::string hostTaskReport(void);
/* the last lines of the firmware log */
std::string hostLogTail(size_t lines);
/* a line of the host's own into the firmware log (an error, on stderr too;
 * logsearch finds it); any thread */
void hostLogHost(const char *message);
/* a line of the host's own, printf style, not kept in the firmware log: to
 * stderr, or to the log sink; any thread */
void hostLogf(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* where the log lines go instead of stderr (libanton's log
 * ring): level 0 error, 1 warning, 2 info, 3 trace, 4 lua (Lua's print,
 * logger.write and own writes), 5 the host's own (hostLogf), 6 debug (the
 * firmware's routine lines it writes at LOG_ERROR: hosttasks.cpp sorts its
 * LOG_ERROR lines into error, warning and debug by what they say); text
 * without the newline. Any thread calls it. Set before the firmware starts;
 * null: stderr */
typedef void (*HostLogSink)(int level, const char *text);
void hostSetLogSink(HostLogSink sink);
/* what a reset of the MCU does instead of starting the process again (the
 * library: it must not exec its host process); called on the firmware
 * thread, it does not return */
void hostSetRestartHandler(void (*handler)(void));
/* the firmware's power commands (CommandManager's reboot and sleep, reached
 * from a script's commands.run, SysEx 08 13 or a button) allowed: true by
 * default; the library forbids them (refused, logged), as a preset must
 * not end or put to sleep the runtime in its host's process (tests/fuzz).
 * The SysEx API's own reboot (7F 78) is not one of them. */
void hostSetPowerCommands(bool allowed);
bool hostPowerCommands(void);

/* --- the panel (host/ra8876/hostscreen.cpp) --- */
/* the pixel the panel shows, 0xRRGGBB */
uint32_t hostPanelPixel(int x, int y);
void hostPanelSize(int *width, int *height);
/* a PNG of what the panel shows */
bool hostScreenshot(const char *file);
/* a PNG of RGB888 rows */
bool hostWritePng(const char *file, const uint8_t *rgb, int width, int height);
/* the window's copy of the panel: taken on the firmware thread (publish),
 * fetched by the window (any thread) when there is a newer one; RGB565,
 * 1024 x 600 */
void hostPanelPublish(void);
bool hostPanelFetch(uint16_t *pixels, uint64_t *generation);

/* --- input (host/input/hostinput.cpp, PLAN.md 3.4) --- */

/* the knob step of the window and the control port's "pot N STEPS": 1/64
 * of a turn (128 of the decoder's 8192 counts); a fine step is 1/8 of it */
static const int hostKnobStep = 128;
static const int hostKnobFineStep = 16;

struct HostInputEvent {
    enum Type { TouchDown, TouchMove, TouchUp, Pot, PotTouch, Button, TogglePerformance } type;
    int a; /* x, or the knob (0-11) or button (0-5) */
    int b; /* y, or the counts, or down/touched */
    int c; /* Pot: touch the knob for a while (as a hand does) */
};
/* from any thread: applied on the firmware thread by hostInputPoll() */
void hostInputQueue(const HostInputEvent &event);
/* on the firmware thread: the queued events, the touch controller's
 * interrupt, the knob touch state */
void hostInputPoll(void);
/* on the firmware thread (the control port) */
void hostInputTouchDown(int x, int y);
void hostInputTouchMove(int x, int y);
void hostInputTouchUp(void);
void hostInputTouch(int x, int y, int holdMs);
void hostInputPot(int pot, int counts, bool autoTouch);
void hostInputPotTouch(int pot, bool touched);
void hostInputButton(int button, bool down);
/* down now, up after holdMs (the scan reads a button every 12-24 ms and
 * debounces it for 6) */
void hostInputButtonPress(int button, int holdMs);

/* what the panel shows, for the window (any thread) */
struct HostPanelState {
    int32_t knobAngle[12]; /* 8192 a turn */
    uint16_t knobTouched;  /* a bit per knob */
    uint8_t buttons;       /* a bit per button, 0 left top .. 5 right bottom */
    bool touching;
    int touchX, touchY;
};
HostPanelState hostPanelState(void);

/* the firmware's current control set (0-2) and page (0-11), -1 before
 * there is one (hostcontrolset.cpp): polled on the firmware thread, read
 * on any */
void hostControlSetPoll(void);
int hostCurrentControlSet(void);
int hostCurrentPage(void);
/* the firmware's active row (1-6; one asked for and not applied yet counts),
 * the selected control (0: none), and a row asked for (applied on the
 * firmware thread at the next poll, as the device's own change) - the
 * surface contract, docs/surface-link.md 6b */
int hostCurrentRow(void);
int hostSelectedControl(void);
void hostRequestRow(int row);

/* pinned presets (docs/per-preset-contexts.md): a slot (1-72) loaded in the
 * background as a context of its own, kept running across preset switches.
 * hostRequestPin: at the firmware's first poll after it has started
 * (--pin); hostPin and hostUnpin: now, on the firmware thread (the control
 * port), false when refused; hostDescribeContexts: one line per preset in
 * memory, "context BANK SLOT [foreground] [pinned] [suspended] NAME" */
void hostRequestPin(int slot);
/* how many suspended presets (left, not pinned) stay in memory
 * (--max-suspended; 0: a preset left ends) */
void hostSetMaxSuspended(int count);
bool hostPin(int slot);
bool hostUnpin(int slot);
std::string hostDescribeContexts(void);
/* Lua run in the state of the preset in memory from SLOT (1-72), as SysEx
 * 08 0D runs it in the foreground's (a test aid: a pinned preset has no
 * other way in); false when no preset of that slot is in memory */
bool hostRunLua(int slot, const char *text);
/* Toggle Performance (the togglePerformance command): false when the preset
 * on screen has no performance */
bool hostTogglePerformance(void);

/* the state restore and save (the control port's "state get"/"state set"),
 * on the firmware thread. Slots 1-72; card paths relative to the card's
 * root (as the firmware names files, e.g. "ctrlv2/host/p001.map").
 * hostSaveMap: the parameter map of the slot's preset in memory written to
 * the file, in the map's own state format (ParameterMap::save), false when
 * none is in memory. hostRequestMapRestore: the next load of the slot (on
 * screen or pinned) recalls its values from the file, once; "" cancels.
 * hostSlotReplaced: the slot's files were written behind the firmware's
 * back: names read again, a context of the slot in the background ends.
 * hostPresetsSettled: every preset in memory has run its onReady, no
 * restore is pending and no switch is under way; *foreground: the slot on
 * screen (1-72), 0 for none */
bool hostSaveMap(int slot, const char *file);
void hostRequestMapRestore(int slot, const char *file);
/* the values of the file set into the map of the slot's preset in memory
 * now, as if they came in (no MIDI out; the values' functions and
 * parameterMap.onChange run for the ones that change): for a script that
 * sets its values in onReady. False when none is in memory */
bool hostApplyMap(int slot, const char *file);
void hostSlotReplaced(int slot);
bool hostPresetsSettled(int *foreground);
/* every data pipe the presets in memory acquired, a line each, "lane BANK
 * SLOT NAME sent N" */
std::string hostDescribeLanes(void);
/* the modulation engine's figures, a JSON object (luaModulation.cpp
 * modulation_describe): rate, active, samples, missed, sent, coalesced,
 * dropped, callbacks, errors. Firmware thread */
std::string hostModulationJson(void);
/* midi.at's held messages (API 21, luaMidi.cpp midi_describeHeld): held
 * now, handed to a timed output ahead, of them after their time, sent by
 * the output timer; the horizon option */
std::string hostMidiAtJson(void);

/* how many times the preset of a slot (1-72) has been loaded so far: a load
 * asked for is done when this has grown */
unsigned hostPresetLoads(int slot);
/* the slot's preset is in memory and running (not suspended), has run its
 * onReady, and no restore waits for its load */
bool hostSlotRunning(int slot);
/* the slot (1-72) of the preset on screen, 0 for none */
int hostForegroundSlot(void);
/* the slot (1-72) the screen shows, a preset there or not */
int hostShownSlot(void);

/* --- the generic provider's operations as calls (hostsurface.cpp;
 * libanton), of the preset context of a slot (1-72): the one on
 * screen through the window, one in the background through its model;
 * firmware thread --- */
/* 01 52's document of page (1-based; 0: the current one); false when there
 * is no preset or no such page */
bool hostPageView(int slot, int page, std::string *json);
/* {"current":N,"device":"mk2"|"mini","pages":[{"id":N,"name":"...",
 * "hidden":false}, ...]} */
bool hostPages(int slot, std::string *json);
/* 14 55: kind 0 a display value, 1 steps, 2 the default; valueId null or ""
 * for the active value */
bool hostSurfaceSetValue(int slot, int controlId, const char *valueId, int kind, int amount);
/* 14 56 */
bool hostSurfaceSetActiveValue(int slot, int controlId, const char *valueId);
bool hostSurfaceStepActiveValue(int slot, int controlId, int direction);
/* 14 53 (pot 0-11; steps of 1/64 turn, fine ones 1/8 of that) and 14 54;
 * a preset in the background: its knob's value stepped once per step, or
 * with knobSteps scaled as the unit's knob scales a turn (the steps banked
 * per slot, knob and control until the knob's touch end) */
bool hostSurfaceTurnPot(int slot, int pot, int steps, bool fine, bool withTouch,
                        bool knobSteps = false);
bool hostSurfaceTouchPot(int slot, int pot, bool on);
/* a knob's push (pot 0-11 of the preset's own numbering: a Mini preset's
 * 8-11 are its context buttons) to the setSwitchCallback of the control the
 * knob turns now; false without a preset (true when no control hears it) */
bool hostSurfaceSwitchPot(int slot, int pot, bool down);
/* a hardware knob's push (0-11, as the control port's "pot" numbers them):
 * the preset on screen's pot that knob is (a Mini preset's, MiniLayout.h),
 * then as hostSurfaceSwitchPot; false without a preset or for a knob that
 * is no pot */
bool hostKnobSwitch(int knob, bool down);
/* the events 14 79 03 01 asks for (7E 60-7E 63) on the control port (CTRL),
 * and the value events (7E 63) of every context, each sent for its context
 * (hostMidiOutputOwner); false before the firmware has its window */
bool hostSurfaceSubscribe(void);
/* the preset of slot (1-72) switched to, as 09 08 does (the same slot is
 * loaded again; a pinned one comes forward); false before the firmware has
 * its window */
bool hostSwitchPreset(int slot);
/* a hash of what the controls of the slot's preset are (pages, names,
 * visibility, bounds, inputs, ranges, overlays; not their values); 0 for
 * none */
uint32_t hostStructureHash(int slot);
/* the view hook (firmware/Model/Control.h: controlViewHook): mark(slot
 * 1-72, page, what) called on the firmware thread when a control's or a
 * group's setter (a colour, a variant, a name, visibility, bounds, inputs),
 * a script's or the host's active value changed what a page view shows;
 * what 0 a look (colour, variant), 1 the structure, 2 the active value.
 * nullptr: none (the default) */
void hostSetViewMark(void (*mark)(int slot, int page, int what));
/* the pages hostViewState hashes one by one: 1-12 ([0] unused) */
static const int hostViewPages = 13;
/* what the slot's page views show besides the values, as hashes: hash the
 * current page's (the structure as hostStructureHash gave it, the current
 * page, control set and detail page, the colours, variants and, in the
 * background, active values of the page's controls); looks[page] each
 * page's controls' colours and variants, actives[page] their active values
 * (in the background; on screen the window has them: a constant); page the
 * current page; one pass over the controls; false for none */
bool hostViewState(int slot,
                   uint32_t structure,
                   uint32_t *hash,
                   int *page,
                   uint32_t looks[hostViewPages],
                   uint32_t actives[hostViewPages]);
/* the detail page shown over the current page of the source in slot (an
 * Anton extension, pages.showDetail), 0 none, -1 no preset there */
int hostDetailPage(int slot);
/* the detail page closed: 1, 0 none was shown, -1 no preset there */
int hostDetailClose(int slot);

/* --- Lua widgets: Custom controls with a paint callback (hostwidgets.cpp;
 * libanton's L3, docs/display-list.md), of the preset
 * context of a slot (1-72), on screen or not; firmware thread --- */
struct HostWidgetFrame {
    std::string list;    /* the display list */
    int page = 0;        /* the control's page */
    int ops = 0;         /* the drawing calls the paint made */
    bool bitmap = false; /* over the op cap: one bitmap op */
};
/* the control's paint callback run against a recorder, its display list
 * into *frame (over opCap drawing calls, > 0, the frame rasterised at 1x as
 * one bitmap). 0; -1 no such control (or preset, or script), -2 it has no
 * paint callback */
int hostWidgetRecord(int slot, int controlId, int opCap, HostWidgetFrame *frame);
/* the control's touch callback: type as Lua's (DOWN 1, MOVE 2, UP 3, 4 a
 * long hold, CLICK 5, DOUBLECLICK 6), x, y the control's coordinates, id the
 * touch; touchDownX/Y from the touch's DOWN. 0; -1; -2 no touch callback */
int hostWidgetTouch(int slot, int controlId, int type, int x, int y, int id);
/* the control's knob callbacks: pot 0-11, one of its inputs; event 1 touch
 * down, 2 a turn of delta (the callback's delta as is), 3 touch up (a pot
 * touch callback takes the touches when there is one), 4 a turn of delta
 * knob steps of 1/64 turn and 5 of 1/512 turn, scaled as the unit scales a
 * turn of its knob for the control's value (the callback hears the whole
 * changes, the rest is banked until the touch up). 0; -1; -2 no callback
 * for it; -3 not one of the control's knobs */
int hostWidgetPot(int slot, int controlId, int pot, int event, int delta);
/* a push (down) or release of the control's knob pot (0-11, one of its
 * inputs) to its setSwitchCallback, on any page, the source on screen or
 * not: the knob events' table as hostSurfaceSwitchPot gives it. 0; -1; -2
 * no switch callback; -3 not one of the control's knobs */
int hostWidgetSwitch(int slot, int controlId, int pot, bool down);
/* a script asked for a control's repaint (control:repaint(), any context):
 * the hook is called on the firmware thread; null for none */
typedef void (*HostWidgetRepaintHook)(int slot, int controlId);
void hostSetWidgetRepaintHook(HostWidgetRepaintHook hook);
/* --- the paint purity check (hostpurity.cpp; firmware src/Lua/luaPaint.h,
 * include/anton.h "Paint purity"): calls with side effects made from a
 * paint callback, on the screen or in the recorder; firmware thread --- */
enum { HostPaintPurityOff = 0, HostPaintPurityWarn = 1, HostPaintPurityRefuse = 2 };
/* off: nothing counted or logged; warn (the default): counted, a warning
 * the first time for a control and API and then a count at most every
 * 10 s, the call goes ahead; refuse: the same, and the call is skipped (it
 * returns nil to the script) */
void hostSetPaintPurity(int mode);
int hostPaintPurity(void);
/* {"mode","total","byApi":{API:N},"byControl":[{"slot" (0-71),"control",
 * "api","count","where" (the Lua line of the first call)}]} */
std::string hostPaintPurityJson(void);
/* --- the Lua watchdog (hostluawatch.cpp; firmware src/Lua/luaExtensionBase.cpp):
 * a call into a preset's Lua running longer than ms gets a Lua error; 0
 * (the default): off. Set before the states it should watch are made (the
 * fuzz harnesses, tests/fuzz). Firmware thread --- */
struct lua_State;
void hostSetLuaWatchdog(uint32_t ms);
/* the errors it has raised so far (every re-raise counted) */
uint64_t hostLuaWatchdogFired(void);
/* {"limitMs","cuts","bySlot":[{"slot","count","where"}]}: the cuts (one per
 * pass that ran into the limit) per slot, where the last one was */
std::string hostLuaWatchdogJson(void);
/* the firmware's side: a new state, and every call into Lua (lua_pcall) */
void hostLuaWatchdogState(lua_State *L);
void hostLuaWatchdogEnter(void);
void hostLuaWatchdogLeave(void);
/* the 1x display memory (host/ra8876/hostshadow.cpp) */
const uint8_t *hostDisplayMemory(void);

/* the host's transport (JACK transport, --transport jack): its tempo (0:
 * none) and the port (0-4) the clock it feeds arrives on; the firmware's
 * transport.getTempo/getBpm and the internal clock follow it. Firmware
 * thread. */
void hostSetTransportClock(float bpm, int port);

/* the dimming of the controls outside the active control set
 * (uiFeatures.activeControlSetType in setup.cfg): -1 as configured,
 * otherwise the type the host imposes (0 none, 1 dim, 2 bars, 3
 * background). Set before the firmware starts. */
void hostSetActiveControlSetType(int type);
int hostActiveControlSetType(void);

/* an edge on a pin the firmware attached an interrupt to (hostcore.cpp);
 * firmware thread */
void hostRaisePinInterrupt(int pin);

/* --- stalls of the firmware thread (hostcore.cpp) ---
 * A stall: the time between two chances for the timers (the MIDI interrupt
 * that takes the clock and the tagged input in, the tasks' timers) to run:
 * from the main loop, from delay(), from the display's preempt points. A
 * preset load parsing its file and running its main chunk is one. */
/* firmware thread: from now on (the main loop's start) */
void hostStallsStart(void);
/* the longest so far, in microseconds; any thread */
uint32_t hostLongestStallUs(void);
/* firmware thread: the longest within a window (a load), the one under way
 * at its end included */
void hostStallWindowBegin(void);
uint32_t hostStallWindowEnd(void);

/* --- MIDI (host/bsp/hostmidi.cpp, PLAN.md 3.5) --- */
/* ports: 0, 1, 2 the USB device cables (Port 1, Port 2, CTRL),
 *        3, 4 the DIN ports (MIDI 1, MIDI 2),
 *        5, 6 the USB host sockets (midiDevice1, midiDevice2), with cables */
static const int hostMidiPorts = 5; /* the device's own: 0-4 */
static const int hostMidiHostPort1 = 5;
/* 7, 8: the USB HOST interface's PORT_1 and PORT_2 as such, whatever is
 * plugged in (a sink port of the host build only: what the firmware sends
 * to USB_HOST port N, also with no device attached; MidiUsbHost.h
 * forEachDeviceOn). The library's JACK clients carry them as "usbhost1",
 * "usbhost2"; the standalone's ALSA layer ignores them. No cable. */
static const int hostMidiHostOut1 = 7;
typedef void (*HostMidiSink)(int port, int cable, const uint8_t *message, size_t length);
/* while a sink has a message: the preset context it was sent for (the slot
 * 1-72, src/Midi/MidiOwner.h's tag), 0 for the firmware's own */
int hostMidiOutputOwner(void);
/* while a sink has a message: the time it is to go out at (CLOCK_MONOTONIC,
 * us; the modulation engine's patterns send their notes ahead, stamped), 0
 * for now. A sink that cannot place a message in time never gets one
 * (hostMidiTimedCheck says which can) */
uint64_t hostMidiOutputTime(void);
/* and, a pattern's note on the host's transport (hosttransport.h), the
 * transport's generation it was made in (0: none) and its beat (into
 * *beats): the host places it by them */
uint32_t hostMidiOutputBeat(double *beats);
/* and, a message made ahead to the MIDI horizon (midi.at's held messages,
 * the modulation engine's parameter targets: docs/native-timing-plan.md T1,
 * T2): its ahead word (midiAheadWord: the target's key and the revision it
 * was made in), 0 for the others. The host keeps such messages apart from
 * the patterns' (they need not come in time order) and places each at its
 * time's frame, unless its target was revised from before that time
 * (hostMidiAheadDropped) */
uint64_t hostMidiOutputAhead(void);
static inline uint64_t midiAheadWord(uint16_t key, uint32_t rev)
{
    return (1ull << 63) | ((uint64_t)key << 32) | rev;
}
/* the targets' revisions (key 1-256: a modulation's parameter or expression
 * target; 257-512: a per-note modulation's voice, API 26; 0: midi.at's,
 * never revised): what was made ahead for key from fromUs
 * (CLOCK_MONOTONIC) on is void, the new revision's number returned (the
 * firmware thread's, one writer); and whether a message of key made in rev
 * for timeUs is void now (any thread: the audio thread before it places
 * one; no lock, nothing allocated) */
static const int hostMidiAheadKeys = 513;
uint32_t hostMidiAheadRevise(uint16_t key, uint64_t fromUs);
uint32_t hostMidiAheadRevision(uint16_t key);
bool hostMidiAheadDropped(uint16_t key, uint32_t rev, uint64_t timeUs);
/* --- note ids and per-note expression (API 22, docs/mpe-plan.md A1-A4;
 * host/bsp/hostnotes.h; hostmidi.cpp) --- */
/* the next id of a note the firmware sends (firmware thread; origin 4, the
 * counter's bit 27 clear), and of a note that came in (any thread: the
 * input stage's stand-ins, bit 27 set) */
uint32_t hostNoteIdOut(void);
uint32_t hostNoteIdIn(void);
/* while a sink has a message: its note's id (0: none), its parent and the
 * record's flags (hostnotes.h hostNoteFlag*) */
uint32_t hostMidiOutputNote(uint32_t *parent, uint8_t *flags);
/* (API 27) the same note on's follow (MidiNoteMeta::follow: the parent's
 * expressions the cycle passes on to it, bits 1 << kind; 0 none) and the
 * part of them (amount) */
uint8_t hostMidiOutputFollow(float *amount);
/* an expression for a note (kind HostExpr*: pitch in semitones, pressure,
 * timbre 0..1) on a sink port the note sounds on (channel 0-15 and key: the
 * note's); hostMidiOutputOwner, hostMidiOutputTime and
 * hostMidiOutputAhead say whose it is and when, as for a message */
typedef void (*HostExpressionSink)(int port, uint32_t id, uint8_t channel, uint8_t key,
                                   uint8_t kind, float value);
void hostMidiSetExpressionSink(HostExpressionSink sink);
/* firmware thread: an expression for the note id the context with tag sent
 * (micros64: its time on transport_micros64's clock, stamped; 0 now), to
 * every port it sounds on (a note on still in the ports' buffers is let out
 * first; one not out yet gets it when it comes, within a second): false
 * when no such note sounds or is coming */
bool hostNoteExpression(uint8_t tag, uint32_t id, uint8_t kind, float value, uint64_t micros64);
/* the same for every note the context sounds (the modulation's
 * {expression = kind} target): how many */
int hostNoteExpressionAll(uint8_t tag, uint8_t kind, float value, uint64_t micros64);
/* the same for the note id wherever it sounds, or sounded last (its ports,
 * its source's tag: a per-note modulation's voice, API 26), stamped made
 * ahead with key and rev (micros64 not 0) or at once: how many ports */
int hostNoteExpressionTo(uint32_t id, uint8_t kind, float value, uint64_t micros64, uint16_t key,
                         uint32_t rev);
/* firmware thread: a message that came in without an id (the ports' bytes:
 * the standalone, ALSA, the control port) through the plain decoder, per
 * interface and port (hostnotes.h): its id, the expression it carries */
uint32_t hostNoteIdsInput(uint8_t interface, uint8_t port, const uint8_t *bytes, size_t length,
                          uint8_t *kind, float *value);
/* firmware thread: that input's MPE decoding (host/bsp/hostmpe.h,
 * docs/mpe-plan.md B2) for every interface and port, HostMpeInSettings::pack
 * (0: the defaults, zones learned from the MCM; the standalone's --mpe-in) */
void hostNoteMpeInput(uint64_t settings);
struct HostNoteStats {
    uint64_t idsOut = 0;              /* ids given to notes sent */
    uint64_t notesOut = 0;            /* note ons out with an id */
    uint64_t parents = 0;             /* of them with a parent */
    uint64_t pendingExpired = 0;      /* sends with an id their port never let out */
    uint64_t idsIn = 0;               /* stand-ins given by the firmware's input */
    uint64_t expressionSent = 0;      /* expressions sent (per note) */
    uint64_t expressionOut = 0;       /* to a port's output */
    uint64_t expressionLate = 0;      /* of them after their note on came out */
    uint64_t expressionUnmatched = 0; /* for no note sounding */
    uint64_t evicted = 0;             /* sounding notes forgotten (the table full) */
    size_t sounding = 0;              /* sounding now */
    /* the firmware's input MPE decoding (API 24): expressions given notes,
     * zone changes learned */
    uint64_t mpeExpressionsIn = 0, mpeZoneChanges = 0;
};
HostNoteStats hostNoteStats(void);
/* the MIDI horizon (anton_options.midi_horizon_us, API 21): how far ahead
 * of its time a held midi.at message or a modulation's parameter message
 * goes to a timed output: 0 the output's period and 2 ms, -1 none (the
 * firmware's output timer, API 20's behaviour), else that many us */
void hostSetMidiHorizon(int us);
int hostMidiHorizonOption(void);
/* the threads that run MidiCycle::cycle (JACK's process threads, a
 * host-I/O caller's run()) are marked real time while they do: Lua (ctx(L))
 * and the library's firmware entry points abort on such a thread when the
 * guard is built in (ANTON_RT_GUARD: every build but Release;
 * docs/native-timing-plan.md T0) */
extern thread_local bool hostRealtimeThread;
struct HostRealtimeScope {
    bool was;
    HostRealtimeScope() : was(hostRealtimeThread) { hostRealtimeThread = true; }
    ~HostRealtimeScope() { hostRealtimeThread = was; }
};
[[noreturn]] void hostRealtimeViolation(const char *where);
static inline void hostRealtimeGuard(const char *where)
{
#ifdef ANTON_RT_GUARD
    if (hostRealtimeThread) {
        hostRealtimeViolation(where);
    }
#else
    (void)where;
#endif
}
bool hostRealtimeGuardBuilt(void);
/* whether the MIDI out of the context with tag (1-72) places messages at a
 * time ahead (the library's JACK client of that source, the standalone's
 * JACK client; not ALSA): set by the host's MIDI layer (midi.cpp), nullptr
 * none. The modulation engine's patterns ask it (luaPattern.h
 * patternTimedOutput) */
extern bool (*hostMidiTimedCheck)(int tag);
/* and that output's period (us: the JACK client's; 0 none), set with it:
 * the modulation engine's patterns on MIDI clock make their notes that
 * much ahead of the clock's arrival twice (luaPattern.h
 * patternOutputPeriodUs) */
extern uint32_t (*hostMidiTimedPeriodUs)(int tag);
/* a channel or system message (1-3 bytes, not SysEx) into a port (0-4) of
 * the board, meant for one preset context: tag the slot (1-72) whose context
 * alone hears it, 0 every one, hostMidiTagTransport the shared transport's
 * clock (every one not waiting for its join) (hostmiditag.cpp). Any thread;
 * read by the firmware's MIDI interrupt. False when the queue is full
 * (dropped). */
static const int hostMidiTagTransport = 0xFF;
bool hostMidiInTagged(int port, const uint8_t *bytes, size_t length, int tag);
/* the same, with the time it arrived at (CLOCK_MONOTONIC, us: a JACK
 * event's frame as the delivery thread hands it over): the firmware takes
 * it as the message's arrival (MidiOwner.h midiInArrivalMicros; the
 * transport follower's pulses), not when its interrupt read it */
bool hostMidiInTaggedAt(int port, const uint8_t *bytes, size_t length, int tag,
                        uint64_t monotonicUs);
/* the same (monotonicUs 0: no time) with the note's id the input stage
 * gave it and the expression it carries (API 22: hostnotes.h) */
bool hostMidiInTaggedNote(int port, const uint8_t *bytes, size_t length, int tag,
                          uint64_t monotonicUs, uint32_t noteId, uint8_t exprKind,
                          float exprValue);
/* (N3, API 28) a note's expression without a message (a note ring's UMP
 * record): kind HostExpr* and value for note id (channel 0-15, key: the
 * note's), meant for the context of tag: to midi.onNoteExpression in the
 * firmware's order of what came in, and passed on where the note went
 * (hostNoteExpressionTo: the thru's note keeps the input's id) unless the
 * context turned the thru off (midi.thru(false)) */
bool hostMidiInTaggedExpression(int port, int tag, uint64_t monotonicUs, uint32_t noteId,
                                uint8_t channel, uint8_t key, uint8_t exprKind, float exprValue);
/* micros() (64 bits: the firmware's transport_micros64) and CLOCK_MONOTONIC
 * (us), the one from the other (hostcore.cpp: micros() counts from the
 * host's first look at the clock) */
uint64_t hostMicrosFromMonotonic(uint64_t monotonicUs);
uint64_t hostMonotonicFromMicros(uint64_t micros64);
/* a whole SysEx message (F0 ... F7, at most hostMidiTaggedSysexMax bytes)
 * into a port (0, 1, 3, 4) of the board, meant for one preset context (tag:
 * the slot 1-72, 0 every one): its SysEx handlers get it with that context
 * as the only one to hear it (midi.onSysex, the devices' responses), in
 * order with the tagged channel messages. Any thread; false when it does
 * not fit (dropped, counted) */
static const size_t hostMidiTaggedSysexMax = 256 * 1024;
bool hostMidiInTaggedSysex(int port, const uint8_t *bytes, size_t length, int tag);
/* the tagged SysEx messages handed to the firmware and dropped so far */
void hostMidiTaggedSysexStats(uint64_t *taken, uint64_t *dropped);
/* firmware thread: the context of slot (1-72) hears no more of the shared
 * transport's clock until a Start or Continue reaches it (its join's, or
 * one for every context): called as a source is loaded */
void hostMidiInWaitForTransport(int tag);
/* the tagged messages taken and dropped so far */
void hostMidiTaggedStats(uint64_t *taken, uint64_t *dropped);
/* the tagged messages (SysEx included) not yet taken by the firmware (the
 * fuzz harnesses wait for 0) */
size_t hostMidiTaggedPending(void);
void hostMidiStart(void);
/* bytes into a port, from any thread, in fragments of any size */
void hostMidiIn(int port, const uint8_t *bytes, size_t length);
/* firmware thread: what the firmware sent, as complete messages, and the
 * USB host sockets' plug events */
void hostMidiPoll(HostMidiSink sink);
/* only what the firmware sent: from a timer, also inside a repaint; the
 * USB device port's partly filled packet goes at most every millisecond
 * (the USB frame) */
void hostMidiPollOutput(HostMidiSink sink);
/* port1, port2, ctrl, din1, din2, host1, host2, usbhost1, usbhost2 */
const char *hostMidiPortName(int port);
/* the firmware's MidiUsbHost: the device standing for USB_HOST port (0,
 * 1) itself (hostMidiHostOut1 + port), or nullptr */
class MIDIDevice;
MIDIDevice *hostUsbHostPortDevice(uint8_t port);

/* --- the port map (host/bsp/hostports.cpp; libanton's anton_source_ports,
 * docs/port-map-plan.md): what each of the unit's outputs is for a preset
 * context (tag 1-72), its label, and the overlays in the unit's vocabulary
 * relabelled from it. Firmware thread. ---
 * The outputs, as the map's ids: 0 usbdev1, 1 usbdev2, 2 ctrl, 3 midi1,
 * 4 midi2 (the sink's ports 0-4), 5 usbhost1, 6 usbhost2 (hostMidiHostOut1,
 * + 1). The inputs use the same ids (labels only). */
static const int hostPortCount = 7;
enum { HostRouteOff = 0, HostRouteChain = 1, HostRoutePort = 2 };
/* "usbdev1" ... for an output index 0-6 */
const char *hostPortId(int index);
/* the unit's name of an output index: "USB DEV 1", "CTRL", "MIDI IO 1",
 * "USB HOST 1" */
const char *hostPortUnitName(int index);
/* the index of (interface MIDI_IO 0, USB_DEV 1, USB_HOST 2; port 0, 1, 2
 * CTRL), -1 for none (CTRL is USB_DEV's only) */
int hostPortIndex(int interface, int port);
/* the sink's port of an index and back (-1 for none) */
int hostPortSinkPort(int index);
int hostPortOfSinkPort(int sinkPort);
struct HostPortMap {
    int route[hostPortCount];         /* HostRoute*: what the library does */
    const char *output[hostPortCount]; /* the labels given, nullptr or "" none */
    const char *input[hostPortCount];
};
/* the context's map: its routes and labels (copied), then its overlays
 * relabelled (hostRelabelOverlays); map nullptr: none (every route a port
 * of its own, no labels) */
void hostSetPortMap(int tag, const HostPortMap *map);
/* the label given for an output (output true) or input of tag's context,
 * nullptr for none */
const char *hostPortLabel(int tag, int index, bool output);
/* the route of an output of tag's context (HostRoute*) */
int hostPortRoute(int tag, int index);
/* the label given to an output of the context on the firmware's screen
 * (the firmware's own windows: the USB host ports, the status bar);
 * nullptr for none */
const char *hostScreenPortLabel(int index, bool output);
/* the overlays of tag's context whose items are exactly port names of the
 * unit ("Port 1", "USB DEV 2", "MIDI IO 1", "MIDI 2", "CTRL", ... with
 * "Off", "All", "Any", "ALL PORT 1" ... beside them) shown with the map's
 * labels (the items' own labels, values and the file unchanged); the
 * relabelling of the others dropped. The labels it gave: how many items */
int hostRelabelOverlays(int tag);
/* firmware (ListDataItem::getLabel): the label shown for an item stored
 * under handle instead of its own, nullptr for its own */
const char *hostListLabelOverride(uint32_t handle);
/* the ports the devices of the slot's (1-72) preset use: bit 0 port 1, bit
 * 1 port 2, bit 2 CTRL; -1 for no preset */
int hostPresetDevicePorts(int slot);
/* the USB host sockets (slot 0, 1 = midiDevice1, midiDevice2), from any
 * thread: a device plugged in with its strings and ids, or out; MIDI from
 * one of its cables */
void hostUsbHostAttach(int slot, const char *manufacturer, const char *product,
                       const char *serial, uint16_t vid, uint16_t pid);
void hostUsbHostDetach(int slot);
void hostUsbHostIn(int slot, int cable, const uint8_t *bytes, size_t length);

/* --- the trace build (cmake -DTRACE=ON; host/bsp/hosttrace.cpp) --- */
/* where the firmware's behavioural trace goes (nullptr: nowhere) */
void hostTraceSetFile(const char *path);

/* --- the model (PLAN.md 3.10): 1 mk1 (default), 2 mk2; only the info reply
 * and Lua's controller.getModel()/getNumModel() change --- */
void hostSetControllerModel(int model);
int hostControllerModel(void);
