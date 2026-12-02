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
 │     └─ Lua widget painter: QPainter into caller-provided buffers (§5)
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
int ze_paint_control(ze_runtime *, int slot, int control, int width, int height, float scale,
                     void *argb32, int stride);   /* sync; 0 = painted, 1 = unchanged since last */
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

- **A QPainter backend for `graphics.*`:** `ze_paint_control` runs that control's paint
  callback on the firmware thread with `graphics.*` bound to a QPainter on a QImage that wraps
  the caller's buffer, sized to the zynthian cell (width × height, `scale` for the device
  pixel ratio). The callback sees the control's logical size (its Electra bounds) and the
  painter maps it to the cell, so it draws sharp at any size. The hi-res renderer's QPainter
  primitives (`host/hires/hires.cpp`) are the starting point; text uses the same font mapping.
- **Repaint:** the library marks a widget dirty when its values change or its callback calls
  `repaint()`; `ze_paint_control` returns 1 (unchanged) otherwise, so zynthian can poll
  cheaply. A view event tells zynthian which widgets to repaint.
- **Input:** touches on the cell → `ze_touch_control` → the control's `setTouchCallback`
  (DOWN/MOVE/UP, CLICK, DOUBLECLICK, with cell coordinates mapped back to the control's);
  encoder turns on the cell → `ze_pot_control` → `setPotCallback`/`setPotTouchCallback`.
  Euclidean's and Cartesian's step grids then work as zynthian cells.
- **On zynthian's side:** a cell kind "lua widget" in the Electra layout (`ElectraModel` gets
  it from the page view: a Custom control with a paint callback), a QML item showing the
  buffer as a texture, forwarding touches and the encoder row.
- The same backend can later paint Custom controls in the standalone emulator's hi-res mode
  (phase 9) instead of upscaling the 1× drawing.

## 6. Steps

| Step | What | Where | Done when |
| --- | --- | --- | --- |
| L1 | `libzynelectra.so`: the core as a library, the C API of §4 except widgets, one source; build hygiene of §2; a Python ctypes wrapper and test harness (load Send LFO, read lanes, page view, set value, state round trip); the standalone emulator rebuilt on the same core | electra-one | the harness passes plain, ASan, TSan; the existing test suites pass on the standalone build |
| L2 | several sources in one runtime: contexts per slot, a JACK client per source, MIDI output per context, transport shared; the two transport requests (rolling `onReady`, stalled tick) | electra-one | Euclidean and Send LFO as two sources in one runtime, each on its own JACK client, both following zynseq's transport |
| L3 | Lua widgets: the QPainter backend for `graphics.*`, `ze_paint_control`, touch and pot input, dirty tracking | electra-one | Euclidean's grid painted into a 300×120 buffer at scale 2 matches the hi-res render; a touch toggles a step |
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
- `libzynelectra-paint.so` (optional) for the Lua widget painter, linked against the **same Qt
  PySide uses**: on Nura the system Qt 6.12; on ZynthianOS PySide6 comes from PyPI wheels with
  their own Qt, so the painter is built against the wheel's Qt or skipped (the widget falls back
  to a plain cell). Upstream's Tk UI has no Qt. Two Qt copies in one process must never happen.

**B. No waiting on the UI thread.**
- Every sync call takes `timeout_ms` and returns `ZE_EBUSY`/`ZE_ETIMEDOUT`; the engine calls
  them from worker threads where possible.
- Painting is asynchronous: `ze_request_paint(rt, slot, control, w, h, scale)`, a library-owned
  double buffer per widget read with `ze_widget_frame(rt, slot, control, &ptr, &stride,
  &generation)`, and a view event "frame ready". A sync variant stays for tests.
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
   (+ `-paint.so`), the standalone `/usr/bin/electra` and its `tools/`, bundled presets in the
   system bank `<zynthian-data>/presets/electra`; zynthian-ui carries only
   `zynlibs/zynelectra/zynelectra.py`. Alpine: `cmake samurai g++ zlib-dev alsa-lib-dev
   pipewire-jack-dev`, `qt6-qtbase-dev` only for the painter.
4. Spanning widgets: ElectraModel adds row spans to its column spans; a Custom control's Electra
   bounds map to (columns, rows) of the grid (mk2: about width/170, height/100, rounded, at
   least 1×1); the packer treats a widget as its own section starting a row; the widget gets the
   encoders of the columns it spans in the active row (`ze_pot_control` with that index);
   touches in the control's logical coordinates. **The page view JSON gains each control's
   bounds (x, y, w, h in Electra pixels) and a `custom`/`hasPaint` flag.**
5. Sizes: `value_id[32]`, `text[48]`, lane `name[64]` (unescaped); value-event ring 1024 entries
   per runtime, view-event ring 256, log ring 256 lines × 160 bytes; lanes as a latest-value
   table, up to 64 per runtime; overflow sets the flag.
