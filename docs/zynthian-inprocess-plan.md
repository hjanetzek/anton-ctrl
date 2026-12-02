# Plan: the Electra runtime as a library inside zynthian (zynelectra)

Status: plan (2026-12-02), nothing built; to be agreed with the zynthian-ui session
"electra-engine" (which built M1, M2, M4, M5: `docs/zynthian-page-model.md` §11-§13). Decided by
the owner in this session: go for the in-process integration instead of hardening the
process-and-UDP interface; keep Qt (zynthian and the library use the same Qt); Lua widgets
(Custom controls with paint callbacks) must render as cells of zynthian's control grid.

## 1. Why

Today (M3/M4) each Electra source is an emulator process: one per source processor, driven over
the UDP control port, with lanes as UDP datagrams and SysEx through a separate JACK bridge
(the control port's `vmidi` cuts messages at 21000 bytes). zynthian already runs its own native
parts as ctypes libraries inside its process, each with its own JACK client (`lib_zyncore`,
zynseq, zynmixer: zynthian-ui `docs/architecture.md` §1.2). An Electra library in that style:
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
| No crash isolation: a firmware bug or a memory error takes the zynthian UI process down | the process backend stays selectable (M4's engine keeps both, §7); ASan/UBSan/TSan runs of the library's test harness; Lua errors are already caught (pcall) and logged; fuzz the SysEx/JSON entry points before switching the default |
| The host build wraps `malloc`/`free` (`CMakeLists.txt:153`, RAM model and zeroing) | the library is built without the wrap (`ZERO_MALLOC=OFF`, RAM model `unlimited`) |
| Symbol clashes (Arduino names `millis`, `micros`, the firmware's own Lua 5.4) | `-fvisibility=hidden`, a version script exporting only `ze_*`; Lua linked statically into the library with hidden symbols |
| One `QGuiApplication` per process | the library never creates one and never sets `QT_QPA_PLATFORM`; it uses zynthian's (`QCoreApplication::instance()`); without one (standalone tests) it creates an offscreen one as the emulator does now |
| Exit: the host ends with `_exit` | `ze_destroy` stops the firmware thread and JACK clients; full teardown of the firmware's static state is not attempted (one runtime per process, created once, kept until zynthian exits); sources come and go as contexts |
| Debugging inside zynthian is harder | the standalone emulator stays, as a thin front end over the same core |

## 3. Architecture

```
zynthian UI process
 ├─ zyngine/zynthian_engine_electra.py (M4)   backend "library" (default later) | "process" (today)
 │     │ ctypes
 │     ▼
 ├─ libzynelectra.so  (C API ze_*, hidden symbols)
 │     ├─ firmware thread: the firmware's loop, all contexts (one per source), timers, Lua
 │     ├─ command queue → firmware thread; replies by condition variable (sync calls)
 │     ├─ JACK: one client per source ("electra-NN", MIDI out = that context's output),
 │     │        transport from zynseq (timebase master) into the transport shims
 │     ├─ rings: lanes, value events, page-view changes (read by zynthian's ticks)
 │     └─ Lua widgets: paint callbacks recorded as display lists (§5)
 └─ Qt UI: the Electra layout; Lua widget cells show the painted buffers
```

- The **core** is the host build minus `host/linux/main.cpp`, the window front end and the
  control port: `host/bsp`, `host/ra8876` (display memory still needed by the firmware; 1×, no
  hi-res canvases), `host/storage`, `host/input` (unused inputs stay null), the firmware.
- **Card and state:** one instance directory for the runtime (`ze_create`'s `dir`), contexts in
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
Strings are UTF-8; JSON results are returned in caller-freed buffers (`ze_free`).

```c
typedef struct ze_runtime ze_runtime;

typedef struct {
    const char *dir;          /* instance directory (card, EEPROM) */
    int transport;            /* ZE_TRANSPORT_JACK | _INTERNAL | _MIDI */
    int lane_rate;            /* Hz, default 200 */
    const char *model;        /* "mk2" */
} ze_options;

ze_runtime *ze_create(const ze_options *);          /* starts the firmware thread; sync until booted */
void        ze_destroy(ze_runtime *);
const char *ze_version(void);

/* sources = contexts */
int  ze_source_load(ze_runtime *, int slot, const char *epr_path, const char *lua_path,
                    const char *jackname, int jack_out);   /* pinned; creates its JACK client */
int  ze_source_unload(ze_runtime *, int slot);
int  ze_source_foreground(ze_runtime *, int slot);   /* which context page views/events speak of */

/* the page view and input (02 52 / 14 53 / 14 55 / 14 56 semantics, docs/surface-link.md §6c) */
char *ze_page_view(ze_runtime *, int slot, int page);           /* JSON, ze_free */
int   ze_set_value(ze_runtime *, int slot, int control, const char *value_id, double display_value);
int   ze_step_value(ze_runtime *, int slot, int control, const char *value_id, int steps);
int   ze_turn_pot(ze_runtime *, int slot, int pot, int delta, int fine);
int   ze_touch_pot(ze_runtime *, int slot, int pot, int on);
int   ze_set_active_value(ze_runtime *, int slot, int control, const char *value_id);

/* events and lanes (rings; non-blocking; return the number read) */
typedef struct { int slot, control; char value_id[24]; double value; int midi_value;
                 int origin; char text[24]; } ze_value_event;
typedef struct { int slot; char name[32]; float value; } ze_lane_sample;
typedef struct { int slot, page, kind; } ze_view_event;      /* page view changed, page switched */
int ze_read_values(ze_runtime *, ze_value_event *, int max);
int ze_read_lanes(ze_runtime *, ze_lane_sample *, int max); /* latest per lane since last read */
int ze_read_view(ze_runtime *, ze_view_event *, int max);
char *ze_lanes(ze_runtime *, int slot);                     /* JSON: names, observed ranges */

/* state */
int ze_state_get(ze_runtime *, int slot, const char *path);  /* the electra-state JSON (M3) */
int ze_state_set(ze_runtime *, int slot, const char *path);

/* Lua widgets (§5) */
int ze_request_paint(ze_runtime *, int slot, int control);     /* async; "frame ready" view event */
int ze_widget_frame(ze_runtime *, int slot, int control,         /* the latest display list (§5) */
                    const void **ops, int *len, uint32_t *generation);
int ze_touch_control(ze_runtime *, int slot, int control, int event, float x, float y, int id);
int ze_pot_control(ze_runtime *, int slot, int control, int event, int delta);
```

A thin Python wrapper (`zynlibs/zynelectra/zynelectra.py`, like `zynseq.py`) loads it with
ctypes. The engine reads the rings on its existing ticks (value events → zctrls, lanes →
`ModulationSource.push`, view events → regenerate controllers).

## 5. Lua widgets in zynthian's grid

Custom controls draw through a Lua paint callback (`control:setPaintCallback`,
`apps/controller/src/Lua/luaControl.cpp:183`; run by `CustomControl::runPaintCallback`,
`Components/CustomControl.cpp:138-159`) using `graphics.*` (`src/Lua/luaGraphics.cpp`): rects,
round rects, lines, arcs, circles, triangles, text with fonts and alignments.

- **The core records, it doesn't rasterise (no Qt in the core).** `ze_request_paint` runs the
  control's paint callback on the firmware thread against a *recording* `graphics` backend:
  each call (`drawPixel`, `drawLine`, `draw/fillRect`, `draw/fillRoundRect`,
  `draw/fillTriangle`, `draw/fillCircle`, `draw/fillEllipse`, `fillCurve`, `drawArc`, `print`;
  colours resolved from `setColor`/`setBackgroundColor`/`rgb`/`blend`/`dim`) becomes an op in a
  per-widget **display list**, in the control's logical coordinates (its Electra bounds). When
  the callback returns, the list is swapped into a double buffer with a generation number and a
  "frame ready" view event is queued. `getTextWidth`/`getTextHeight` are answered from the
  Electra's own font metrics, so a script's layout matches the device.
- **Format:** a compact binary op list (opcode, ARGB colour, float coordinates, a string table
  for `print` with face/size/alignment), versioned, documented in `docs/` and read with
  `ze_widget_frame` (the pointer stays valid until the next call for that widget). A JSON dump
  for tests. A cap per frame (e.g. 4096 ops): a script that exceeds it (per-pixel drawing) gets a
  single 1× bitmap op for that frame instead.
- **Replay in a native QML item (`ElectraWidget`, C++)**, a `QQuickPaintedItem` registered as a
  QML type and loaded into zynthian's PySide app. It replays the list with QPainter at the
  cell's size and device pixel ratio (sharp at any size; re-scaling needs no Lua run), without
  per-op Python cost. It is built against **PySide's Qt**: the dynamic linker matches by soname,
  so the item's `libQt6*.so.6` resolve to the copies PySide already loaded (the wheel's on
  ZynthianOS, the system's on Nura); building against distribution Qt 6 headers works as long
  as that Qt is not newer than PySide's (Qt 6 keeps its public ABI upward compatible). To be
  verified on a ZynthianOS image in L3.
- **Fallbacks:** if the item can't be loaded, a small Python replayer (`zynelectra.py`) draws
  the same list with PySide's QPainter into the cell's image; a Tk replayer is possible later.
  Lua never runs on zynthian's UI thread in any of them.
- **Repaint:** the core marks a widget dirty when its values change or its callback calls
  `repaint()`; only dirty widgets with a visible cell are re-recorded, at most at the display
  rate.
- **Input:** touches on the cell → `ze_touch_control` → the control's `setTouchCallback`
  (DOWN/MOVE/UP, CLICK, DOUBLECLICK, with cell coordinates mapped back to the control's);
  encoder turns on the cell → `ze_pot_control` → `setPotCallback`/`setPotTouchCallback`.
  Euclidean's and Cartesian's step grids then work as zynthian cells.
- **On zynthian's side:** a cell kind "lua widget" in the Electra layout (`ElectraModel` gets
  it from the page view: a Custom control with a paint callback, its bounds giving the span),
  showing an `ElectraWidget`, forwarding touches and the encoder row.
- The same display lists can later paint Custom controls sharply in the standalone emulator's
  hi-res mode instead of upscaling the 1× drawing.

## 6. Steps

| Step | What | Where | Done when |
| --- | --- | --- | --- |
| L1 | `libzynelectra.so`: the core as a library, the C API of §4 except widgets, one source; build hygiene of §2; a Python ctypes wrapper and test harness (load Send LFO, read lanes, page view, set value, state round trip); the standalone emulator rebuilt on the same core | electra-one | the harness passes plain, ASan, TSan; the existing test suites pass on the standalone build |
| L2 | several sources in one runtime: contexts per slot, a JACK client per source, MIDI output per context, transport shared; the two transport requests (rolling `onReady`, stalled tick) | electra-one | Euclidean and Send LFO as two sources in one runtime, each on its own JACK client, both following zynseq's transport |
| L3 | Lua widgets: the recording `graphics` backend and display-list format, `ze_request_paint`/`ze_widget_frame`, touch and pot input, dirty tracking; the `ElectraWidget` QML item (C++) and the Python fallback replayer; the soname check on a ZynthianOS image | electra-one | Euclidean's grid replayed into a 300×120 item at DPR 2 matches the hi-res render; a touch toggles a step; the item loads in PySide from the wheel and from system Qt |
| L4 | the zynthian engine on the library backend (process backend kept), Lua widget cells in the Electra layout | zynthian-ui (electra-engine) | M4's three checks pass on the library backend; Euclidean's grid is a touchable cell |

L1-L3 here, L4 on zynthian's side; L1's API is reviewed by electra-engine before L2.

## 7. Open points (for electra-engine)

1. One JACK client per source inside the library (proposed, keeps zynthian's routing per
   processor), or one client with a port per source (does autoconnect's `get_ports(jackname)[0]`
   allow a port-name selector?).
2. The engine's switch: a config option, per processor, or automatic fallback to the process
   backend when the library fails to load.
3. Where the library lives on the device (`zynlibs/zynelectra/` built from electra-one, or a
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
- `libzynelectra.so` **without Qt**: runtime, MIDI, transport, lanes, values, state; the 1×
  display memory the firmware needs (`host/ra8876`) works without Qt, as the headless build shows;
- ~~`libzynelectra-paint.so`~~ (superseded, see §5): the core records Lua drawing as display
  lists; a native QML item `ElectraWidget` (C++, built against PySide's Qt, matched by soname)
  replays them, with a Python replayer as fallback. Upstream's Tk UI has no Qt. Two Qt copies in
  one process must never happen.

**B. No waiting on the UI thread.**
- Every sync call takes `timeout_ms` and returns `ZE_EBUSY`/`ZE_ETIMEDOUT`; the engine calls
  them from worker threads where possible.
- Painting is asynchronous: `ze_request_paint(rt, slot, control)`, a library-owned double
  buffer of display lists per widget read with `ze_widget_frame(rt, slot, control, &ops, &len,
  &generation)`, and a view event "frame ready" (§5: the size is the replayer's business).
- No callbacks into Python: rings only (ctypes releases the GIL during calls).

**C. MIDI in per source.** Each source's JACK client's `Port 1 in` feeds **only its own
context**, not all contexts.

**D. API details.**
- `ze_api_version()` (int) for the wrapper's check.
- Negative error codes; `ze_last_error(rt, buf, len)`.
- `ze_stats(rt)` (JSON): ring overflows, firmware thread load, JACK xruns.
- An **overflow flag per ring**: on overflow the engine re-reads page views instead of trusting
  events.
- `ze_pages(rt, slot)`: page ids, names, visibility in one call.
- A view event **"controls changed"** (Lua changed names, visibility or ranges after the load),
  so the engine regenerates its zctrls (M4's open point).
- Lane samples carry a sequence number; `ze_read_lanes` stays latest-per-lane.
- **Log lines** into a ring (`ze_read_log`) or a file in the instance directory; nothing on
  stderr.
- `ze_create` may take a while: the engine creates the runtime once, lazily, on a worker thread
  when the first Electra processor is added.

**§7 answers.**
1. One JACK client per source (autoconnect and chain routing address processors by client
   name; `get_ports(jackname)` is a regex, `[0]`); zero-padded jacknames `electra-NN`.
2. One process-wide setting `ZYNTHIAN_ELECTRA_BACKEND=process|library`; default `process` until
   L4 passes and the fuzzing is done, then `library`; automatic fallback to `process` (log line,
   one-time UI notice) if the library or `ze_create` fails.
3. A nura-builds package `electra-one` built from this repository: `/usr/lib/libzynelectra.so`
   (the `ElectraWidget` QML module beside it), the standalone `/usr/bin/electra` and its `tools/`, bundled presets in the
   system bank `<zynthian-data>/presets/electra`; zynthian-ui carries only
   `zynlibs/zynelectra/zynelectra.py`. Alpine: `cmake samurai g++ zlib-dev alsa-lib-dev
   pipewire-jack-dev`, `qt6-qtbase-dev qt6-qtdeclarative-dev` only for `ElectraWidget`.
4. Spanning widgets: ElectraModel adds row spans to its column spans; a Custom control's Electra
   bounds map to (columns, rows) of the grid (mk2: about width/170, height/100, rounded, at
   least 1×1); the packer treats a widget as its own section starting a row; the widget gets the
   encoders of the columns it spans in the active row (`ze_pot_control` with that index);
   touches in the control's logical coordinates. **The page view JSON gains each control's
   bounds (x, y, w, h in Electra pixels) and a `custom`/`hasPaint` flag.**
5. Sizes: `value_id[32]`, `text[48]`, lane `name[64]` (unescaped); value-event ring 1024 entries
   per runtime, view-event ring 256, log ring 256 lines × 160 bytes; lanes as a latest-value
   table, up to 64 per runtime; overflow sets the flag.

## 9. Notes for L3 (electra-engine, 2026-12-02)

1. **Loading `ElectraWidget`:** a qmldir module with a plugin, loaded by QPluginLoader. Besides
   the soname match, Qt rejects plugins built with a **newer** Qt minor version than the running
   one (older is fine). **Qt 6.12 is the baseline on every target** (owner, via electra-engine):
   Nura has system Qt 6.12, ZynthianOS runs PySide6 6.12 from the PyPI wheels; no 6.8 support.
   Build against Qt 6.12 headers, public API only (QQuickPaintedItem, QPainter). The ZynthianOS
   check confirms the wheel's libraries resolve. The engine detects once that the plugin doesn't load, logs it and uses the Python
   replayer.
2. **Display list format:** a version byte; per-op lengths so replayers skip unknown ops; clip
   and save/restore ops; font sizes in Electra units; the control's logical width/height in the
   header, so a replayer scales without asking the library.
3. **Colours (optional):** where the Lua code uses Electra's named colours, keep them as palette
   indexes rather than baked RGB, so zynthian's replayer can map them to theme tokens later.
