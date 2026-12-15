# Plan: the Anton runtime as a library inside zynthian (libanton)

Status: L1 built (2026-12-02, §10: branch `l1`, firmware `electra-host-l1`); L2 built
(2026-12-02, §11: branch `l2`, firmware `electra-host-l2`; the interface for L4 there); L3 built
(2026-12-02, §12: branch `l3`, firmware `electra-host-l3`; what L4 needs for a widget cell
there); L4 built on zynthian's side; groups in the page view (2026-12-03, §14: branch `groups`); paint purity (2026-12-03, §15: branch `purity`, API 5); the load and state tools in C++ (2026-12-03, §16: branch `tools-cpp`); the L2-L4 leftovers (2026-12-03, §17: branch `inputs`, API 6); fuzzing (2026-12-03, §18: branch `fuzz`, `docs/fuzzing.md`);
agreed with the zynthian-ui session
"electra-engine" (which built M1, M2, M4, M5: `docs/zynthian-page-model.md` §11-§13). Decided by
the owner in this session: go for the in-process integration instead of hardening the
process-and-UDP interface; keep Qt (zynthian and the library use the same Qt); Lua widgets
(Custom controls with paint callbacks) must render as cells of zynthian's control grid.

## 1. Why

Today (M3/M4) each Electra One source is an Anton process: one per source processor, driven over
the UDP control port, with lanes as UDP datagrams and SysEx through a separate JACK bridge
(the control port's `vmidi` cuts messages at 21000 bytes). zynthian already runs its own native
parts as ctypes libraries inside its process, each with its own JACK client (`lib_zyncore`,
zynseq, zynmixer: zynthian-ui `docs/architecture.md` §1.2). An Anton library in that style:
- removes the control port, the SysEx bridge and the datagram limits (page view, values, state,
  load and lanes become direct calls);
- reads lanes from a lock-free ring at the modulation manager's 100 Hz tick (no Python callbacks
  from the firmware thread, no GIL contention), the way `zynmidi_read` reads the UI queue;
- runs **several sources in one runtime**: the firmware is a single instance (globals), but the
  per-preset contexts already keep up to 16 presets live at once (`docs/per-preset-contexts.md`,
  `docs/pinning-performance-plan.md`); each source becomes a pinned context;
- lets zynthian render a source's **Lua widgets** (Custom controls) directly into its grid cells
  (§5), which is awkward across processes.

## 2. The cost and how to contain it

| Risk | Containment |
| --- | --- |
| No crash isolation: a firmware bug or a memory error takes the zynthian UI process down | **library only** in zynthian (owner, 2026-12-02: no automatic fallback, see §8 answer 2); ASan/UBSan/TSan runs of the library's test harness; Lua errors are already caught (pcall) and logged; the SysEx/JSON entry points fuzzed before release (§18, `docs/fuzzing.md`) |
| The host build wraps `malloc`/`free` (`CMakeLists.txt:153`, RAM model and zeroing) | the library is built without the wrap (`ZERO_MALLOC=OFF`, RAM model `unlimited`) |
| Symbol clashes (Arduino names `millis`, `micros`, the firmware's own Lua 5.4) | `-fvisibility=hidden`, a version script exporting only `anton_*`; Lua linked statically into the library with hidden symbols |
| One `QGuiApplication` per process | the library never creates one and never sets `QT_QPA_PLATFORM`; it uses zynthian's (`QCoreApplication::instance()`); without one (standalone tests) it creates an offscreen one as the emulator does now |
| Exit: the host ends with `_exit` | `anton_destroy` stops the firmware thread and JACK clients; full teardown of the firmware's static state is not attempted (one runtime per process, created once, kept until zynthian exits); sources come and go as contexts |
| Debugging inside zynthian is harder | the standalone `anton` stays, as a thin front end over the same core |

## 3. Architecture

```
zynthian UI process
 ├─ zyngine/zynthian_engine_electra.py (M4)   backend "library" (default later) | "process" (today)
 │     │ ctypes
 │     ▼
 ├─ libanton.so  (C API anton_*, hidden symbols)
 │     ├─ firmware thread: the firmware's loop, all contexts (one per source), timers, Lua
 │     ├─ command queue → firmware thread; replies by condition variable (sync calls)
 │     ├─ JACK: one client per source ("electra-NN", MIDI out = that context's output),
 │     │        transport from zynseq (timebase master) into the transport shims
 │     ├─ rings: lanes, value events, page-view changes (read by zynthian's ticks)
 │     └─ Lua widgets: paint callbacks recorded as display lists (§5)
 └─ Qt UI: the Grid layout; Lua widget cells show the painted buffers
```

- The **core** is the host build minus `host/linux/main.cpp`, the window front end and the
  control port: `host/bsp`, `host/ra8876` (display memory still needed by the firmware; 1×, no
  hi-res canvases), `host/storage`, `host/input` (unused inputs stay null), the firmware.
- **Card and state:** one instance directory for the runtime (`anton_create`'s `dir`), contexts in
  slots of its card; the engine maps source processors to slots.
- **MIDI per source:** a JACK client per context, so zynthian's chain routing connects each
  source like any engine (one jackname per processor, as M4 does now). The firmware's output is
  tagged by context (`Midi::PresetScope` knows the owner preset); each context's messages go
  to its client's `midi_out`, filtered as `--jack-out` does now (default DIN 1, M4). MIDI in
  (from the chain) fans out to the contexts as today.
- **Transport:** one, for the runtime, as M3 built it (JACK transport → Start/Continue/Clock/
  Stop on the clock port; tempo to `getTempo`/`getBpm`). The two M4 requests belong here:
  Song Position + Continue for a context whose `onReady` runs while rolling, and a clock that
  keeps running when the master's tick stalls (interpolate from frames).

## 4. The C API (draft)

All calls are thread-safe (they queue to the firmware thread); "sync" ones wait for the reply.
Strings are UTF-8; JSON results are returned in caller-freed buffers (`anton_free`).

```c
typedef struct anton_runtime anton_runtime;

typedef struct {
    const char *dir;          /* instance directory (card, EEPROM) */
    int transport;            /* ANTON_TRANSPORT_JACK | _INTERNAL | _MIDI */
    int lane_rate;            /* Hz, default 200 */
    const char *model;        /* "mk2" */
} anton_options;

anton_runtime *anton_create(const anton_options *);          /* starts the firmware thread; sync until booted */
void        anton_destroy(anton_runtime *);
const char *anton_version(void);

/* sources = contexts */
int  anton_source_load(anton_runtime *, int slot, const char *epr_path, const char *lua_path,
                    const char *jackname, int jack_out);   /* pinned; creates its JACK client */
int  anton_source_unload(anton_runtime *, int slot);
int  anton_source_foreground(anton_runtime *, int slot);   /* which context page views/events speak of */

/* the page view and input (02 52 / 14 53 / 14 55 / 14 56 semantics, docs/surface-link.md §6c) */
char *anton_page_view(anton_runtime *, int slot, int page);           /* JSON, anton_free */
int   anton_set_value(anton_runtime *, int slot, int control, const char *value_id, double display_value);
int   anton_step_value(anton_runtime *, int slot, int control, const char *value_id, int steps);
int   anton_turn_pot(anton_runtime *, int slot, int pot, int delta, int fine);
int   anton_touch_pot(anton_runtime *, int slot, int pot, int on);
int   anton_set_active_value(anton_runtime *, int slot, int control, const char *value_id);

/* events and lanes (rings; non-blocking; return the number read) */
typedef struct { int slot, control; char value_id[24]; double value; int midi_value;
                 int origin; char text[24]; } anton_value_event;
typedef struct { int slot; char name[32]; float value; } anton_lane_sample;
typedef struct { int slot, page, kind; } anton_view_event;      /* page view changed, page switched */
int anton_read_values(anton_runtime *, anton_value_event *, int max);
int anton_read_lanes(anton_runtime *, anton_lane_sample *, int max); /* latest per lane since last read */
int anton_read_view(anton_runtime *, anton_view_event *, int max);
char *anton_lanes(anton_runtime *, int slot);                     /* JSON: names, observed ranges */

/* state */
int anton_state_get(anton_runtime *, int slot, const char *path);  /* the electra-state JSON (M3) */
int anton_state_set(anton_runtime *, int slot, const char *path);

/* Lua widgets (§5) */
int anton_request_paint(anton_runtime *, int slot, int control);     /* async; "frame ready" view event */
int anton_widget_frame(anton_runtime *, int slot, int control,         /* the latest display list (§5) */
                    const void **ops, int *len, uint32_t *generation);
int anton_touch_control(anton_runtime *, int slot, int control, int event, float x, float y, int id);
int anton_pot_control(anton_runtime *, int slot, int control, int event, int delta);
```

A thin Python wrapper (`zynlibs/anton/anton.py`, like `zynseq.py`) loads it with
ctypes. The engine reads the rings on its existing ticks (value events → zctrls, lanes →
`ModulationSource.push`, view events → regenerate controllers).

## 5. Lua widgets in zynthian's grid

Custom controls draw through a Lua paint callback (`control:setPaintCallback`,
`apps/controller/src/Lua/luaControl.cpp:183`; run by `CustomControl::runPaintCallback`,
`Components/CustomControl.cpp:138-159`) using `graphics.*` (`src/Lua/luaGraphics.cpp`): rects,
round rects, lines, arcs, circles, triangles, text with fonts and alignments.

- **The core records, it doesn't rasterise (no Qt in the core).** `anton_request_paint` runs the
  control's paint callback on the firmware thread against a *recording* `graphics` backend:
  each call (`drawPixel`, `drawLine`, `draw/fillRect`, `draw/fillRoundRect`,
  `draw/fillTriangle`, `draw/fillCircle`, `draw/fillEllipse`, `fillCurve`, `drawArc`, `print`;
  colours resolved from `setColor`/`setBackgroundColor`/`rgb`/`blend`/`dim`) becomes an op in a
  per-widget **display list**, in the control's logical coordinates (its Electra One bounds). When
  the callback returns, the list is swapped into a double buffer with a generation number and a
  "frame ready" view event is queued. `getTextWidth`/`getTextHeight` are answered from the
  the Electra One's own font metrics, so a script's layout matches the device.
- **Format:** a compact binary op list (opcode, ARGB colour, float coordinates, a string table
  for `print` with face/size/alignment), versioned, documented in `docs/` and read with
  `anton_widget_frame` (the pointer stays valid until the next call for that widget). A JSON dump
  for tests. A cap per frame (e.g. 4096 ops): a script that exceeds it (per-pixel drawing) gets a
  single 1× bitmap op for that frame instead.
- **Replay in a native QML item (`AntonWidget`, C++)**, a `QQuickPaintedItem` registered as a
  QML type and loaded into zynthian's PySide app. It replays the list with QPainter at the
  cell's size and device pixel ratio (sharp at any size; re-scaling needs no Lua run), without
  per-op Python cost. It is built against **PySide's Qt**: the dynamic linker matches by soname,
  so the item's `libQt6*.so.6` resolve to the copies PySide already loaded (the wheel's on
  ZynthianOS, the system's on Nura); building against distribution Qt 6 headers works as long
  as that Qt is not newer than PySide's (Qt 6 keeps its public ABI upward compatible). To be
  verified on a ZynthianOS image in L3.
- **Fallbacks:** if the item can't be loaded, a small Python replayer (`anton.py`) draws
  the same list with PySide's QPainter into the cell's image; a Tk replayer is possible later.
  Lua never runs on zynthian's UI thread in any of them.
- **Repaint:** the core marks a widget dirty when its values change or its callback calls
  `repaint()`; only dirty widgets with a visible cell are re-recorded, at most at the display
  rate.
- **Input:** touches on the cell → `anton_touch_control` → the control's `setTouchCallback`
  (DOWN/MOVE/UP, CLICK, DOUBLECLICK, with cell coordinates mapped back to the control's);
  encoder turns on the cell → `anton_pot_control` → `setPotCallback`/`setPotTouchCallback`.
  Euclidean's and Cartesian's step grids then work as zynthian cells.
- **On zynthian's side:** a cell kind "lua widget" in the Grid layout (`ElectraModel` gets
  it from the page view: a Custom control with a paint callback, its bounds giving the span),
  showing an `AntonWidget`, forwarding touches and the encoder row.
- The same display lists can later paint Custom controls sharply in the standalone `anton`'s
  hi-res mode instead of upscaling the 1× drawing.

## 6. Steps

| Step | What | Where | Done when |
| --- | --- | --- | --- |
| L1 | `libanton.so`: the core as a library, the C API of §4 except widgets, one source; build hygiene of §2; a Python ctypes wrapper and test harness (load Send LFO, read lanes, page view, set value, state round trip); the standalone emulator rebuilt on the same core | anton-ctrl | the harness passes plain, ASan, TSan; the existing test suites pass on the standalone build |
| L2 | several sources in one runtime: contexts per slot, a JACK client per source, MIDI output per context, transport shared; the two transport requests (rolling `onReady`, stalled tick) | anton-ctrl | Euclidean and Send LFO as two sources in one runtime, each on its own JACK client, both following zynseq's transport |
| L3 | Lua widgets: the recording `graphics` backend and display-list format, `anton_request_paint`/`anton_widget_frame`, touch and pot input, dirty tracking; the `AntonWidget` QML item (C++) and the Python fallback replayer; the soname check on a ZynthianOS image | anton-ctrl | Euclidean's grid replayed into a 300×120 item at DPR 2 matches the hi-res render; a touch toggles a step; the item loads in PySide from the wheel and from system Qt |
| L4 | the zynthian engine on the library (library only; the process backend only as a manual comparison setting until L4 passes, then removed), Lua widget cells in the Grid layout | zynthian-ui (electra-engine) | M4's three checks pass on the library backend; Euclidean's grid is a touchable cell |

L1-L3 here, L4 on zynthian's side; L1's API is reviewed by electra-engine before L2.

## 7. Open points (for electra-engine)

1. One JACK client per source inside the library (proposed, keeps zynthian's routing per
   processor), or one client with a port per source (does autoconnect's `get_ports(jackname)[0]`
   allow a port-name selector?).
2. The engine's switch: a config option, per processor, or automatic fallback to the process
   backend when the library fails to load.
3. Where the library lives on the device (`zynlibs/anton/` built from anton-ctrl, or a
   package), and how it's built for the image (Alpine: `cmake samurai g++ zlib-dev alsa-lib-dev
   pipewire-jack-dev qt6-qtbase-dev`).
4. The Lua widget cell's size and the encoder row: one widget may span several cells (a step
   grid); how `ElectraModel` places a spanning widget.
5. Value events' text (`text`) length and the rings' sizes.

## 8. Review changes (electra-engine, 2026-12-02)

These supersede the sections above where they differ. With them, electra-engine agrees to the
API shape; L1 can start. Their L4 can start on the library backend after L2 and needs L3 for
the widget cells.

**A. No Qt in the core.** Two libraries:
- `libanton.so` **without Qt**: runtime, MIDI, transport, lanes, values, state; the 1×
  display memory the firmware needs (`host/ra8876`) works without Qt, as the headless build shows;
- ~~`libanton-paint.so`~~ (superseded, see §5): the core records Lua drawing as display
  lists; a native QML item `AntonWidget` (C++, built against PySide's Qt, matched by soname)
  replays them, with a Python replayer as fallback. Upstream's Tk UI has no Qt. Two Qt copies in
  one process must never happen.

**B. No waiting on the UI thread.**
- Every sync call takes `timeout_ms` and returns `ANTON_EBUSY`/`ANTON_ETIMEDOUT`; the engine calls
  them from worker threads where possible.
- Painting is asynchronous: `anton_request_paint(rt, slot, control)`, a library-owned double
  buffer of display lists per widget read with `anton_widget_frame(rt, slot, control, &ops, &len,
  &generation)`, and a view event "frame ready" (§5: the size is the replayer's business).
- No callbacks into Python: rings only (ctypes releases the GIL during calls).

**C. MIDI in per source.** Each source's JACK client's `Port 1 in` feeds **only its own
context**, not all contexts.

**D. API details.**
- `anton_api_version()` (int) for the wrapper's check.
- Negative error codes; `anton_last_error(rt, buf, len)`.
- `anton_stats(rt)` (JSON): ring overflows, firmware thread load, JACK xruns.
- An **overflow flag per ring**: on overflow the engine re-reads page views instead of trusting
  events.
- `anton_pages(rt, slot)`: page ids, names, visibility in one call.
- A view event **"controls changed"** (Lua changed names, visibility or ranges after the load),
  so the engine regenerates its zctrls (M4's open point).
- Lane samples carry a sequence number; `anton_read_lanes` stays latest-per-lane.
- **Log lines** into a ring (`anton_read_log`) or a file in the instance directory; nothing on
  stderr.
- `anton_create` may take a while: the engine creates the runtime once, lazily, on a worker thread
  when the first EL processor is added.

**§7 answers.**
1. One JACK client per source (autoconnect and chain routing address processors by client
   name; `get_ports(jackname)` is a regex, `[0]`); zero-padded jacknames `electra-NN`.
2. ~~One process-wide setting with automatic fallback to `process`~~. **Superseded by the owner
   (2026-12-02): library only.** The automatic fallback would have meant two engine code paths
   for every feature (widget cells included), live migration of running sources on `ANTON_EDEAD`
   and snapshots compatible across backends, while not catching the failure that matters (a
   crash inside the library takes zynthian down before any fallback runs). Instead:
   - the engine uses the library only; a load failure, an API mismatch or `anton_create` failing
     shows "Anton engine unavailable" with the reason (log line and UI notice); `ANTON_EDEAD`
     shows "Anton runtime stopped, restart the UI" (one runtime per process: only a restart brings it back). No migration;
   - the process backend stays only as a manual comparison setting while L4 is proven, then is
     removed from the engine (the standalone `anton` keeps the process route for debugging and
     the existing tests);
   - crash isolation is replaced by sanitizer and fuzz runs before release.
3. A nura-builds package `anton-ctrl` built from this repository: `/usr/lib/libanton.so.1`
   (the `AntonWidget` QML module beside it), the standalone `/usr/bin/anton` and its `tools/`, bundled presets in the
   system bank `<zynthian-data>/presets/electra`; zynthian-ui carries only
   `zynlibs/anton/anton.py`. Alpine: `cmake samurai g++ zlib-dev alsa-lib-dev
   pipewire-jack-dev`, `qt6-qtbase-dev qt6-qtdeclarative-dev` only for `AntonWidget`.
4. Spanning widgets: ElectraModel adds row spans to its column spans; a Custom control's Electra One
   bounds map to (columns, rows) of the grid (mk2: about width/170, height/100, rounded, at
   least 1×1); the packer treats a widget as its own section starting a row; the widget gets the
   encoders of the columns it spans in the active row (`anton_pot_control` with that index);
   touches in the control's logical coordinates. **The page view JSON gains each control's
   bounds (x, y, w, h in Electra One pixels) and a `custom`/`hasPaint` flag.**
5. Sizes: `value_id[32]`, `text[48]`, lane `name[64]` (unescaped); value-event ring 1024 entries
   per runtime, view-event ring 256, log ring 256 lines × 160 bytes; lanes as a latest-value
   table, up to 64 per runtime; overflow sets the flag.

## 9. Notes for L3 (electra-engine, 2026-12-02)

1. **Loading `AntonWidget`:** a qmldir module with a plugin, loaded by QPluginLoader. Besides
   the soname match, Qt rejects plugins built with a **newer** Qt minor version than the running
   one (older is fine). **Qt 6.12 is the baseline on every target** (owner, via electra-engine):
   Nura has system Qt 6.12, ZynthianOS runs PySide6 6.12 from the PyPI wheels; no 6.8 support.
   Build against Qt 6.12 headers, public API only (QQuickPaintedItem, QPainter). The ZynthianOS
   check confirms the wheel's libraries resolve. The engine detects once that the plugin doesn't load, logs it and uses the Python
   replayer.
2. **Display list format:** a version byte; per-op lengths so replayers skip unknown ops; clip
   and save/restore ops; font sizes in Electra One units; the control's logical width/height in the
   header, so a replayer scales without asking the library.
3. **Colours (optional):** where the Lua code uses the Electra One's named colours, keep them as palette
   indexes rather than baked RGB, so zynthian's replayer can map them to theme tokens later.

## 10. L1 status (2026-12-02)

Branch `l1` (firmware `electra-host-l1`). The reference is `include/anton.h` (the API
in its comments) and README.md "The library"; this is the summary for electra-engine's review
before L2.

**Built:**
- `build/libanton.so` beside `build/anton`, from the same objects: the firmware and
  `host/bsp`, `host/ra8876`, `host/storage`, `host/input`, `host/usbhost` built once,
  position independent, `-fvisibility=hidden`; a version script exports only `anton_*` (31
  functions; `nm -D` shows nothing else); Lua inside, hidden; no Qt (`ldd`: libz, libjack,
  libstdc++, libc). Without the wrapped allocator (`host/bsp/hostmemory.cpp` built per target:
  `HOST_NO_MALLOC_WRAP`, no zeroing, the RAM model "unlimited"). No QGuiApplication, no
  `QT_QPA_PLATFORM`. Nothing on stdout or stderr: a log sink (`hostSetLogSink`) takes the
  firmware's log, the host's lines (`hostLogf`, which replaced the host's `fprintf(stderr)`s)
  and Lua's own writes (`lua_writestring` and friends, `host/hostcompat.h`); in the standalone
  they still go to stderr. A reset the firmware asks for (`CPU_RESTART`) parks the firmware
  thread and answers `ANTON_EDEAD` instead of exec'ing the host process.
- `host/core/runtime.cpp`: the firmware thread both front ends share (`initialise()`, the main
  loop, the idle work, the ready hook, the thread's load); data pipe samples and MIDI output go
  to registered taps (the control port's lane tap and vmidi log; the library's lane table and
  event parser). `host/linux/main.cpp` is the standalone's command line, window and control
  port over it.
- The C API (§4 with §8): `anton_api_version`, `anton_version`, `anton_options_init`, `anton_create`,
  `anton_destroy`, `anton_last_error`, `anton_free`; `anton_source_load`, `anton_source_unload`,
  `anton_source_foreground`; `anton_page_view`, `anton_pages`; `anton_set_value`, `anton_step_value`,
  `anton_reset_value`, `anton_turn_pot`, `anton_touch_pot`, `anton_set_active_value`,
  `anton_step_active_value`; `anton_read_values`, `anton_read_lanes`, `anton_read_view`, `anton_read_log`,
  `anton_lanes`; `anton_state_get`, `anton_state_set`; `anton_stats`; and the L3 calls
  `anton_request_paint`, `anton_widget_frame`, `anton_touch_control`, `anton_pot_control` answering
  `ANTON_ENOTIMPL`. Negative error codes; every waiting call takes `timeout_ms`. Ring sizes as
  §8.5 (values 1024, view 256, log 256 × 160 bytes, lanes 64 with sequence numbers;
  `value_id[32]`, `text[48]`, lane `name[64]` unescaped), each with an overflow flag.
- JACK as M3: one client for the one source, named by `anton_source_load`'s `jackname`, the M3
  ports in the M3 order, JACK transport (`anton_options.transport`, `clock_port`), `jack_out`.
  The client can now be stopped and started again (`jackMidiStop` joins its delivery thread
  and frees its rings) and counts xruns.
- The page view (01 52) gained `"custom"` and `"hasPaint"` per control (`bounds` [x, y, w, h]
  in Electra One pixels was there) and a page argument (`sendPageView(port, pageId)`; for another
  page than the current one `knobs` names no controls). Firmware diff: those two and the
  reply capture in `ReplyWriter` (ANTON_HOST), 38 lines.
- `zynlibs/anton/anton.py` (ctypes, standard library only, zynseq style: a class
  `anton` with the calls as methods, `AntonError` with the code and message, the
  rings read into preallocated arrays) and `tests/anton_test.py`.

**How the calls work:** a call queues a command (a shared_ptr: a timed-out caller leaves it to
finish) that runs on the firmware thread between two main loop passes, never from inside
`delay()`; a load, an unload and a state restore keep a poll that answers when the preset has
run its `onReady` (a load counter per slot in `hostTakeMapRestore`, which the firmware calls at
every load). The surface operations call the delegate directly (`host/bsp/hostsurface.cpp`:
`changeSurfaceValue`, `setActiveValue`, `stepActiveValue`, the PotBroadcaster as 14 53/14 54
do, `switchPreset`); the page view is `sendPageView` with its reply captured instead of sent.
Value and view events are the firmware's own 7E 63, 7E 62, 7E 60 and 7E 61, subscribed at the
boot and taken from the CTRL output by a MIDI output tap (they still also go out of the JACK
client's `CTRL out`). "Controls changed" is a hash of the foreground preset's pages, names,
visibility, bounds, inputs, ranges and overlays, compared ten times a second (so a load, and
Lua's changes on any page, give one).

**Deviations from the plan:**
- JSON calls return an error code and hand the JSON back through `char **json` (not a
  `char *` return), so every failure has a code.
- `timeout_ms` 0 means "queue, do not wait" (for the UI thread); the calls that hand back data
  refuse it. `anton_create` waits `options.timeout_ms`.
- `anton_turn_pot` takes 14 53's flags (`ANTON_POT_FINE`, `ANTON_POT_WITH_TOUCH`) instead of `fine`.
  Added: `anton_reset_value` (14 55's `default`), `anton_step_active_value` (14 56's next/prev),
  `anton_options_init` and `struct_size`, `anton_options.tools_dir` and `log_trace`. View events
  are `{slot, kind, page, arg}` with kinds CHANGED, PAGE_SWITCHED, CONTROLS_CHANGED,
  ROW_CHANGED, SELECTION and FRAME_READY (L3).
- Rings are mutex-protected (short critical sections, never taken by the JACK process thread)
  rather than lock-free: the readers are zynthian's ticks, not real-time code.
- `lane_rate` throttles how often a lane's latest sample is published into the table (as the
  control port's lane tap does), default 200/s.
- The state is per source: `anton_state_get(slot)` writes only that slot's preset;
  `anton_state_set(slot)` restores the state's foreground preset (else its first) into `slot`
  (`tools/state_tool.py restore --slot`, new), so a state saved from one slot comes back in
  another.
- Loads and state restores still run `tools/load_preset.py` / `tools/state_tool.py` with
  python3 (a load on the caller's thread, a restore's files on the firmware thread, as M3):
  the tools directory is found beside the library. Porting them to C++ is open (TODO.md).
- TSan cannot follow Lua's `_setjmp`/`_longjmp` in this environment (the standalone's known
  limit, TODO.md): a TSan build (`-DSANITIZE_THREAD=ON`) now has Lua raise errors with
  `__builtin_setjmp`/`__builtin_longjmp` (`HOST_TSAN_LUA`), which fixes `mk2api.sim` and
  `pipes.sim` under TSan too.

**Tests:** `tests/anton_test.py` (56 checks, 58 with `--jack`: errors, Send LFO's lane and range, the page
view and pages, the value events of set/step/reset/turn, the active value, view events,
stats, the JACK client's ports with `--jack`, state round trips with Send LFO and Euclidean in
the same runtime and into a fresh runtime in a child process, unload, a child's whole life
with nothing on stdout or stderr, the log ring) passes plain, under ASan + UBSan and under
TSan (with and without `--jack`; the only TSan suppressions are pipewire-jack's, as for the
standalone). The standalone on the shared core: `tests/run.sh` 40/40, `tests/engine_test.py`,
`tests/lv2_test.py`, `tests/jack_test.py` pass.

**What L2 needs:**
- Contexts per slot: `anton_source_load` for a second slot pins it (`hostPin`) instead of
  switching; the source record becomes a table; every call's slot selects the context (the
  surface operations and the page view address `presetContexts().find(...)`'s delegate and
  preset instead of the foreground's; `hostsurface.cpp` is written around one function that
  finds the context, `foregroundWithPreset`).
- Value events per context: `ValueEvents` sends only the foreground's (`foregroundMap()`);
  background contexts need their own notes (or a hook at `ParameterMap` level) tagged with
  the context; 7E 62 likewise (`MainWindow` only).
- MIDI per source: the firmware's output tagged by context (`Midi::PresetScope`) to that
  source's JACK client; `Port 1 in` of a source's client into its own context only (§8 C).
  `jackmidi.cpp` is one global client: make it a class, one instance per source; the
  transport stays one (the clock into every context).
- The two transport requests (Song Position + Continue for a context whose `onReady` runs
  while rolling; a clock that keeps running when the master's tick stalls).
- The state per source with several in memory (`stateCollect(onlySlot)` is there; the restore
  must not unpin the other sources, as `stateRestoreBegin` does now).
- Optional: the load and state tools in C++ (no python3 child processes in zynthian's
  process). Done in §16.

## 11. L2 status (2026-12-02)

Branch `l2` (firmware `electra-host-l2`). The reference stays `include/anton.h` (its
comments) and README.md "The library"; this is the summary, with the interface electra-engine
needs for L4.

**Built:**
- **Several sources in one runtime.** The source record is a table of 16 (the firmware's
  `Presets::MaxContexts`; an empty context on screen no longer counts against it). Each
  `anton_source_load(slot, …)` loads the slot as a **pinned context in the background**
  (`hostPin`); the firmware's screen stays on an empty slot (the "park": the highest slot no
  source has) unless `anton_source_foreground(slot)` puts a source on it (-1: back to the park).
  The library keeps no suspended presets (`maxSuspended` 0) and empties the card's presets at
  `anton_create`. Every call's slot selects that source's context: `host/bsp/hostsurface.cpp` no
  longer has `foregroundWithPreset`; each operation finds the slot's context and goes through
  the window (`MainWindow`) when it is on screen, through its model otherwise. The page view
  and the value change are one implementation for both (`Windows/SurfaceView.h`:
  `writeSurfaceView`, `applySurfaceValueChange`, cut out of `MainWindowSurface.cpp`); a
  background source's page, control set (its `BackgroundDelegate`'s), knobs (the first shown
  control of the page and set with an input on the knob) and active values (kept per control in
  the host) stand in for the window's.
- **Events per context.** `ValueEvents` keys its slots by context and, with
  `setAllContexts` (the library), notes every context's map changes; each 7E 63 is sent for
  its context. View events: the screen's source's from the window (7E 60-7E 62, slot = the
  slot on screen); the background sources' `CHANGED`/`PAGE_SWITCHED` from a hash of their page
  views (structure, page, control set, colours, variants, active values) and every source's
  `CONTROLS_CHANGED` from its structure hash, both polled ten times a second per slot.
- **MIDI per source.** The firmware tags what it sends with the context it is sent for
  (`src/Midi/MidiOwner.h`, `midiOwnerTag`): `lua_pcall` sets it from the state's context
  (`lapi.c` under `ANTON_HOST`, so every script send, callback and coroutine counts), and so
  do a map's change (its MIDI out), a context's clock tick, its held `midi.at` messages, its
  teardown's note-offs, its value events; the output queue keeps the tag per message
  (`MidiMessageTransport::tag`). The host stores the tag beside each byte as it is written
  (the USB device's packets, `host/bsp/usb/usb_host.c` through a hook after `usb_midi.c`'s
  store; the UARTs' rings) and hands every assembled message to the sinks with it
  (`hostMidiOutputOwner`). The library's output tap sends it to that source's client only
  (midi_out filtered by `jack_out`, the port outputs as they are); untagged output goes to the
  screen's source's client. `host/linux/jackmidi.cpp` is a class (`JackMidiClient`), one per
  source, M3's ports in M3's order, the exact `jackname`; the standalone keeps one through the
  old functions. Input: a source's client tags what comes in with its slot
  (`hostMidiInTagged`, `host/bsp/hostmiditag.cpp`); the firmware's MIDI interrupt takes the
  tagged messages into its incoming queue (`hostReadTaggedMidi` in `readMidi`, routed as the
  board's would be) and `processMidi` lets each reach only its context (`midiInTarget`:
  `handleIncomingMidiMessage`, the `midi.onX` and transport dispatchers, the note triggers
  check `midiInReaches`). The JACK process threads take no lock and allocate nothing, as in
  M3.
- **SysEx and CTRL in (chosen):** SysEx arriving on a source's inputs goes the board's own way,
  untagged: every running context hears it (patch responses are matched by device and header
  anyway). CTRL in is not read at all: the SysEx API acts on the whole runtime (preset
  switches, uploads, the screen's surface) and the calls replace it.
- **The transport:** one follower for the runtime, in the process callback of one client that
  follows the transport (the first; handed to another when it stops, its state carried
  through an atomic hand-over). Its Start, Stop, Continue, Song Position and clock reach every
  context (tag 0). The two M4 requests:
  - **join:** a source whose `onReady` runs while the transport rolls (a load, a state
    restore; any reload) gets Song Position and Continue tagged for its context alone, just
    before the clock of the next sixteenth; nothing for the others, no relocation
    (`jackTransportJoin`, requested by the library when a source's load count grows and it has
    run its onReady);
  - **stalled tick:** when the timebase master's BBT does not move from one cycle to the next
    while rolling, the position is the last BBT plus the frames since at the tempo, until the
    BBT moves and the follower locks onto it again. A tick of 0 says nothing about where in
    the beat the transport is: the phase comes from the frames at the tempo when they fall
    inside the beat the BBT names (a constant tempo since frame 0), else the beat's start (one
    relocation at the next beat then).
- **Per-source state:** `anton_state_get(slot)` writes that context's preset only (the document is
  made on the firmware thread and written on the caller's). `anton_state_set(slot)` writes the
  state's files into a staging card on the caller's thread (`tools/state_tool.py restore
  --slot`), then on the firmware thread ends the slot's old context, moves the files in, asks
  for the values at the load and pins the slot; after its onReady the values are set once more.
  Nothing else is unpinned, switched or reloaded. Loads stage their files the same way.
- **The python3 children:** `runTool` is the only child path (load and state); it spawns with
  `posix_spawnp` (no fork anywhere), stdin from /dev/null, its pipes `O_CLOEXEC`, and closes
  every other descriptor in the child: `POSIX_SPAWN_CLOEXEC_DEFAULT` where defined, else
  glibc's `posix_spawn_file_actions_addclosefrom_np(3)` (2.34 on), else a python prelude that
  closes them before the tool (musl); the signal mask is cleared. Each child's pid, exit status
  or signal, time and up to 40 lines of stderr go to the log ring.
- **Short critical sections:** the rings and the lane table are locked only to copy an entry
  in or out; `anton_lanes` copies the table and lets go before it builds its JSON; the tagged
  input ring is copied out in one batch.

**API changes:** `ANTON_API_VERSION` 2. No call added or removed. `anton_source_foreground` takes -1
(the park). `anton_state_get` refuses `timeout_ms` 0 (it writes the file on the caller's
thread). Value events and view events carry every source's slot. `anton_stats` gained
`firmware.shownSlot`, `midiIn`, the runtime's `jack` (clients, the follower and its counts:
pulses, starts, stops, continues, relocations, joins, interpolatedCycles, stalls) and per
source `jackOut`, `loaded`, `foreground` and its client's `jack`.

**Deviations from the plan:**
- The firmware's screen is parked on an empty slot rather than showing a source: every source
  is a background context, the same for each; `anton_source_foreground` still exists for the
  window's own events and the screen's Lua (L3 may want it).
- Value events of every context come from the firmware (per-context `ValueEvents`, tagged), view
  events of the background contexts from polled hashes (no 7E 62 from `BackgroundDelegate`).
- MIDI in is delivered to the firmware as tagged messages into its incoming queue, not as bytes
  into the board's ports; SysEx stays untagged (above).
- A background source's knob turn steps its value as `anton_step_value` does (no pot acceleration,
  no touch callbacks: those are the window's).
- The restore order changed: the slot's old preset ends before the state's files are moved in,
  so its `onExit` persist cannot overwrite the restored data (L1 restored over it; L1's test
  relied on that to get Euclidean's pattern data into the state, the test now reloads it).
- The python3 children stay (load and state); porting them is still open (done since, §16).

**Tests:** `tests/anton_test.py` (89 checks; 114 with `--jack`): L1's, plus Euclidean and
Send LFO as two sources in one runtime (each on its own JACK client with M3's ports), per-slot
page views, pages, knobs, lanes, value events and view events without crosstalk, per-slot state
with the other source undisturbed (its value kept, still loaded, still on its client), unloading
one leaving the other running; with `--jack` the engine fixture in three slots: each source's
MIDI output only on its own client, CC into one client reaching only its context, two sources
following the shared transport (Start once each, their quarter notes on their own clients,
0.5 s apart within 3 ms, in phase), a third loaded while rolling getting Continue (note 102)
alone and playing in phase on the others' bars (one join, no relocation), a timebase master
whose tick stalls (`build/jacktest --stall`) followed without relocation; the children (a
child runtime with wrapper tools: every child path ran, each a direct child, no descriptor
beyond 0-2 though the parent held an inheritable one and JACK's, each exit status and the
failing one's stderr in the log). Plain, ASan + UBSan and TSan, with and without `--jack`
(results in the L2 commit message). The standalone on the changed core: `tests/run.sh` 40/40,
`tests/engine_test.py`, `tests/lv2_test.py`, `tests/jack_test.py` pass.

**The interface for electra-engine (L4):**
- *Call sequence:* `anton_create` once (worker thread; `transport` JACK, `clock_port` as M4),
  then per EL processor `anton_source_load(slot, preset, NULL, jackname, jack_out, timeout)`
  (worker thread: it runs python3 and waits for `onReady`); after a zynthian state load,
  `anton_state_set(slot, file)` into the same slot (it keeps the slot's client); to save,
  `anton_state_get(slot, file)`; removing the processor, `anton_source_unload(slot)`. Page views,
  pages, input, lanes per slot from any thread; the rings from the ticks. `anton_destroy` at exit.
  Loads, unloads and restores do not overlap (`ANTON_EBUSY`, any slot): serialize them on one
  worker.
- *Slots and jacknames:* a slot is the engine's choice, 0-71, one source each; up to 16
  sources. The jackname is the client's exact name (`electra-NN`), unique among the sources
  (`ANTON_EJACK` otherwise, or when JACK has it); `NULL` gives a source without MIDI. Loading into
  a source's slot replaces it (same name and `jack_out`: the client stays, connections too).
  Slots and lanes are 0-based; the electra-state JSON's `slot` is 1-based (as M3).
- *Events:* `anton_read_values`: every source's value changes, `slot` = the source's (no event of
  a slot without a source). `anton_read_view`: per slot `CONTROLS_CHANGED` (regenerate the zctrls;
  one after every load), `CHANGED`/`PAGE_SWITCHED` (re-read the page view; for sources off
  screen within 100 ms of the change), `ROW_CHANGED`/`SELECTION` only for the source on screen
  (none while the screen is parked). Overflow of a ring: re-read page views. `anton_read_lanes`:
  `slot` = the sender's; a source's lanes leave the table when it is unloaded.
- *MIDI:* chain routing connects each client like an engine (first output `midi_out`, first
  input `Port 1 in`); what a source's input gets is that source's alone; its outputs carry
  only its own messages. The JACK transport is followed once for all sources; a source loaded
  or restored while zynseq plays joins at the next sixteenth.
- *Threading:* every call is thread-safe; waiting calls take `timeout_ms` (0: queue, except
  the calls that hand back data and `anton_state_get`); `anton_source_load`/`anton_state_set` write
  their files on the calling thread even with 0 (python3 children then, a few milliseconds
  in-process since §16) and then wait for `onReady`, so never call them on the UI thread.
  Nothing calls back; the rings are non-blocking; ctypes releases the GIL during calls.

**Open (L2 leftovers, TODO.md):** SysEx in untagged; `schedule.whenNotes`' held notes shared
across contexts; a preset load blocks the firmware thread while it parses and runs its main
chunk (the other sources' clocks wait: within ±3 ms here, to be measured on a Pi); the
stalled-tick phase at a roll's start needs a constant tempo since frame 0; the tools in C++.

**What L3 needs from L2:** paint callbacks per context (`ContextState::callbacks` has them
for background contexts; the recording `graphics` backend must not need the window), the
widget's bounds from the page view (there), `anton_touch_control`/`anton_pot_control` routed to the
slot's context like the surface calls (`hostsurface.cpp`'s pattern), and a `FRAME_READY` view
event with the slot (the view ring takes it).

## 12. L3 status (2026-12-02)

Branch `l3` (firmware `electra-host-l3`). The references: `include/anton.h` ("Lua
widgets"), `docs/display-list.md` (the format), README.md "The library"; this is the
summary, with what electra-engine needs for L4's widget cells.

**Built:**
- **The recording `graphics` backend, in the core (no Qt).** The firmware's `graphics.*`
  calls check a recorder hook after their argument checks (`src/Lua/luaGraphics.h`:
  `LuaGraphicsRecorder`, `luaGraphicsRecorder`, under `ANTON_HOST`); with one installed they
  go to it with the script's own arguments and are allowed outside a `LuaGraphicsScope`.
  `host/bsp/hostwidgets.cpp` runs a control's paint callback (`runPaintCallback`, in its own
  context's Lua state: any slot, on screen or in the background, through
  `ContextState::callbacks`) with its recorder installed and writes the calls as a display
  list in the control's logical coordinates: every call of the API (setColor,
  setBackgroundColor, drawPixel, drawLine, draw/fillRect, draw/fillRoundRect,
  draw/fillTriangle, draw/fillCircle, draw/fillEllipse, fillCurve, drawArc, print);
  `getTextWidth`/`getTextHeight` are the firmware's own (its font tables), and each print op
  carries the firmware's layout of the text (every glyph's pen, the baseline, the vector face
  standing for the Electra One's), so a replayer puts every glyph where the unit does. The
  recording is published into the widget's double buffer (a `shared_ptr` the firmware thread
  replaces, never changes) with the next generation and a `ANTON_VIEW_FRAME_READY` (slot, the
  control's page, arg the control). `anton_widget_frame` hands out the newest without a copy,
  valid until the caller's next call for that widget.
- **Dirty tracking and the visible set.** `anton_widget_watch(slot, control, on)`: a watched
  widget is recorded at once and then whenever it is dirty, at most `anton_options.widget_rate`
  (30) times a second; dirty: a value event of the control (7E 63, so MIDI, Lua, the calls) or
  `control:repaint()` from its script (a firmware hook in `luaControl.cpp`, for a control of
  any context, with or without a component). Unwatched widgets are recorded only by
  `anton_request_paint`. A reload of the slot keeps the watch (and records again); an unload
  drops the slot's widgets and frames.
- **The op cap.** A paint with more drawing calls than `anton_options.widget_op_cap` (4096) is
  rasterised by the firmware's own 1x renderer instead: the recorded calls replayed through
  `Hardware::screen` onto an off-screen canvas of the display memory (`SDRAM_PAGE_8`, which
  only the display benchmark uses), the window's canvas, active window and colours put back
  afterwards, nothing forwarded to a hi-res display; the frame is one `BITMAP` op (ARGB32) of
  the control's area. The arc's drawing is `luaGraphicsDrawArc` now, shared by the Lua call
  and the rasteriser.
- **The format** (`docs/display-list.md`): a 16-byte header (magic, version 1, the
  control's logical width and height, the op count, flags BITMAP/TRUNCATED), ops with an 8-byte
  head (opcode, flags, payload length; replayers skip unknown opcodes by their length),
  little-endian, floats for coordinates; SAVE/RESTORE/CLIP_RECT; colours as ARGB plus a
  palette index (the Electra One's six named colours, the control's background); text with the Electra One's
  face, size, spacing and alignment, inline UTF-8 and the pens. JSON dump:
  `anton_widget.to_json`.
- **Input.** `anton_touch_control(slot, control, event, x, y, id)` to the control's touch callback
  (DOWN 1, MOVE 2, UP 3, LONG_HOLD 4, CLICK 5, DOUBLECLICK 6, as the mk2 API's constants; x, y
  the control's coordinates rounded to integers; touchDownX/Y from that touch's DOWN), and
  `anton_pot_control(slot, control, pot, event, delta)` to its pot callback (a turn) or its pot
  touch callback (CustomControl's rule: a touch callback takes the touches when there is one);
  both in the slot's context, as commands like the surface calls (`luaHooks` gained variants
  that take the event's fields instead of the window's events).
- **`AntonWidget`**, a qmldir module with a plugin (`build/qml/AntonWidget`,
  `-DWIDGET=ON`, the default when Qt 6.12 Quick is found; `find_package(Qt6 6.12)`):
  a `QQuickPaintedItem` (`host/widget/AntonWidget.cpp`, the replayer in
  `AntonReplay.cpp`), public Qt API only, linked `--as-needed` (NEEDED: libQt6Quick,
  libQt6Gui, libQt6Qml, libQt6Core .so.6 and the C++ runtime; no libanton, no Lua; the
  only versioned symbol beyond `Qt_6` is `qt_version_tag@Qt_6.12`). Properties `frame`
  (QByteArray), `generation`, `theme` (palette index -> colour), `preserveAspect`; read-only
  `logicalWidth`/`logicalHeight`, `valid`, `opCount`, `unknownOps`; `toLogical(x, y)`; the
  signal `touched(event, x, y, id)` in logical coordinates (Down, Move, Up, then Click after a
  tap - released within 500 ms, moved under 12 pixels - or DoubleClick for a double tap's
  second). It draws at the item's size and device pixel ratio, the logical size stretched to
  the item (or uniformly, `preserveAspect`).
- **The Python replayer and decoder** (`zynlibs/anton/anton_widget.py`): `decode`
  (standard library; unknown ops kept as "unknown"), `to_json`, `paint(painter, data, rect,
  palette)` and `render(data, w, h, dpr)` with PySide6's QPainter, the same drawing call for
  call. The wrapper gained `request_paint`, `widget_watch`, `widget_frame` (bytes and
  generation), `touch_control`, `pot_control` and the options `widget_op_cap`, `widget_rate`.

**API changes:** `ANTON_API_VERSION` 3. `anton_options` gained `widget_op_cap` and `widget_rate`
(at the end; an older `struct_size` keeps the defaults). New: `anton_widget_watch`;
`ANTON_TOUCH_*`, `ANTON_POT_TOUCH_DOWN`/`_CHANGE`/`_TOUCH_UP`. Changed from the L1 draft (which
answered `ANTON_ENOTIMPL`): `anton_request_paint`, `anton_touch_control` and `anton_pot_control` take
`timeout_ms` like every call that queues (0: queued), and `anton_pot_control` names the knob
(`pot` 1-12, one of the control's inputs: the event's `id` and `valueId` come from it).
`anton_stats` gained `"widgets":{"watched","frames","bitmaps","largestOps"}`.

**Deviations from the plan:**
- `anton_pot_control` takes the pot (the plan's signature had none, but the callback's event
  names the knob and its value; Euclidean's quick knobs need it).
- The text of a frame is laid out by the firmware (pens per glyph) rather than handed to the
  replayer's font metrics; the string is inline (no string table: one op, one string).
- The palette index comes from the colour's value (the Lua globals are plain numbers).
- The op cap counts drawing calls (colour calls are free); a paint is recorded completely (up to
  2^20 calls, then TRUNCATED) and then either written or rasterised, so the script runs once per
  frame.
- `AntonWidget` takes the frame as bytes (a copy into a QByteArray: tens of kilobytes at
  most, a bitmap 4 bytes a pixel) rather than a pointer handoff: Python can hand
  `anton_widget_frame`'s pointer to nothing safer, and the item keeps its copy across the
  library's next frame. Its palette property is `theme` (QQuickItem has a `palette`).
- The library makes no touch gestures: the caller sends CLICK/DOUBLECLICK after the UP, as the
  unit's touch layer does; the item emits them so.
- The widget's frame starts with `CLEAR` in the control's background and white as the colour;
  the unit's active-control underline (`ControlComponent::paint`) is not part of it.

**Tests:**
- `tests/anton_test.py` (135 checks; 160 with `--jack`): the widget fixture
  (`tests/fixtures/widgets`: PIXELS draws 5000 pixels, PAD has touch, pot and pot touch
  callbacks and paints what they heard, PLAIN has no paint callback) and Euclidean as two
  sources: page view flags; errors (no paint/touch/knob callback, no control, a knob that is not
  an input, bad arguments, no source); a recorded frame (version, size, generation 1, CLEAR with
  the BACKGROUND index, ARGB and palette indexes, text laid out with the firmware's widths);
  FRAME_READY; the op cap (one 146 x 90 bitmap, its pixels from the 1x renderer); the visible
  set (recorded at once, DOWN at (30.4, 40.6) reaching the callback as (30, 41), MOVE/UP/CLICK
  with touchDown kept, the CLICK toggling a value, a pot turn and a pot touch, a value change
  alone re-recording, 61 repaints in 0.25 s giving 1 frame, an unwatched widget left alone);
  an unknown op skipped by the decoder; FRAME_READY with each source's slot; **a touch toggling
  one of Euclidean's steps** (QUICK MODE tapped to STEP, a tap on channel 1's second step: its
  cell gains the mute cross, a new generation) and a tap on the channel's label toggling `en1`
  (a value event of slot 21); the frames gone with the source. Plain, ASan + UBSan and TSan,
  each with and without `--jack`: all ok.
- `tests/widget_test.py` (plain build, in one PySide6 process with the library): the module
  loads (`import AntonWidget`), its NEEDED Qt libraries are sonames only, and the process maps
  one copy of each libQt6, PySide's own: the system's Qt 6.12.1 with PySide6 6.12.0 here, and,
  with `--python`, a venv with the PyPI `PySide6-Essentials` 6.12.0 wheel (its bundled Qt
  6.12.0: the plugin built against 6.12.1 loads, all 12 Qt libraries mapped from the wheel's
  `PySide6/Qt/lib`). Twelve frames - Euclidean's PATTERNS at **300 x 120** and QUICK MODE, the
  gallery's eight custom widgets (every graphics call) at their own size, PIXELS (the bitmap),
  PAD - replayed by the item (an offscreen QQuickView at DPR 2, grabbed) and by the Python
  replayer at DPR 2, compared with each other and with `anton`'s hi-res frame
  (`build/anton --hires 2 --rows marker`, the control cropped at its bounds, smooth-scaled
  where the size differs). Metric: the mean absolute difference per channel (0-255) and the
  share of pixels off by more than 64 in a channel. Item ~ Python: 0.000 / 0 % for all twelve
  (the same QPainter calls). Item ~ hi-res: PATTERNS at 300 x 120 0.61 / 0.36 %, QUICK MODE
  0.49 / 0 %, shapes 0.43, arcs 0.27, text faces 0.07, text sizes 0.04, colours 1.04 (RGB565 in
  `anton`), curves 0.19, wide text 0.03, grid 0.06, PIXELS 0.00, PAD 0.28 (all 0 % off);
  limits 4 / 4 % at the native size, 6 / 6 % scaled. An unknown op skipped by the item
  (`unknownOps` 1, the same picture); clip, save and restore; a theme (BLUE replaced, item and
  Python alike); a mouse click at (150, 60) of the 300 x 120 item giving touched(Down, Up,
  Click) at (490.5, 208.0) of the 981 x 416 control. Images in `tests/build/widgets/`. Also
  all ok with the ASan + UBSan library in the PySide6 process (`LD_PRELOAD` libasan,
  `--lib build-asan/libanton.so`).
- The standalone on the changed core: `tests/run.sh` 40/40, `tests/engine_test.py`,
  `tests/lv2_test.py`, `tests/jack_test.py`; `tests/anton_test.py --jack`.

**What L4 needs to show a widget cell:**
1. From the page view: a control with `"custom": true, "hasPaint": true` is a widget; its
   `bounds` give its logical size (the frame's header has it too) and the grid span (§8.4).
2. Load the module once: `engine.addImportPath(<dir of AntonWidget>)` (the package's
   `/usr/lib/.../qml`, here `build/qml`), and check once that `import AntonWidget` creates an
   item; if not, log it and draw with `anton_widget.render()` into the cell's image.
3. For each widget cell shown: `anton_widget_watch(slot, control, 1)` (worker thread or with a
   timeout; it records the first frame); when the cell goes, `anton_widget_watch(slot, control,
   0)` (or `control` 0 for the whole slot on a page change).
4. On `ANTON_VIEW_FRAME_READY` (slot, page, control) from the view ring at the tick:
   `anton_widget_frame(slot, control)` -> bytes and generation -> the cell's
   `AntonWidget.frame` (and `generation`). Several FRAME_READYs of one widget between two
   ticks need one read. No Lua runs on the UI thread; the call takes a lock and copies a
   pointer.
5. The item's `touched(event, x, y, id)` -> `anton_touch_control(slot, control, event, x, y, id,
   0)` (timeout 0 from the UI thread: queued); the encoders of the columns the widget spans in
   the active row -> `anton_pot_control(slot, control, pot, ANTON_POT_CHANGE, delta, 0)` with the
   `potId` of the control's input for that column (page view `inputs`), and the encoder's
   touch as `ANTON_POT_TOUCH_DOWN`/`_UP`. The callbacks' effects come back as value events and
   new frames.
6. Optional: `theme` for the palette (16 the control's background, 0-5 the Electra One's named
   colours) to zynthian's theme tokens; `preserveAspect` where a cell's shape differs much from
   the control's.

**Open (TODO.md):** the plugin check on a ZynthianOS image (the venv wheel check here is the
same wheel family, on x86_64); text beyond ASCII (the unit draws none; the replayers neither);
the library makes no gestures (CLICK/DOUBLECLICK are the caller's).

## 13. L4 feedback fixes (2026-12-02)

Branch `l2fix` (firmware `electra-host-l2fix`). What electra-engine's first runs of the library
in zynthian's Qt process found, the causes and the fixes. `ANTON_API_VERSION` 4.

**1. The join was a pulse early and a sixteenth off** (a source loaded while the transport
rolls, against an already running one; 3 of 3 runs with Euclidean, −24 to −26 ms at
100 BPM). Two causes, each its own off-by-one:
- *The roll's start, not the join.* A roll that began a fraction of a pulse into the bar was
  sent Start and then the clock from the next pulse (`ceil(position × 24)`): the first Clock
  after Start is the downbeat to a receiver, so every source started then ran one pulse behind
  the transport's grid, and a source that joined later (Song Position + Continue at the exact
  sixteenth) one pulse ahead of it. Now a roll that starts at a bar or less than a pulse or a
  JACK cycle after it is Start followed by the bar's downbeat Clock at once (one late pulse,
  once); a roll elsewhere is Song Position + Continue as before. Reproduced with
  `build/jacktest --master 100 0.2:locate=200` (200 frames into bar 1): −26.0 ms before,
  0.0 ms after.
- *Which sixteenth.* Euclidean ignores Song Position: after Continue it steps its patterns
  from where it stands (step 0 after a load), so a join at an arbitrary sixteenth put it
  `n mod length` steps off the running source. The join is now just before the downbeat
  Clock of the next bar (Song Position of that bar + Continue, for the joining context alone):
  a preset that ignores Song Position plays the same step as the sources that started at a
  bar, for patterns of whole bars; one that reads it gets the bar's position. It waits up to a
  bar (2.4 s at 100 BPM).
- *And meanwhile:* the shared clock no longer reaches a context loaded since the last Start or
  Continue that reached every context, until its join's Continue (firmware: `MidiOwner.h`
  `midiTagTransport` and `midiInWaiting`, released in `processMidi`; the library marks the
  slot at its load). With the longer wait a preset that counts every clock from its load (the
  engine fixture) would otherwise play out of phase until the bar.
- Test (`tests/anton_test.py --jack`, `test_join_euclidean`): Euclidean in two slots at
  100 BPM, channel 1 with 5 pulses in 16 steps (irregular, so a step off shows), the second
  restored (load + `anton_state_set`, CLK SRC external from the state) while rolling, against a
  master 200 frames into the bar and against one whose tick stalls (stock zynseq): every note
  of the joined source within 3 ms of the running source's and the running source's hits
  meanwhile all on the joined source's. Before the fix: −26 .. +126 ms, steps missing. The L2
  transport test now also checks that the joining fixture plays nothing before its Continue.

**2. System SysEx on a source's input stopped the runtime.** `F0 00 21 45 7F 78 F7` into a
source client's `Port 1 in` rebooted it (`ANTON_EDEAD`). The firmware hands every message with
the Electra One's manufacturer id on the USB device ports (Port 1, Port 2) to its SysEx API
(`SysexCallbacks.cpp`: "accepting Electra SysEx messages on non-CTRL port"), whatever command
follows; a preset never sees one there. Every command of that API acts on the whole runtime:
reboot (`7F 78`) and update mode (`7F 7F`) stop it for good, uploads, removals, swaps and staged
commits change the card (`01`, `04`-`07`), `08` runs Lua in the screen's context, `09`
switches, `03` MIDI learn, `14` live control, the logger (`7F 7D`, `14 7D`), window repaints
(`7F 7A`), the memory markers (`14 7E`); its requests (`02`) answer on the screen's port. **The
rule:** in the library, every Electra SysEx on a source's Port 1 in or Port 2 in is dropped
(`host/linux/midi.cpp`, before it reaches the board), with one log line a second at most
(`host: slot N: Electra SysEx on Port 1 in ignored, ... (F0 00 21 45 7F 78 F7: reboot, 3 more
since the last line)`) and a count (`anton_stats` `midiIn.sysexIgnored`). Kept: Electra SysEx on
MIDI 1/2 in (those ports never reach the API: a preset's like any other), and all other SysEx
(patch dumps, the responses presets ask for), which goes the board's way, untagged, to every
context as before (L2). CTRL in stays unread. Test: reboot, update mode, Lua (`08 0D`) and an
upload's start into a source's Port 1 in, then one more after a second: the runtime alive, all
five counted, two log lines (the second "3 more"), the Lua not run, a CC after them still
reaching the source.

**3. `ANTON_EDEAD` from the rings; `anton_alive`.** The value, view and lane reads of a dead runtime
hand out what is left and then answer `ANTON_EDEAD`; `anton_read_log` keeps working (the cause is
there). New `int anton_alive(anton_runtime *)`: 1 alive, 0 dead, `ANTON_EINVAL` for no runtime; an
atomic load, no lock (for every tick). The wrapper: `alive()`.

**4. `anton_destroy` of a dead runtime closes the JACK clients** (it skipped them, so a dead
runtime's clients stayed in zynthian's JACK graph). The parked firmware thread never touches
them again, so they are closed from the caller's thread (the runtime's memory stays, the
parked thread may read it). Test: a child process with the test-only
`ANTON_TEST_SYSEX_THROUGH=1` (the SysEx filter off), two sources with clients, a reboot
SysEx through jacktest's new `sysex=` action: `anton_alive` 1 then 0, each ring drained then
`ANTON_EDEAD`, the cause in the log, `anton_stats` and the calls `ANTON_EDEAD`, and after `anton_destroy`
none of the clients' 22 ports left (libjack).

**5. The standalone did not link on Alpine/musl** ("hidden symbol `__wrap_malloc` ...
referenced by DSO"). The core is built `-fvisibility=hidden` (L1), which made the malloc
wrappers in `host/bsp/hostmemory.cpp` hidden. With musl the shared libraries' `malloc`
references are unversioned and GNU ld applies `--wrap` to them too, resolving them to the
executable's hidden `__wrap_malloc`, which it refuses; glibc's are `malloc@GLIBC_2.2.5`, which
`--wrap` leaves alone, so glibc linked. The wrappers now have default visibility and the
executable exports them with either C library (`--export-dynamic-symbol`); at run time a
shared library's `malloc` is still the C library's, as before. Reproduced and verified in an
`alpine:3.22` container (gcc 14.2, binutils 2.44, musl): the link failed before, links after,
`nm -D build/anton` shows the four `__wrap_*`, and `tests/run.sh` there passes 34 with 6
skipped (no Qt in the container; with the tools directory given by environment, as the binary is outside the
tree). The library linked there before and after. No JACK server in the container: the
library's JACK paths were not run on musl.

**6. Small ones.**
- Thread names: `anton-fw` (the firmware thread, unless it is the process's main thread, as
  in the headless standalone), `anton-jackin` (each JACK client's delivery thread),
  `anton-alsain`/`anton-alsaout` and `anton-hires` (standalone). JACK's process threads are
  libjack's own (pipewire names them).
- Log levels. The firmware writes nearly everything at `LOG_ERROR` (its logger shows that level
  whenever it is on: "error" there means "always"): a Euclidean load gave about 500 error
  lines, its script probing for controls (`getControl: control does not exist`). For the log
  ring its `LOG_ERROR` lines are now sorted by what they say: an error when it says failed,
  cannot, invalid, refused, broken, overflow, error ...; a warning when something is missing or
  ignored (no such, unknown, not found, dropped, ignored ...); else the new `ANTON_LOG_DEBUG` (6).
  `LOG_LUA` lines stay `ANTON_LOG_LUA` (the scripts' `print`/`logger.write`, and now Lua's own
  writes, which were `ANTON_LOG_HOST`), except the firmware's report of a script's error ("error
  running function 'onReady': ..."), which is `ANTON_LOG_ERROR`. The header gives each level's
  severity; the wrapper's `LOG_SEVERITY` maps them to Python's logging (`LUA`, `DEBUG` and
  `TRACE` debug, `HOST` and `INFO` info). A Euclidean load now: no error lines, 265 debug, 6
  info, 4 Lua. The standalone's stderr is unchanged.

**7. Page view flags for widget callbacks.** A queued `anton_pot_control` (timeout 0) cannot
report `ANTON_EREFUSED`, so zynthian sent each widget's first knob event with a 1 s wait to learn
whether there is a callback. Each control of the page view (01 52 / `anton_page_view`) now ends
with `"hasPotCallback"` (its script set `setPotCallback` or `setPotTouchCallback`) and
`"hasTouchCallback"` (`setTouchCallback`) beside `custom`/`hasPaint` (firmware:
`MainWindowSurface.cpp`, SYSEX-API.md; the same code writes background sources' views).
`tests/surface-view.sim` and `surface-view-grid.sim` expect them; `anton_test.py`: the
widget fixture (PAD both, PIXELS and PLAIN neither), Euclidean's PATTERNS both, Send LFO's
controls neither.

**8. The knob step scale** (documented in `anton.h`, "Knob steps", from the firmware's
`Pot.h`, `settings.h`, `ChangeAccumulator.h`, `PotBroadcaster.cpp`, `SysexApi.cpp`; the mk2's
documentation says nothing about a callback's delta or acceleration). The knobs are endless
pots without detents, 8192 counts a turn. This firmware has **no velocity acceleration**
(`ChangeAccumulator.h` says why the old tables, up to 500x, were dropped): a proportional value
spans its range in 300 degrees, a discrete or short one (or none) moves an entry per 45
degrees; fractions are banked, forgotten at the touch end. An API knob step is 1/64 turn (fine
1/512): 53.3 steps a proportional range, 8 a discrete entry. `anton_turn_pot` scales so on the
source on screen, but on a source off screen (every library source unless foregrounded) it is
one value step per delta, unscaled (unchanged, now said). `anton_pot_control(ANTON_POT_CHANGE)`
hands delta to the callback as `event.delta`, which on the unit is the scaled change: so it
bypasses the unit's scaling (not an acceleration). Euclidean's quick values (-100..100) are
3.75 callback units a knob step, which its script divides by 6: one pulse per 6 raw deltas.
New (instead of the suggested `ANTON_POT_ACCEL`, since there is no acceleration to apply):
events `ANTON_POT_TURN` (4) and `ANTON_POT_TURN_FINE` (5) for `anton_pot_control`, delta in knob
steps, scaled as the unit scales its knob for the value on that knob (the input's value's
span and sensitivity, an accumulator per slot, control and knob, reset at `ANTON_POT_TOUCH_UP`);
the callback hears `ANTON_POT_CHANGE` with the whole change. Recommendation for a 24-detent
encoder: `ANTON_POT_TURN` with 3 steps a detent (16.9 degrees of the unit's knob, about the
detent's 15), `ANTON_POT_TURN_FINE` with 3 for fine. Test: PAD's level (0-127) turned by 10
knob steps gets delta 23 (23.8, the rest banked); after a touch end 3 fine steps give
nothing, 3 more give 1; a control without a knob callback `ANTON_EREFUSED`.

**Tests:** `tests/anton_test.py` 145 checks, 195 with `--jack`: plain, ASan + UBSan and
TSan, each with and without `--jack`, all ok. The standalone on the changed core:
`tests/run.sh` 40/40, `tests/engine_test.py`, `tests/lv2_test.py`, `tests/jack_test.py`,
`tests/widget_test.py` pass. In `alpine:3.22`: the link, `tests/run.sh` 34 passed and 6 skipped
(no Qt), `tests/anton_test.py` without presets or JACK (the container has neither) all ok. Under TSan the running
sources' notes can come a sixteenth late while the firmware thread loads Euclidean (the L2
leftover, a load blocking the thread), so the join test compares the running source's notes
from the joined source's first on.

**API changes (4):** `anton_alive`; `ANTON_LOG_DEBUG`; `ANTON_POT_TURN`/`ANTON_POT_TURN_FINE`; the page
view's `hasPotCallback`/`hasTouchCallback`; the value, view and lane rings answer
`ANTON_EDEAD` once a dead runtime's are drained; `anton_destroy` closes a dead runtime's clients;
`anton_stats` `midiIn.sysexIgnored`; the join is at the next bar and the shared clock waits for
it; the Electra One's own SysEx is dropped on Port 1/2 in. No struct changed.

## 14. Groups in the page view (2026-12-03)

Branch `groups` (firmware `electra-host-groups`). zynthian draws Electra One sources in their native
placement and colours and needs the page's groups (the labelled frames and label bars around
controls); it read them from the preset file, which misses Lua's changes. `ANTON_API_VERSION`
stays 4: a key added to the page view, no new call, event kind or struct.

**The page view** (01 52 and `anton_page_view`, one implementation, `writeSurfaceView` in
`MainWindowSurface.cpp`) gains `"groups"` after `"controls"`, before `"knobs"`: every group of
the page shown, hidden ones included, in id order, from the firmware's live `Group` objects
(the preset's `groups` map, which Lua's `group:setLabel`, `setColor`, `setVisible`,
`setBounds`, `setSlot`, `setHorizontalSpan`, `setVerticalSpan` and `setVariant` change through
the delegate):

```json
"groups":[{"id":621,"name":"MODULATION DEST / DEPTH","color":"FFFFFF","variant":"default",
           "visible":true,"bounds":[14,96,659,81],"cell":{"row":2,"column":1},
           "span":{"columns":4,"rows":1}}, …]
```

(Euclidean 1.2, page 6 "Modulation".) `name` is the label (a group whose label Lua empties is
hidden, as on the unit); `color` RGB hex; `variant` the preset's names (`default`,
`highlighted`, `buttonlike`: `Group::Variant`; the font is not reported, as a control's is
not); `cell` and `span` from the same grid functions as the controls' (`gridRow`,
`gridColumn`, `gridSpan`: the cell the top left corner is nearest, a span of at least 1 and
never past the edge). Groups sit 6 pixels left of and 22 above the controls they frame (the
unit's `controlSlotToBounds`), so a frame is in the row of the controls it holds and a label
bar (16 pixels high) in the row of the controls under it: Euclidean's MODULATION DEST / DEPTH
frame [14, 96, 659, 81] is row 2, columns 1-4; MOD SOURCE LOCATION [682, 6, 325, 16] a bar
over row 1, columns 5-6; Config's PATTERN CONTROLS [682, 186, 325, 171] rows 3-4.

**Announcing changes: the structure hash.** `hashStructure` (`host/bsp/hostsurface.cpp`), which
gives every source's `ANTON_VIEW_CONTROLS_CHANGED` (polled ten times a second per slot) and is
part of the background sources' view hash (`CHANGED`), now also covers each group of every
page: id, page, label, colour, variant, visibility, bounds. Chosen over hooking the setters
because it catches every path (Lua, SysEx, a background context's delegate, a load) the same
way the controls' changes are caught, and needs nothing in the firmware's setters for the
library; the cost is a label read per group per poll (Access Virus's 60 groups: noise). For
SysEx clients (and the library's screen source's `CHANGED`), `MainWindow`'s group setters now
call `groupViewChanged`: `7E 62 [page]` for a group of the current page, as a control's change
gives it.

**Firmware, besides:** `BackgroundDelegate`'s `setGroupSlot`, `setGroupHorizontalSpan` and
`setGroupVerticalSpan` were empty (a background source's `group:setSlot` did nothing); they now
do what the window's do, through the slot arithmetic moved out of `MainWindow` into
`helpers.cpp` (`groupSlotToBounds`, `groupBoundsWithWidth`, `groupBoundsWithHeight`; the
window's methods use them too, and its stray `LOG_ERROR "slot: %d"` went). The window's group
setters now go through `setGroupBounds`.

**Tests:**
- `tests/surface-view.sim`: the fixture (`tests/fixtures/surface/surface-view.epr`) gained a
  label bar, a highlighted frame and a group on page 2; the page view lists page 1's two
  (exact JSON) and not page 2's; Lua renames and recolours one, hides the other, moves it with
  `setSlot(9, 2, 2)` (bounds [348, 96, 325, 171], cell 2/3, span 2x2), shows it and resets its
  variant: `7E 62 01` each time and the view has it; a group of page 2 relabelled: no event,
  page 2's view has it; a preset switch brings back the file's groups.
  `tests/surface-view-grid.sim`: a page without groups has `"groups":[]`.
- `tests/anton_test.py`: Euclidean's groups (none on Patterns; Modulation's five, in id
  order, on the screen and the grid; MODULATION DEST / DEPTH and MOD SOURCE LOCATION exactly;
  Config's PATTERN CONTROLS two rows high). A new fixture, `tests/fixtures/groups`, whose
  script changes its groups from a value function (STEP, a virtual value, driven with
  `anton_set_value`): renamed and recoloured, hidden, `setBounds`, `setSlot(1, 1, 0)` in the
  background, another page's group relabelled, then on screen `setVariant(0)` (CONTROLS_CHANGED
  and CHANGED) and shown again: each time `ANTON_VIEW_CONTROLS_CHANGED` for its slot and the page
  view following; no event when nothing changed.

All green: `tests/run.sh` 40/40, `tests/engine_test.py`, `tests/lv2_test.py`,
`tests/jack_test.py`, `tests/widget_test.py`; `tests/anton_test.py` 169 checks (was 145),
with `--jack`, and under ASan + UBSan (`build-asan`), all ok.

## 15. Paint purity (2026-12-03)

Branch `purity` (firmware `electra-host-purity`). `ANTON_API_VERSION` 5.

**Why.** Recording (§12) assumes a paint callback only draws. Only watched widgets are
re-recorded, on their own value changes and `control:repaint()`, and a replay at another size
runs no Lua. On the unit, by contrast, every visible control paints whenever the screen needs
it. So a paint that also sets a value, sends MIDI or starts a timer behaves differently in
zynthian: the side effect happens only when the widget is recorded, and never for a widget
that isn't watched. The firmware already refused graphics calls outside a paint. This adds
the other direction.

**The check.** The firmware's `runPaintCallback()` (luaHooks.cpp) opens the
`LuaGraphicsScope` around every paint, with the control and its context's tag. That is the
one place both the screen (`CustomControl::paint`, which no longer opens its own scope) and
the recorder (`host/bsp/hostwidgets.cpp`) go through, so both paths are covered alike.
`src/Lua/luaPaint.h` holds the paint state (`luaPaint`) and `LUA_PAINT_PURITY(L, "api")`.
That is the first line of 124 bindings with side effects, plus `control:repaint()` of another
control (repainting itself is harmless: one request, one re-recording). Outside a paint the
cost is one flag test. Inside one, the call goes to `host/bsp/hostpurity.cpp`, which counts
it (total, per API, per slot, control and API, with the Lua line of the first call: the
nearest Lua frame up the stack, since `midi.*` is reached through C). It logs a warning the
first time and then `N more in 10 s` at most every 10 s, and says whether the call may run.
Covered: values and the model (`value:set*`, `overrideValue`, `cancelOverride`,
`updateValue`; `parameterMap.set/apply/modulate/send/updateValue/reset*/map/keep/recall/
forget`; `control:setVisible/setName/setColor/setVariant/setPot/setBounds/setSlot/
setActiveValueId/setOverride/cancelOverride/set*Callback`; `message:set*`; `devices.create`,
`device:set*`; `overlays.create`, `overlay:addItem`; `page:setName/setHidden/
lockActiveControlSet`; `info.setText`), MIDI (`midi.send*` with SysEx, `midi.flush`,
`midi.at`, `patch.requestAll`), persistence (`persist`, `persistJson`, `snapshots.save/load/
remove/move`), time (`timer.enable/disable/setPeriod/setBpm`, `transport.*` setters and clock
control, `schedule.after/every/cancel/whenNotes`, `helpers.delay`), and the rest
(`pages.display/setActiveControlSet/setControlSetIndicatorVisible`, `surface.setRow/select`,
`window.*`, `pipe.acquire/send/release/subscribe/unsubscribe`, `events.subscribe/setPort`,
`commands.run`). Not covered yet: `group:set*` (the page-view group work is changing the group
bindings in parallel; TODO.md), and fields a script keeps on its own tables. The paint count
per control is kept too (`painted`, `paints`), so a survey can show that every widget painted.

**Modes.** `anton_options.paint_purity` (appended; an older `struct_size` keeps the default)
and the standalone's `--paint-purity off|warn|refuse`:
- **warn** (the default) lets the call run.
- **refuse** skips it: the binding does nothing and returns nil. It doesn't raise a Lua error,
  because that would end the paint where it stands and record half a widget. Skipped, the
  paint draws to its end.
- **off** counts and logs nothing.

Counts: `anton_stats` `widgets.impure` {`mode`, `total`, `byApi`, `byControl` [{`slot`,
`control`, `api`, `count`, `where`}], `paints`, `painted`}, and the control port's `purity`.

**Survey** (`tools/purity_survey.py`, the standalone, i.e. the screen's paint path). Every
preset in `data/` with paint callbacks was run: Euclidean 1.2, CARTESIAN 1.0, Send LFO,
Key Zones, Tea for One, Chord Arp, Acid Machine 0.9.3.1, HARP 2.4, XY Pad and LFO. Each
was loaded and paged through every page, with two touches on every Custom control and every
knob turned both ways on each page. Then it ran 5 s on its first page, all the while with
MIDI clock at 120 BPM (Start, then pulses) and a C major chord on alternate quarter notes on
MIDI IO 1 and Port 1. Every Custom control on every page painted. **No preset made a single
impure call:**

| preset | pages | widgets painted | paints | impure calls |
|---|---|---|---|---|
| Euclidean 1.2 | 6 | 25 / 25 | 408 | 0 |
| CARTESIAN 1.0 | 8 | 90 / 90 | 4536 | 0 |
| Send LFO | 2 | 1 / 1 | 261 | 0 |
| Key Zones | 8 | 1 / 1 | 19 | 0 |
| Tea for One | 4 | 4 / 4 | 15 | 0 |
| Chord Arp | 4 | 1 / 1 | 5 | 0 |
| Acid Machine 0.9.3.1 | 3 | 1 / 1 | 417 | 0 |
| HARP 2.4 | 4 | 5 / 5 | 48 | 0 |
| XY Pad and LFO | 2 | 2 / 2 | 18 | 0 |

A static read of the paint functions (and the functions they call, three levels deep) agrees.
The paints write only their locals and tables they build themselves. Euclidean's
`paintPatterns`, `paintRingDial` and the card painters, and Cartesian's `paintStepImpl`,
`paintGrooveDisplayImpl` and `paintSnakePreviewImpl`, build and read local tables and nothing
else. Their `repaint*` helpers, which do call `control:repaint()`, are called from value
handlers and timers, not from paints. Two observations beyond the check:
- Acid Machine's `paintStepScope` fills a module-level scratch table (`stepSemi`, "filled
  in-place, no table allocation") fully on every paint. That is idempotent and harmless.
- Tea for One's strip painter has an opt-in incremental mode (`repaintIncremental`: the next
  paint draws only the cells that changed since the last one, keeping a shadow in Lua). That
  depends on the previous frame's pixels surviving, which a display list replayed alone can't
  provide. The preset never calls `repaintIncremental`, so every paint is a full one, but a
  preset that used it would record partial frames. The purity check can't see that
  (no binding is involved). TODO.md.

So the display-list model holds for every real preset we have. The recorder path was also
exercised for Euclidean in the library test: all 25 widgets on its 6 pages recorded, touched
and turned, with no impure call.

**Tests.** `tests/anton_test.py` `test_purity`:
- The suite's paints before it (Send LFO, Euclidean, the widget fixture) counted, with nothing
  impure.
- Euclidean: every widget of every page recorded, touched and knob-turned, with impure calls
  asserted equal to `EUCLIDEAN_IMPURE_CALLS` (0), so a regression shows.
- The fixture `tests/fixtures/widgets/impure.*`: its paint sets another control's value,
  sends a CC and changes the timer's period, drawing before and after. Warned: one
  `ANTON_LOG_WARNING` per API for three paints, each with its Lua line; counted (total 9, 3 per
  API); the calls ran (TARGET's value events, the frame's "AFTER 3 403").
- Refused, in a child runtime: one "(refused)" warning per API, counted, the calls skipped
  (TARGET 0, no value event, the period unchanged), and the paint still drew to its end.
- Off, in a child runtime: nothing logged or counted, the calls ran.
- The fixture's pure widget (it repaints itself once): nothing logged or counted.

The 10 s summary line was checked by hand in the standalone ("19 more in 10 s").
`tests/run.sh` 40/40, `engine_test`, `lv2_test`, `jack_test`, `widget_test`, and
`anton_test` with and without `--jack` all pass, and `anton_test` passes under
ASan + UBSan.

**API changes (5):** `anton_options.paint_purity` and `ANTON_PAINT_PURITY_OFF/WARN/REFUSE`;
`anton_stats` `widgets.impure`. The Python wrapper has `create(..., paint_purity=...)`.

## 16. The load and state tools in C++ (2026-12-03)

`anton_create`, `anton_source_load` and `anton_state_set` no longer need python3: the work of
`tools/load_preset.py` (with `tools/eproj_convert.py`) and `tools/state_tool.py restore` is
done in-process by `host/linux/presetfiles.cpp` (the files of a preset or a state, the
EEPROM's last active slot), `host/linux/eproj.cpp` (`.eproj` to mk2 `.epr`: the mk2 and mini
layouts, the older format, hand-placed bounds, shared lists as overlays, upper-cased names of
older projects) and `host/linux/pyjson.cpp`. The library has no child process left: `runTool`
and its `posix_spawn` code are gone, and so is the library's search for the tools.
`anton_options.tools_dir` is ignored (kept for the struct's layout). build/anton uses the same
code for `--load`, the control port's `load` and `state set`. The Python tools stay in
`tools/` for the command line.

**Byte for byte.** The files on the card are what the tools write, and that's checked, not
assumed. `pyjson` is not a general JSON library: it is `json.loads` and
`json.dumps(separators=(",", ":"))` of CPython. Keys keep their order (a duplicate keeps the
first one's place and the last one's value). Integers keep their digits (unbounded, as
Python's). Doubles are written as `repr(float)` writes them (the shortest digits, `1e-05`,
`1e+16`, `100.0`; `NaN`/`Infinity`). Strings come out `ensure_ascii`, lone surrogates
included. It also follows Python's truthiness, `==` (1 == 1.0 == True), `int()` and the dict
operations where the converter relies on them, and reads files as Python does (strict UTF-8,
universal newlines for a Lua file). No new dependency: ArduinoJson writes floats its own way,
so it couldn't match.

`tests/presetfiles_test.py` (`tests/presetfiles_test.sh` skips with 77 without python3) runs
both over:
- every `.epr` and `.eproj` in `data/` and `tests/fixtures` (41), into a fresh card and into
  a card with a stale script and an EEPROM;
- scripts with CRLF, CR and a BOM, and an explicit `--lua`;
- synthetic projects for the converter's corners;
- a state per preset in four forms (the file's own text as `epr`, `epr` as a string, several
  presets with flags, `--slot`);
- JSON's corners, 300 random states (every double from its bits, big integers, every kind of
  character), and the refusals (both refuse; the C++ side then writes nothing).

The cards, stdout and the success line agree in all 3028 checks.

Where they differ, it's on input the tools fail on anyway:
- Python raises half-way through (a project's `"lua"` that is not a string, a lone surrogate in
  a text to write) and leaves the files written so far; the C++ side writes nothing.
- Nesting deeper than 256 is refused. Python before 3.12 refuses at about 1000; newer ones go
  as deep as their stack allows. A level costs this parser about 300 bytes of the caller's
  stack, and presets nest less than ten deep.
- A file over 64 MiB is refused.
- `str.upper()` for older projects' names covers Latin, Greek and Cyrillic only.

**Timings** (Euclidean 1.2, RelWithDebInfo, the median of 7; the firmware thread's longest
`betweenPasses` and longest pass measured with a temporary counter):

| | python3 tools | in-process |
|---|---|---|
| the files alone (load / state restore) | 50 / 46 ms (a child each) | 5.7 / 3.3 ms |
| `anton_source_load` (until `onReady`) | 76 ms | 31 ms |
| `anton_state_set` (with its 150 ms settle) | 222 ms | 179 ms |
| firmware thread: longest `betweenPasses` / pass | 16 / 9 ms | 16 / 9 ms |

The firmware thread was never blocked by the tools: they ran on the caller's thread before
the command was queued, and still do. What it does (moving the staged files, the preset's
load) is unchanged. The gain is the caller's wait, a process per call, and python3 as a
run-time dependency.

**Tests.** `anton_test` `test_no_python` replaces the python3-children check. It uses a
child runtime with `PATH` led by a poisoned `python3` that records its runs and fails, and
`tools_dir` pointing at it. In it, Send LFO, Euclidean and the engine
fixture load and their states round-trip; no child process is made (SIGCHLD counted);
python3 never ran; a broken preset is refused with the reason in the log.

## 17. Leftovers (2026-12-03)

Branch `inputs` (firmware `electra-host-inputs`). `ANTON_API_VERSION` 6. The open items of §11-§15
that zynthian notices, each with a test.

**1. SysEx in per source** (§11 "SysEx in untagged"). SysEx on a source's JACK inputs now
reaches only that source's context, like its other messages. `host/linux/midi.cpp`
(`midiFromOutsideTagged`, the client's delivery thread, not the process thread) puts each
message together per source and port from however many JACK events it came in (a long one is
often split: the first event without its F7, the rest data bytes; real-time bytes inside go on
at once; a status byte ends an unterminated one, dropped), up to 256 KiB, then drops the
firmware's own on Port 1/2 as before (§13) and hands the rest whole to
`hostMidiInTaggedSysex` (`host/bsp/hostmiditag.cpp`): a 1 MiB byte ring beside the channel
messages' record ring, with a marker record where it came, so a source's SysEx stays in order
with its other messages. The firmware's MIDI interrupt (`hostReadTaggedMidi`) hands a message
to the SysEx handlers of its port (`handleMidiUsbDevSysEx`, `handleMidiIoSysExPort0/1`, as the
USB driver would, in its 128-byte pieces, all at once, so no other message on the port comes
between two pieces), with the source's context as `MidiInTargetScope` (midi.onSysex,
midi.onMessage, the devices' patch responses: the dispatchers already check `midiInReaches`)
and as `MidiOwnerScope` (the router's SysEx thru goes out of the source's client); up to 4 KiB
an interrupt, a whole message at least; not while the display is busy (the handlers would keep
it aside without its tag): then it waits, and what came after it with it. Firmware:
`readMidi()` and `readCtrlMidi()` now also set `MidiInTargetScope(0)` (an interrupt that came
while `processMidi()` handled a message for one context, a script in `delay()`, made the
board's untagged messages reach that context alone). The JACK process thread is unchanged (no
lock, no allocation). `anton_stats` `midiIn.sysex`, `midiIn.sysexDropped`. Test
(`test_inputs_per_source`, `--jack`; the new fixture `tests/fixtures/inputs`): the fixture in
two slots, its `midi.onSysex` setting virtual values (count, length, byte sum): `F0 7D 01..05
F7` and a 1000-byte message in 10 JACK events (`build/jacktest` `longsysex=1000,100`) into
the first client, `F0 7D 11 F7` into the second: each heard exactly its own (2 and 1), the long
one whole (length and sum right); 3 taken, none dropped.

**2. Held notes per context** (§11). `schedule.whenNotes`' keys down (`HeldNotes`, the only
reader of that state) were one set for every context. Under `ANTON_HOST` each context keeps
its own (`ContextState::heldNotes`), updated by `schedule_onMidiMessage` for the contexts a
message reaches (`midiInReaches`), so each follows only its own tagged input; on the unit,
where every context hears every input, the shared set stays. A context's set starts empty at
its load (the unit's follows from power-on: LUA-API.md says so now). Test (same fixture,
`--jack`): C and E held on source A's input, G on B's: B's `whenNotes({60, 64, 67})` does not
fire (it did with the shared set); G on A's then fires A's once, and its release.

**3. `anton_turn_pot` off screen.** Decided: a flag, `ANTON_POT_KNOB_STEPS` (4), not a new default.
Without it a turn off screen is still a value step per delta: zynthian's engine sends its
encoder's detents that way (one detent, one list entry), and with the unit's scaling a list
would need 8 steps an entry, so a silent change would break it. With the flag, a source off
screen gets exactly the knob's scaling (`host/bsp/hostsurface.cpp` `scaledTurn`: the unit's
`ChangeAccumulator` with the value's pot steps and sensitivity, encoder mode for lists and
pads as `ListControl`/`PadControl`, 1/64-turn steps (fine 1/512), the change applied as 14 55's
steps, which is what the window's faders and lists do with it), the fractions banked per slot,
knob and control until `anton_touch_pot(on 0)` or the end of `ANTON_POT_WITH_TOUCH`; a Custom
control's turn goes to its knob callback as `ANTON_POT_TURN`. On screen the flag changes nothing.
Test (`test_knob_steps`): the fixture's 0-127 fader and 5-item list, the same sequence of turns,
fine turns and touch ends off screen with the flag and on screen (foregrounded) without:
identical (fader 23, 26, 28, ..., list 0, 1, 3, 3, 3, 4, ...); without the flag off screen 3
steps are still 3 values. Found on the way (the unit's own, not changed): on screen a list's
knob steps from the index its component shows, refreshed by the repaint pass, so turns faster
than that start from a stale index (`ListControl::stepIndex`; the faders read the map since
an earlier fix); the test waits 0.1 s between turns, and off screen there is no such lag.

**4. Paint purity for groups** (§15). `LUA_PAINT_PURITY` in `group:setLabel`, `setColor`,
`setVisible`, `setBounds`, `setSlot`, `setHorizontalSpan`, `setVerticalSpan`, `setVariant`.
Test: the impure fixture's paint also relabels its group (`group:setLabel`): warned (4 APIs,
total 12, the label in the page view), refused (the label kept, total 8), off (relabelled,
nothing counted).

**5. Text beyond ASCII.** What the unit does: its fonts have the glyphs 0x20-0x7E, and
`TextAtlas::glyphIndex` maps every other byte - each byte of a UTF-8 sequence, control
characters, DEL - to glyph 0, the space: no ink, a space's advance; nothing is decoded, no box
drawn. The recorder lays text out with the same tables (a pen per byte), and both replayers
already drew nothing for those bytes (`ch <= 0x20 || ch > 0x7E`): the three agree. Checked and
documented (docs/display-list.md "Text"), not changed: no UTF-8 rendering, since the
pens and widths are the unit's (a space per byte) and a glyph drawn into that gap would collide
or overflow and break a script's own layout; it would show text the unit never shows. Tests:
`tests/fixtures/widgets/text.*` (UTF8: "Aé€B", "x\x7fy\x01z", "ÜBER" left, centred, right;
ASCII: the same with a space per byte): `anton_test.py` (the print ops' pens and widths
equal), `widget_test.py` (the item, the Python replayer and `anton`'s hi-res frame each
draw UTF8 pixel for pixel as ASCII).

**6. The firmware thread's block during a load** (§11). Measured: `host/bsp/hostcore.cpp`
notes the time between two chances for the timers (the MIDI interrupt that takes the clock
and every source's input in) to run, from the main loop, `delay()` or a display preempt point;
`anton_stats` `firmware.longestStallMs` (since the boot), `lastLoadBlockMs` (the longest while the
last load, unload or state restore was under way: a window the library opens when the busy
flag is set and closes when the command releases it, so nothing in the load path changed),
`longestLoadBlockMs`, `loadsMeasured`. Here (x86, plain build): Send LFO 1.8 ms, Euclidean
3.8 ms, CARTESIAN 7.7 ms, Tea for One 9.9 ms; on a Pi expect several times that. Where it goes
(a timing probe, not kept): CARTESIAN's parse takes 27 ms, Tea for One's 7 ms, but parsing
reaches the display's preempt points and lets the interrupt in, so its stretches are short;
the main chunk (0.6-4.4 ms) runs in one piece; `onReady` already runs in a later main loop
pass (the map's), with the timers between. Not shortened: parsing on the caller's thread would
build the firmware's objects outside its thread and allocator (not safe without restructuring
`Presets::parseInto`, and the load path is being moved to C++ by another branch); the main
chunk cannot be split; the step between main chunk and `onReady` already yields. A Pi
measurement belongs to the target tests. Test (`test_load_block`): Euclidean's load counted
and measured (0 < last <= longest), the unload too.

**7. The stalled-tick phase at a roll's start** (§11). The follower (`host/linux/jackmidi.cpp`)
now takes a master's `JackBBTFrameOffset`: its BBT is for `bbt_offset` frames before the
cycle, so the position is the BBT plus those frames at the tempo, exact after any tempo change
(and the BBT counts as moving every cycle, nothing to interpolate). pipewire's JACK passes it
through (checked: `valid` 0x50, the offset growing within the beat). Without it the old
heuristic stays (the frames at the tempo when they fall inside the beat the BBT names, else the
beat's start and one relocation at the next beat); `bar_start_tick` cannot do better: it counts
the ticks up to the bar, not the frame where the bar began, and pipewire passes it on only
while stopped. Stock zynseq sets no offset, so for it nothing changes; a zynseq that set
`bbt_offset` (frames since its beat began, which it knows) would get exact starts. Test
(`test_tempo_change_phase`, `--jack`): `build/jacktest` gained `--tempo-change FRAME:BPM` (its
BBT and `bar_start_tick` from the tempo map) and `--bbt-offset`; a master at 100 BPM, 150 from
frame 48000, tick stalled, the roll started at frame 300000 (mid-beat): with the offset every
quarter note of the engine fixture on the master's beats (within 0.5 ms), its bar notes on the
bars, no relocation; without (for comparison) the bars are off until a relocation.

**API changes (6):** `ANTON_POT_KNOB_STEPS`; SysEx on a source's inputs reaches only its context;
`schedule.whenNotes` sees only the notes held on its source's input; `group:set*` are checked
in paints; `anton_stats` `firmware.longestStallMs`, `lastLoadBlockMs`, `longestLoadBlockMs`,
`loadsMeasured`, `midiIn.sysex`, `midiIn.sysexDropped`; `anton_touch_pot(on 0)` off screen forgets
banked knob steps. No struct or signature changed. The wrapper: `ANTON_POT_KNOB_STEPS`,
`ANTON_API_VERSION` 6.

**Still open:** the Pi figures of the load block (target tests); zynseq without
`bbt_offset` keeps the heuristic; the unit's stale list index on screen (firmware, not the
library's); TODO.md has the rest (L3's gestures, the ZynthianOS plugin check, the tools in
C++, the paint that keeps state between paints).

**Tests:** `tests/anton_test.py` 200 checks, 257 with `--jack`, all ok (plain build), and
with `--jack` under ASan + UBSan and under TSan, all ok, no sanitizer report.
`tests/widget_test.py` all ok (14 frames, the text comparison); `tests/run.sh` 40/40,
`tests/engine_test.py`, `tests/lv2_test.py`, `tests/jack_test.py` pass (jack_test once more on
its own: run while another worktree's tests drove the same JACK transport, it saw their Starts
too). Timing checks during a load while rolling are flaky under the sanitizers on the base
commit (4430f2e, API 5) as well: run in full under TSan it failed "every quarter note 0.500 s
apart, a load meanwhile" (0.43-0.57 s), as this branch did in two of three full runs; under
ASan the join's "running source meanwhile" was off the grid by up to 7.6 ms on the base too,
so its 3 ms now scale with the sanitizer's slowdown (`SLOW`). That is item 6's block,
magnified by the sanitizer.

## 18. Fuzzing (2026-12-03)

Branch `fuzz` (firmware `electra-host-fuzz`). zynthian runs the library only (§8 answer 2):
crash isolation is replaced by sanitizer and fuzz runs. `docs/fuzzing.md` has how to build
and run the harnesses, the targets, corpora and dictionaries in detail.

**The harnesses** (`tests/fuzz`, `-DFUZZ=ON` with clang: libFuzzer + ASan + UBSan, a UBSan
report a crash; the normal builds get `build/fuzz_replay` for the regressions):
`staging` (presetfiles/eproj/pyjson on arbitrary .epr, .eproj, .lua and states, as
`anton_source_load`/`anton_state_set` stage them, and pyjson's round trip), `load` (a preset loaded
and unloaded the library's way in one runtime: `Presets::parseInto`, the main chunk and
`onReady`, page views, `anton_state_get`, on screen, widgets painted; or `anton_state_set`), `midi`
(arbitrary MIDI into two sources' inputs through `midiFromOutsideTagged`), `sysexapi` (Electra
SysEx through to the firmware's SysEx API), `api` (C API call sequences with arbitrary
arguments, `FuzzedDataProvider`), `display` (the C++ replayer into a QImage), and
`tests/fuzz/display_py_random.py` for the Python decoder and replayer. Every call has a
timeout (a hang outside Lua aborts, as a dead runtime does); a script's endless loop is cut by
the Lua watchdog (`host/bsp/hostluawatch.cpp`, 250 ms of Lua a main loop pass, on in the
harnesses only); `load` and
`staging` mutate half their inputs on the JSON tree (`tests/fuzz/json_mutator.h`), since the
staging refuses broken JSON before the firmware's parser sees it.

**Bugs found and fixed** (each with an input in `tests/fuzz/regressions/TARGET/`, replayed by
`tests/fuzz_replay.sh`; firmware fixes on `electra-host-fuzz`):

*In the zynthian process, on any preset or state (the library's real inputs):*
1. `map()` of an empty input range (a value's min equal to its max: Euclidean 1.2 has one)
   divided by zero (`host/bsp/compat.h`): the float map's NaN went into an int16 (undefined;
   UBSan on the first load of the `api` harness), the integer map would trap (SIGFPE; the ARM
   gives 0). `out_min` now, as the unit.
2. `Preset::registerFunction`: a `"formatter"`/`"function"` that is not a string came as null
   and crashed in `std::string` (`load`). Past 255 names its `uint8_t` loop never ended: a
   preset hung the firmware thread (found reading the code after 2, confirmed; the 256th
   name and later are ignored now).
3. `Colours565/888::fromString(null)`: a colour that is not a string (an overlay item's, a
   snapshot's, the SysEx API's) crashed in `strtol` (after 2; `sysexapi` regression).
4. ArduinoJson `CollectionData::getSlot`: an empty array has no head; `"bounds": []` read
   through null in `parseBounds` (`load`).
5. `Preset::parseValues`: a Custom control whose values left a gap got fewer ids than values;
   `CustomValueIds::find` walked off the ids (heap buffer overflow, `load`). One id per value,
   and the lookups never read past the ids.
6. `getUnsignedMidiValue`: a message range beyond 32767 (`"max": 65535`) overflowed an int16
   before the clamp (undefined, `load`). Clamped as a float first.
7. `ListData::getByIndex`: an index past an overlay's items (items that did not parse) read past
   the vector while painting a list (`load`). An empty item now.
8. `ParameterMap::parseParameters`: a stored value's message type 255 (a state's values) became
   an out-of-range `Message::Type` (undefined, `load`). Skipped.
9. `LookAndFeel::paintKnob`/`paintKnobValue`: the points of a knob's ring went straight from
   float to `uint16_t`; above the screen's top (a tall control near y 0) negative (undefined;
   the ARM saturates, `load`). Held to 0-65535 as the ARM does. `LookAndFeel::paintBar`
   divided the track by the last item's index, 0 for a list of one item: an infinite or NaN
   step into `uint16_t` lengths (`load`); one item is the whole track now.
10. `control:getValue(id)` (and `setOverride`/`getOverride`/`cancelOverride`) indexed the
    control's values unchecked: on a control without values a reference past them, and the
    script got a `ControlValue` pointing there (`load`, from a paint callback). nil now.
11. A control without `"inputs"`: the envelope, four-fader and XY pad components and the list
    and fader detail views read `control.inputs[0]`, `control:setPot`/`setSlot` wrote it,
    through an empty span, when the control was shown or moved (`load`, on screen). Checked.
12. Lua binary chunks: `load(string.dump(f))` or a `"\27Lua..."` string loaded unverified
   bytecode; a damaged chunk corrupted the heap (heap-use-after-free; found while writing the
   Lua dictionary, confirmed with a script that damages a dump). The firmware's Lua loads text
   only on the host now.
13. `commands.run("reboot")` / `"sleep"` from a preset ended the runtime (`ANTON_EDEAD`) or
    stalled every source; the library refuses the power commands (`hostSetPowerCommands`).
14. A command the firmware thread had in hand when the firmware reset (that reboot from a load's
    main chunk) was never answered: `anton_source_load` waited out its timeout (forever with -1).
    `failAll` answers those too (`ANTON_EDEAD`), `finish` once.
15. `pyjson::floatRepr` of an infinity or NaN read past its stack buffer (looking for an 'e'
    that "inf" does not have): an .eproj placement of `1e999`, on the caller's thread during
    `anton_source_load` (`staging`). repr's names now.

*Reachable only from the SysEx API (the standalone's CTRL port, the unit; the library drops
Electra SysEx on the sources' inputs):*
16. `SysexHandlerCtrl`: a file upload shorter than its header (`F0 00 21 45 01 70 F7`, or with a
    transaction id) wrapped its size to 65535 and decoded base64 far past `decodedData` (global
    buffer overflow, `sysexapi`). Stripped only as far as the message goes; decoded in pieces.

*The display-list replayers:*
17. The Python decoder raised `struct.error` on a short payload and `OverflowError` on a huge
    font size (`display_py_random.py`), neither `DisplayListError`. It reads now as the C++
    replayer does (zeros past the end, non-finite floats 0, version 0 refused, the header at
    least 16 bytes, bitmaps up to 4096).
18. Both replayers took a list's font size as it came (the C++ one through `lround`, unspecified
    for huge values, then a glyph raster of that size): held to 1-1024 pixels.

Not bugs, but found on the way: the `sysexapi` harness first let a reboot through behind a
transaction id (`F0 00 21 45 00 tt tt 7F 7F`); clang refused the firmware's `register`
(`-Wno-register`); libFuzzer's `-fork` parent crashes after a child's crash (clang 23), so
`run.sh` runs its own jobs.

**Runs** (clang 23, `-O2 -g`, ASan + UBSan + libFuzzer; 48-core desktop, at most ~22 cores;
`tests/fuzz/run.sh`). Round 1: an hour each, the first harnesses (it found most of the bugs
above; each fix restarted the runtime targets). Round 2: with every fix, the corpora
minimized first, then each target on with the final binaries (the runtime targets restarted
after each later fix; the times given are with the last binary of each). Coverage: the edges
of the minimized corpus (`tests/fuzz/merge.sh`), so comparable between rounds.

| target | round 1 | round 2 (final binaries) | execs (1 + 2) | edges (1 / 2) | corpus |
| --- | --- | --- | --- | --- | --- |
| staging | 60 min, 4 jobs | 100 min, 3 jobs | 8.5 M + 10.7 M | 2568 / 2627 | 2627 |
| api | 60 min, 4 jobs | 67 min, 5 jobs | 92 k + 148 k | 12033 / 12323 | 1777 |
| load | 60 min, 4 jobs | 50 min, 10 jobs, then 25 min, 8 jobs after the last fix | 226 k + 810 k | 13161 / 13945 | 2462 |
| midi | 60 min, 3 jobs | 67 min, 3 jobs | 2.3 M + 3.6 M | 6462 / 6484 | 2043 |
| sysexapi | 60 min, 2 jobs | 67 min, 3 jobs, then 25 min | 263 k + 91 k | 7522 / 7596 | 948 |
| display | 60 min, 2 jobs | 45 min, 1 job | 16.9 M + 7.2 M | 353 / 353 | 565 |

Executions per second and job: staging ~1000 (450-650 with the JSON mutator), display ~2800,
midi ~200, load 5-10 and api 3-8 (each input a load and unload, or up to 48 calls, every call
a round trip to the firmware thread), sysexapi 2-35 (uploads and file requests answered
synchronously). staging, api, midi and display plateaued (round 2 added 0-2.4 % edges and no
new finding in its last hour); load kept finding bugs in the firmware's model and drawing code
until its last fix (each fix lets it past to the next; round 2 added 6 % edges), then ran 25
minutes on 8 jobs without one: closer to a plateau, but more runs before a release. The display harness and the Python random test (`display_py_random.py`, 12 600 lists
a minute) found nothing more after 15/16 were fixed.

**Hangs.** A script's endless loop is cut by the harnesses' Lua watchdog (also behind its own
`pcall`, in coroutines, and — after the `sysexapi` harness timed out on callbacks each cut
at 250 ms but called many times a pass — as a budget per main loop pass). No hang outside
Lua was found in the library's paths (`load`, `midi`, `api`). The `sysexapi` harness timed out
twice more (a 20 s `anton_pages`) after the per-pass budget, not reproducible from the input alone
(it depends on what the inputs before it left: queued SysEx, uploaded files); the harness now
prints the firmware thread's stack on a timeout for the next run. The SysEx API is not
reachable through the library.

**Not covered:** the JACK process callback and its rings (`jackmidi.cpp` before
`midiFromOutsideTagged`) and JACK transport; the Qt Quick item beyond the replayer
(`AntonWidget.cpp`'s events); concurrency (the harnesses run one caller thread; TSan runs
of `anton_test.py` stay the check); resource limits (a script's memory, `string.rep`,
patterns: the watchdog does not cut C calls); the firmware's Lua 5.4.3 itself beyond the random
scripts (its known bugs, lua.org/bugs.html); the remaining float-to-integer conversions in the
drawing code (the ARM saturates, x86 wraps and the drawing clips; the fuzzer found two, more
are likely); the Lua watchdog in the library itself (TODO.md).

**Tests:** `tests/fuzz_replay.sh` (every regression input through `build-asan/fuzz_replay`
and, when there, `build-fuzz`'s harnesses; the display lists through the Python decoder):
PASS, 19 load, 1 staging, 2 sysexapi, 2 display inputs, ~20 s. `tests/anton_test.py`
213 checks plain, 270 with `--jack`, 213 under ASan + UBSan (and 213 under TSan, once), all ok (`test_power_commands` new);
`tests/run.sh` 40/40; `engine_test.py`, `lv2_test.py`, `jack_test.py`, `widget_test.py`,
`presetfiles_test.py` (3084 checks) pass.

## 19. Native modulation, step 1 (2026-12-07)

Branch `modengine`. `ANTON_API_VERSION` 9. The reference is docs/modulation.md (design,
figures, tests) and LUA-API.md "Anton extensions" (the `modulation` Lua module).

**What zynthian gets without a change:** a preset that leaves its LFO to the engine
(`modulation.lfo{..., target = {pipe = "lfo"}}`) feeds its lane at 1 kHz from the MIDI
clock's interrupt instead of 50-100 Hz from a Lua timer; the lane table still publishes at
`lane_rate` (default 200), the latest sample each time, so `ModulationSource.push` at the
lane tap's rate is unchanged. A synced modulation follows the runtime's one JACK transport
follower, phase-locked to its clock (tested across a tempo change of the timebase master: each
edge within 1.5 ms of the master's beat). A parameter target drives the preset's own MIDI out
(only on change, at most 200 a second by default) out of the source's JACK client, so a
CC-mapped engine follows without zynthian's modulation manager. During another source's load
the engine's lane kept 97% of its samples (the largest gap 8 ms, all of it C++); a Lua LFO's
gaps reached 92 ms (Send LFO's 101 ms).

**API (9), additive:** `anton_stats` `modulation` {rate, active, samples, missed, sent,
coalesced, dropped, callbacks, errors}; `anton_lanes` `timing` per lane (the samples since the
previous call that listed it, before the throttle: arrival and stamp intervals, the largest
step); the paint purity list gains the engine's calls. No struct or signature changed.

**Host change that every source feels:** the timer interrupts (MIDI in, the clock, `midi.at`,
the engine) now preempt Lua (every 1000 VM instructions, the collector's steps, the lexer), as
on the unit: the load block of Tea for One (§17: 9.9 ms) is 2.4 ms now, the engine fixture's
1.1 ms, Euclidean's 3.5 ms (x86; CARTESIAN stays at 7 ms, its C++).

**Next:** timestamped lanes (every sample with its time), sample-accurate 14-bit MIDI out
rendered in the JACK callback, and zynthian applying modulation with ramps between
timestamped samples (TODO.md).

**Tests** (x86, this branch's last commit): `tests/run.sh` 41/41 (`modulation.sim` new, also
with build-asan's `anton`); `tests/modulation_test.py` 21 checks, 25 with `--jack`, plain, ASan +
UBSan and TSan; `tests/anton_test.py` 220 checks, 277 with `--jack`, plain and ASan + UBSan, 220
under TSan; under TSan with `--jack` the join's two "both play channel 1" checks fail, as they
(and two more of the join's) do on the base commit (b227892) under TSan here; `engine_test.py`,
`lv2_test.py`, `widget_test.py`, `jack_test.py`, `presetfiles_test.py` (3196 checks),
`tests/fuzz_replay.sh` (the api target's new input) and `tools/rename_gate.py` pass.

## 20. Timestamped lanes (2026-12-14)

Branch `tslanes`. `ANTON_API_VERSION` 13 (the S1 branch may bump too: renumber at the merge).
The reference is include/anton.h ("Timestamped lanes").

**What it is:** `anton_read_lane_samples(rt, samples, max, &overflow)` hands out every sample
of every lane (data pipe) with its time, not only the latest value per lane at `lane_rate`
(`anton_read_lanes`, unchanged beside it). Each `anton_lane_stamped`: `seq` (the ring's
count, consecutive; a gap is samples not handed out), `time_us`, `lane_id`, `slot`, `value`
(the raw float), `jack_frames` with `flags & ANTON_LANE_JACK_FRAMES`, `name[64]`.
`anton_lanes` gains `id` (the lane's `lane_id`, null before its first sample; 1, 2, ... in
the order lanes appear, never given again in the runtime: a reloaded source's lanes get new
ids). Python: `an.read_lane_samples()` → `([LaneSample(slot, lane_id, name, time_us,
jack_frames|None, value, seq)], overflowed)`, draining the ring.

**Ring** (host/core/lanering.h): one for all lanes, 8192 samples (8 lanes at 1 kHz for a
second; a 100 ms read interval has ten times the room). The producer is the library's pipe
tap on the firmware thread (pipe.send; the engine's pipe target from its 1 kHz tick in the
timer interrupt): wait-free, no lock, no allocation; it writes the next slot whatever the
reader has read. Each slot is a seqlock of atomics (its number written last), so a slot
overwritten while it is read counts as lost, never torn (TSan clean). The readers are
serialised by a lock of their own. Overflow: the reader skips to the newest 8192, the flag is
set, `seq` jumps by the number lost; `anton_stats` `rings.lanes.samples` {pushed, queued,
lost, capacity}. The lane's id comes from the existing lane table (taken under its lock, as
before, by the tap); the sample goes into the ring after the lock is let go.

**Time base:** `time_us` is CLOCK_MONOTONIC in microseconds (Python `time.monotonic_ns() //
1000`), the sender's own stamp: a native modulation's sample the exact time on the engine's
1 ms grid it was computed for (consecutive samples exactly 1000 apart; a tick the engine
missed during a stall leaves a whole-ms gap, `anton_stats` `modulation.missed`), a script's
`pipe.send` the time of the call. The firmware's stamps are `micros()` (32 bits, from the
host's first look at the monotonic clock); the tap learns the offset (the smallest difference
of paired readings, exact) and unwraps. JACK's clock (`jack_get_time`) is CLOCK_MONOTONIC
with pipewire-jack, but CLOCK_MONOTONIC_RAW with jackd2 on Linux (apart by what NTP has slewed
since the boot: a second in the Nura VM minutes after its boot, `tools/vm-test.sh`), so
zynthian's own client passes `time_us` plus the offset (`jack_get_time()` minus
CLOCK_MONOTONIC, read together) to `jack_time_to_frames`; the library does that at the read
with one of its running clients (`jack_frames`, a `jack_nframes_t` that wraps at 2^32). A sample's offset into a process
cycle is `jack_frames - jack_last_frame_time(client)`.

**Teardown:** the samples of a lane gone (its source unloaded, another preset loaded or a
state restored into its slot) are dropped at the read, also those not yet read; the lane
table's entry goes as before.

**What zynthian does with it (its modulation manager, electra-engine's area):** read
`read_lane_samples()` on its tick (every 10-100 ms; at 100 ms and 8 engine lanes the ring is
a tenth full), group by `lane_id` (the mapping to name and range from `lanes()`, refreshed when
an unknown id turns up), keep per lane the last two samples, and apply each target with a ramp
between samples placed by `time_us` (or `jack_frames` for LV2 control ports per block) instead
of stepping to the latest value at its tick; on `overflowed` or a `seq` gap restart the ramp
at the newest sample. `ModulationSource.push` from `read_lanes()` keeps working meanwhile.

**Tests** (x86): `tests/modulation_test.py` new checks: both sources' 1 kHz LFOs read in bursts
every 100 ms for 2 s, every sample there (the ring's seq consecutive), in order, each stamp
1 ms after the last, each value the 2 Hz sine at its stamp (least-squares phase, largest
difference about 2e-7), `time_us` on CLOCK_MONOTONIC, the latest-value table's samples among
them, the lanes' ids apart; the ring overflowing when not read (8192 kept, the oldest lost,
`seq` after the gap); a Lua LFO's `pipe.send` samples (lualfo, 10 ms apart, each the script's
sine at its stamp within about 1e-3: its phase is of schedule.now(), whole ms); an unloaded source's samples gone, also those queued, a new
id when it is loaded again; with `--jack` every sample with its frame time, equal to
`jack_time_to_frames(time_us + offset)` of the test's own client within two frames (mapped
right after the read, in the same JACK cycle), and JACK's clock CLOCK_MONOTONIC or
CLOCK_MONOTONIC_RAW. `tests/modulation_bench.py` reads the ring every 100 ms during each window.

**Measured** (`tests/modulation_bench.py --jack`, 5 s windows, the ring read every 100 ms; x86):
the engine LFO's samples complete on the 1 ms grid idle and with screen switches (100.00%,
none off the grid, each value the sine at its stamp within 0.1 us of time), 96.5% during
another source's loads (the ticks the engine itself missed while the firmware thread was held;
the ring lost none); a Lua LFO's (10 ms timer) samples all there, each value the sine at its
stamp within 70 us idle, 640 us during loads (its phase from schedule.now(), whole ms); Send
LFO's 50 a second all there. No overflow at a 100 ms read interval.

## 21. Lane rules, per-lane continuity, slim samples (API 14, 2026-12-14)

Branch `api14`. `ANTON_API_VERSION` 14. What zynthian's modulation manager asked for after
integrating §20 (it measured 1005 of 1008 ticks on the curve and about 7 us per lane per poll
in Python). The reference is include/anton.h ("Timestamped lanes", "API 14").

**Rules** (`anton_lane_rules(rt, rules, n)`): the reader's choice of lanes and their rates,
one call with an array of `anton_lane_rule` {`lane_id`, `slot`, `name[64]`, `max_rate_hz`},
replacing the last set; `n = 0` (the default) is every sample of every lane (API 13). A rule
matches a lane by `lane_id` (not 0), or by `slot` (-1: any) and `name` ("": any); a lane takes
the first rule that matches, a lane none matches is left out; ids or slots without a lane
match nothing (harmless). Applied in the library as the ring is read, before any sample is
converted or copied: the producer (the pipe tap, lock-free, no allocation) is untouched,
the samples left out are read from the ring and dropped (no overflow from them). The lane's
rule is resolved once per set of rules (cached per reader and lane). The rules are a
reader's: `anton_lane_rules` sets the default reader's, `anton_lane_reader_rules` an opened
reader's (below).

**Readers** (zynthian will have two: the Python modulation manager and later a native
renderer feeding a timed-automation ring in jalv): `anton_lane_reader_open(rt)` →
`anton_lane_reader *` (NULL and `ANTON_EBUSY` when 4 are open), `anton_lane_reader_rules(r,
rules, n)`, `anton_lane_reader_read(r, anton_lane_slim *, max, &overflow)`,
`anton_lane_reader_close(r)`. Each has its own read position in the ring (a cursor:
host/core/lanering.h's ring is now one producer, any number of consumers, each slot a seqlock
they all read), its own rules and per-lane state (lane_seq continuity, decimation grid), its
own overflow and lost count: a reader that falls behind skips ahead alone, the producer never
waits and knows nothing of the readers. A reader opens at the ring's newest sample, with each
lane's count taken under the lane table's lock at the same moment (no false `lost`). The
default reader (`anton_read_lane_samples`, `_slim`, `anton_lane_rules`) is the first of five
fixed reader slots in the runtime, always open, from the runtime's start: API 13 unchanged.
The slots are part of the runtime (no allocation at open, none in the producer). One lock per
reader serialises its reads, rules and close; readers read side by side. `anton_stats`
`rings.lanes.samples`: the default's `queued`, `lost`, `rules`, and `readers`, the opened
ones' figures. Python: `an.lane_reader(rules)` → `LaneReader` (`read()`, `rules()`,
`close()`, a context manager). Filter and decimation stay one call with the rule array
rather than two (`filter`, `decimate`): a rule by slot and name with its own rate covers both
and a reloaded source's new lane, which per-id calls would need redoing.

**jack_frames' basis** (anton.h): the frame time of the JACK server the runtime's own source
clients run on (the server the host uses), through `jack_time_to_frames` of the first running
one. jackd2's `jack_get_time` is CLOCK_MONOTONIC_RAW, pipewire-jack's CLOCK_MONOTONIC, so the
library maps `time_us` minus the offset of the two clocks, measured back to back at every
read call that maps frames (once per 256 samples). Accuracy: the offset reading a microsecond
or two, the clocks' drift over the sample's age (NTP slews at most 500 ppm: under 50 us at
100 ms), `jack_time_to_frames`' own estimate (a frame or two). Valid under both servers.

*By id or by slot and name:* both. Ids are per runtime and never reused, so a source loaded
again (or a state restored into its slot: its script makes its pipes again) has new ids, which
a rule by id does not match until it is set again. A rule by slot and name matches the new
lane at once, with nothing to redo; zynthian routes "slot S's lane NAME", so that is its
choice (a snapshot load restores states into slots, which renews every lane). By id is for
exactly the instance seen.

*Decimation* (`max_rate_hz` > 0): one sample per point of an even grid, the multiples of
the period (1e6 / max_rate_hz us, rounded) on CLOCK_MONOTONIC, the same points for every lane;
the sample nearest each point, decided as it is read without holding any back: a sample
before the point is kept when the lane's next one, expected its last interval later, would be
farther; otherwise the first at or after the point. The values are the samples' own at
their own stamps (no averaging), so interpolation between them stays on the waveform; a lane
slower than the rate keeps every sample.

**Per-lane continuity:** each sample carries `lane_seq`, its number in its lane (0, 1, 2 ...;
given by the tap under the lane table's lock where the id is, carried in the ring slot), and
`ANTON_LANE_LOST` (2) in `flags` when samples of that lane were lost in the ring since the
lane's previous sample read; samples a rule left out are not "lost" (the flag waits for the
lane's next delivered sample if its first after the loss is decimated away). A reader
restarts the ramps of those lanes only. The ring's `seq` and `*overflow` are as before.

**Slim samples:** `anton_read_lane_samples_slim(rt, anton_lane_slim *, max, &overflow)`:
{`seq`, `lane_seq`, `time_us`, `lane_id`, `slot`, `value`, `jack_frames`, `flags`,
`reserved`}, 48 bytes, no name (names from `anton_lanes` by `lane_id`).
`anton_read_lane_samples` and `anton_lane_stamped` are unchanged (binary-compatible; the
rules and the LOST flag apply to it too).

**Python** (zynlibs/anton/anton.py, still copyable unchanged): `read_lane_samples()` uses the
slim call by default (`slim=False`: the API 13 call), unpacks with `struct.iter_unpack`
into `LaneSample(slot, lane_id, name, time_us, jack_frames|None, value, seq, lane_seq, lost)`
(two fields added at the end; `lane_seq` None from the full call), the names from a cached
`lanes()` lookup (`lane_names()`), looked up again when an unknown id turns up.
`lane_rules([LaneRule(lane_id=0, slot=-1, name="", max_rate_hz=0.0), ...])` (plain ints are
lane ids).

**What zynthian does with it:** `lane_rules([LaneRule(slot=S, name=N, max_rate_hz=R)
for each routed lane])` when its routes change (not when a source reloads); on a sample with
`lost`, restart that lane's ramp; `overflowed` alone no longer means every lane.

**Tests** (`tests/modulation_test.py`): the slim and the full read taking turns on one ring
(each sample handed out once, the same lanes, slots, names, times, values; `lane_seq`
consecutive within a read and across a full read the number of the lane's samples there;
`anton_lane_stamped` still 104 bytes); `lane_seq` consecutive per lane in the 2 s of reads; a
filter by id (only those; an id with no lane harmless; `n = 0` all again, the left-out lane's
next sample a jump in `lane_seq` but not lost), by slot and name, rules that match nothing;
decimation of a 1 kHz LFO to 100/s (about 100 a second, each 10 ms after the last, each
within 0.5 ms of its grid point, the values the sine at their stamps; the other lane's every
sample beside it) and to 300/s (a period that is not a whole number of the lane's); rules
refused (65, a negative rate, slot 72); an overflow of the two engine lanes with a Lua lane
loaded after it (its samples whole from `lane_seq` 0, none lost; each engine lane's first
sample `lost` with the jump, then consecutive); after a reload a rule by the old id matches
nothing, one by slot and name the new lane; readers: beside the default reader (every sample,
read every 100 ms) reader A (slot 3 by id, every sample, every 100 ms) and reader B (slot 7 by
slot at 50/s, not read for more than the ring): A complete and the same samples of slot 3 as
the default reader's, neither overflowed, B alone overflowed (its first sample `lost`; its
lost count in `anton_stats`, the others' 0), then 50 a second; a fifth reader refused, a closed
one's read refused; with `--jack` A's frame times those of the default reader's for the same
samples (each read mapping with its own offset; within 2 frames).

**Measured** (x86, 8 engine LFOs at 1 kHz in 8 slots, `read_lane_samples()` every 100 ms for
4 s, the time in the call; the machine shared, five runs): API 13's wrapper (the full struct,
ctypes field access) 1010-1160 us per 1000 samples; the slim call with `struct.iter_unpack`
and the cached names 490-560 us per 1000 (about half), of which the library's read itself
50-90 us; `slim=False` (the API 13 call, now with `lane_seq` and `lost`) 1150-1290; with
`LaneRule(max_rate_hz=100)` on all eight 100-160 us per 100 ms read against 810-930 (80
samples a read instead of 800).
