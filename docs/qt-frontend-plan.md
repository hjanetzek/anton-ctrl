# Plan: a Qt 6 Quick front end, multi-touch, and dropping SDL

Status: plan only (2026-11-21), nothing built. Target: Linux; Qt 6 (Quick, Svg) and PySide6
are available on the dev machine and the target devices (owner). mk2 behaviour is the target
(`TODO.md`).

## 1. Why

- **Multi-touch.** The firmware's own touch driver already handles five points:
  `lib/FT5x16` reads `NUM_TOUCH_POINTS` 5 with ids, and Lua has `TOUCH_POINT_1..5`. Only our
  chip stand-in reports one point (`host/input/hostinput.cpp:310`, `TD_STATUS` 0 or 1,
  touch id 0). A front end has to produce several touches. Two cases:
  - a real touchscreen on the targets;
  - a mouse on the desktop, which needs a way to place a second finger.
- **Qt is already in the process.** The hi-res display (phase 9) is QPainter on QImage
  (`host/hires/hires.cpp`). It creates an offscreen `QGuiApplication` on the firmware
  thread. With SDL beside it we have two toolkits and two event models, and the hi-res
  frame is copied from QImage into an ARGB array into an SDL texture.
- **Scaling and resizing.** SDL's logical-size handling broke input scaling (fixed in
  `b22e9f4` by drawing into explicit rectangles), and resizing is off for now. Qt Quick
  scales a scene graph with correct input mapping and device pixel ratio out of the box.
- **A touch UI for the targets.** QML gives a panel that works by finger and by mouse, and
  can grow (a settings drawer, a preset list, a MIDI monitor) without new toolkit code.

## 2. Decision: Qt Quick (QML) with a C++ backend, in process

| Option | For | Against |
| --- | --- | --- |
| **Qt Quick (QML) + C++ items, in process** (proposed) | multi-touch by `TouchHandler`/`PointHandler` or `QQuickItem::touchEvent`; hi-DPI and resizing for free; the hi-res QImage goes to the scene graph directly; one process, no added latency; tests can inject Qt events | QML is a new language in the repo; the Quick scene graph needs OpenGL/Vulkan or the software backend |
| Qt Widgets, in process | closest to today's SDL code (QPainter panel); no QML | touch handling is clumsier (`QTouchEvent` on a widget, no handlers); less suited to a finger UI on the targets |
| PySide6 front end, out of process, over the §3.11 frame/event socket | decoupled; easy to iterate; also gives other front ends | needs the socket first; frames over a socket (1.2 MB at 1×, up to 22 MB at 3×, each change); harder to test as one unit |

**Proposed:** Qt Quick in process. Shape the C++ backend (frame source, input sink) the way
§3.11's socket would expose it, so a PySide6 or remote front end can be added later on the
same interfaces.

## 3. Architecture

```
main thread (GUI)                         firmware thread
QGuiApplication + QQmlApplicationEngine   initialise(); processEvents() loop
  Main.qml: Panel { Screen, Knob×12,        hostInput* queue  <── input sink (lock, as today)
                    Button×6 }              RA8876 1×, hi-res QImage canvases
  ScreenItem (QQuickItem, C++)  <── frame source: generation counter + lock
  PanelBackend (QObject, C++): knob/button state, model, options
```

- **`QGuiApplication` on the main thread**, created in `main()` for window mode and for
  headless `--hires` (offscreen platform, as today). `hires.cpp` stops creating its own.
  Painting into a `QImage` with `QPainter` and `QFont` from the firmware thread is fine as
  long as the application object exists. Keep the locale fix (`setlocale` after
  construction).
- **`ScreenItem`** (C++ `QQuickItem`, in `host/qt/`): on each frame generation it takes the
  1× frame (RGB565 → `QImage::Format_RGB16`, no conversion) or, with `--hires N`, the hi-res
  canvas. It uploads a `QSGTexture` (`QQuickWindow::createTextureFromImage`) in
  `updatePaintNode`, so a frame is uploaded only when it changed. It also owns touch: see
  §4.
- **`PanelBackend`** (C++ `QObject`, exposed to QML): the knob angles, knob touch, button
  and touch state (from `hostPanelState()`, as `window.cpp` reads them now), and slots that
  call `hostInputPot`, `hostInputPotTouch`, `hostInputButton`, `hostInputTouch*`.
- **`Main.qml`**: the panel at its logical 1304×870 in a `Scale`d `Item`, so any window size
  keeps the aspect, and Qt maps input back.
  - `Screen` at (140, 40), 1024×600 logical.
  - 12 `Knob` items: wheel, vertical drag, Shift for fine steps, pressed = knob touch.
  - 6 `HwButton` items.
  - The keyboard map of today (1–6, Q–Y/Z, arrows, F1–F6, F12, Ctrl+Q) as `Shortcut`s or
    a `Keys` handler on the root.
- **Files:** `host/qt/frontend.cpp` (start-up, engine, the window-mode command handlers),
  `ScreenItem.cpp`, `PanelBackend.cpp`, `qml/*.qml` compiled in with `qt_add_qml_module`.
  CMake: `find_package(Qt6 COMPONENTS Gui Quick)`, and `QT` replaces the `SDL2` option.

## 4. Multi-touch

### 4.1 The firmware side (`host/input/hostinput.cpp`, the FT5x16 stand-in)

- **Model five fingers:** slots 0–4, each with id, x, y and a state (down, contact, up).
  Today there is one finger and a frame queue.
- **The register report** `requestFrom` builds, in the FT5x16's own layout:
  - `TD_STATUS` = the number of points;
  - per point at `0x03 + 6·i`: the event flag in XH bits 7–6 (00 press down, 01 lift up,
    10 contact, as `translateStateToEvent` decodes them) and the id in YH bits 7–4.

  Check the bit layout against `lib/FT5x16/FT5x16.cpp` (`getState`, `getId`, `getX`,
  `getY`) and `setup.h`. Today's report only ever sets id 0.
- **Keep today's guarantees per finger:** down and up are separate reports, so the shortest
  touch spans two of the firmware's 40 ms polls, and every report while down is a contact.
  Each finger gets its own frame sequence. Simultaneous fingers go into the same report,
  as the chip does.
- **API:**
  - `hostInputTouchDown(id, x, y)`, `hostInputTouchMove(id, x, y)`, `hostInputTouchUp(id)`;
  - today's single-finger calls become id 0.
  - `HostPanelState` carries all fingers, for the window's touch rings.
- **Control port:** `touchdown X Y [ID]`, `touchmove X Y [ID]`, `touchup [ID]`,
  `touch X Y [MS] [ID]`. Plus a convenience `pinch CX CY R0 R1 MS` (two fingers moving
  apart) for tests.

### 4.2 What the firmware does with several points (check first)

The driver queues events per point, but which consumers use more than point 0? To find
out, read:
- `TaskReadLcdTouch` / `TouchEvent` / `TouchCallback`;
- the components' `onTouch*` handlers (XY pad, pads, faders);
- the Lua touch callbacks (`setTouchCallback(control, event)`: does `event` carry an id or
  point?);
- how `TOUCH_POINT_n` is used.

mk2 presets may expect multi-touch on custom controls: Euclidean's and Cartesian's grids
use `setTouchCallback`. Collect what the firmware supports, and what mk2 scripts expect,
into `docs/mk2-lua-gaps.md` (touch section) before building the front end part. If the
firmware routes only point 0 anywhere, multi-touch is also a firmware change (mk2 behaviour
is the target, so that's allowed).

### 4.3 The front end side

- **A real touchscreen:**
  - `ScreenItem::touchEvent(QTouchEvent*)`, or a `PointHandler` per point in QML. Each
    `QEventPoint` id maps to a free slot 0–4: the first point takes 0, a sixth one is
    ignored.
  - Positions are mapped from item coordinates to the 1024×600 screen.
  - Touches on knobs and buttons go to those items. A finger on a knob is knob touch and
    drags turn it, so two-handed knob plus screen works on a touchscreen.
- **A mouse on the desktop:**
  - left button = finger 0 (as today);
  - Ctrl+click places a **pinned finger** (a ring stays drawn) that remains down until
    Ctrl+clicked again; up to four pinned fingers;
  - a drag with Shift+Ctrl moves the nearest pinned finger;
  - optionally a "pinch" mode: Alt+drag moves two fingers symmetric about the press
    point.

  The rings show every finger with its slot number.
- **QML synthesises mouse from touch and vice versa.** Accept touch in `ScreenItem` and
  ignore the synthesised mouse, so a touch isn't counted twice.

## 5. Tests and tooling

- **Window mode without a display:** `QT_QPA_PLATFORM=offscreen` replaces SDL's dummy
  driver.
- **`winput` over the control port:** reimplemented by posting Qt events on the GUI thread:
  - `QMouseEvent` for click, press, release and move;
  - `QWheelEvent`;
  - `QKeyEvent` for key, keydown and keyup;
  - a new `touch` verb with `QTouchEvent` from a registered `QPointingDevice` of type
    TouchScreen (`QWindowSystemInterface::handleTouchEvent` for realistic delivery).
- **`wscreenshot`:** `QQuickWindow::grabWindow()` captures the window as shown, hi-res
  included. That fixes the TODO item about the 1× window capture. `wpixel` reads that
  image.
- **Sims:**
  - `tests/window.sim` stays and runs against the Qt window.
  - New `tests/multitouch.sim`:
    - two `touchdown`s with ids, then moves, then ups, checked in the log: the driver's
      events per point and the firmware's reaction;
    - a two-finger gesture on an XY pad or a custom control with a Lua touch callback
      that logs ids;
    - window mode: a `winput touch` with two points.
  - Every existing sim must pass unchanged in headless mode, which doesn't touch the front
    end, and with `EXTRA_OPTIONS="--hires 2"`.
- **Manual:** `README` gets the key and mouse map, plus "on a touchscreen: …".

## 6. Steps

| # | Step | Done when |
| --- | --- | --- |
| Q0 | **Spike** (a day, done 2026-11-22: see Q0 result below): `QGuiApplication` moved to the main thread, a `QQuickWindow` with `ScreenItem` showing the 1× and hi-res frames, mouse = finger 0. Measure the frame upload cost at 1× and 3× (only on change). | the screen shows and responds to mouse touch; firmware and hi-res behave as before; the upload cost is noted |
| Q1 | **Parity with the SDL window** (done 2026-11-22, see Q1 result): the panel in QML (knobs, buttons, rings, selection dot), the keyboard map, F12, `--scale`, **resizable** (ticks the TODO item), touch and knob mapping at any size and DPR | by hand: everything in the README's key table works at several window sizes, and on a hi-DPI screen |
| Q2 | **Test parity** (done 2026-11-23, see Q2 and Q3 result): `winput`, `wscreenshot` and `wpixel` on Qt; the offscreen platform in `tests/run.sh` (`# window` scripts) | `tests/window.sim` passes on the Qt front end, also under ASan (with suppressions for Qt if needed) |
| Q3 | **Drop SDL** (done 2026-11-23): remove `host/linux/window.cpp`'s SDL code, the `SDL2` CMake option and its docs; keep only the Qt front end | the build has no SDL dependency, and every sim and alsa.sh passes |
| Q4 | **Multi-touch, firmware side:** five fingers in `hostinput.cpp`, the FT5x16 report with ids, the control-port commands, plus the investigation of §4.2 and any firmware change it calls for | `tests/multitouch.sim` (headless) passes: two points reach the driver with their ids, and a two-point gesture reaches its consumer |
| Q5 | **Multi-touch, front end:** touchscreen points → slots; mouse pinned fingers and pinch mode; rings for every finger; `winput touch` | `multitouch.sim`'s window part passes; by hand on a touchscreen: two fingers on the screen, and finger plus knob |
| Q6 | **Optional:** the frame/event socket (§3.11) on the same backend interfaces, and a small PySide6 client as a proof | a PySide6 window shows the screen and sends touches |

### Q0 result (2026-11-22)

**Done:** `--ui qt` (SDL stays the default) opens a resizable `QQuickWindow` from
`Main.qml` (module `Electra`, compiled in with `qt_add_qml_module`), showing a C++
`ScreenItem` (`host/qt/ScreenItem.cpp`): the 1× frame as `QImage::Format_RGB16` with no
conversion on our side, or with `--hires N` the render thread's published canvas, taken
without a copy (`hiresFetchImage`, implicitly shared). A texture is made in
`updatePaintNode` only for a new generation. The mouse is finger 0, mapped from the item to
1024×600; the item is the largest 1024:600 rectangle the window holds, centred, so resizing
keeps the aspect and touch stays right. The one `QGuiApplication` is made in `main()` on the
main thread (`host/qt/qtapp.cpp`, the locale fix kept): the desktop's platform for `--ui qt`,
offscreen for `--hires` alone (headless or beside SDL). For tests without a display:
`QT_QPA_PLATFORM=offscreen` and control-port verbs shaped for Q2 — `winput press|release|
move X Y`, `click X Y [MS]`, `resize W H` (Qt mouse events posted to the window, window
pixels), `wscreenshot FILE` and `wpixel X Y` (`QQuickWindow::grabWindow()`, hi-res
included), `wstats` (the upload statistics below).

**Two fixes it needed in what feeds a window** (they help SDL too):

- `hostPanelPublish()` copied the 1× frame pixel by pixel through `hostPanelPixel()`, 60 times
  a second: 70% of an idle Qt process. It copies rows now, and a frame equal to the last one
  gets no new generation, so an idle panel uploads nothing.
- `QGuiApplication`'s own memory counted against the RAM model when made before the firmware
  thread was known; under xcb (≈500 KB) the stress preset no longer loaded ("too large").
  Made under `HostHeapUncounted` now.

**Found on the way:** the fader's detail view drew the small fader on the hi-res display
(`FaderDetailControl` inherited `FaderControl::paintHiRes()`; since phase 9): a grab of the
Qt window at `--hires` showed it; fixed (the detail's own drawing at N×). The hi-res walker
screenshots of fader details change accordingly; every other 1× and hi-res walker screenshot
is identical, apart from the memory gauge, which follows the heap and differs between runs.
The walker pressed the left top and right bottom buttons in one go before the windows, and
sometimes the window came up over control set 2: it waits between them now.

**Measurements** (this machine; stress-max; 5 s each: idle, 100 knob steps at 20 Hz,
16 page switches at 3 Hz; CPU of the whole process; upload frame = from
`beforeSynchronizing` to `afterRendering` of a frame that sets a new texture; the window at
N× its size with `--hires N`):

| Front end, scene graph | N | CPU idle | CPU knobs | CPU pages | upload frame avg / max (ms) |
| --- | --- | --- | --- | --- | --- |
| headless (no window), reference | 1 | 3.0% | 3.0% | 3.4% | – |
| headless `--hires`, reference | 2 / 3 | 3.0% / 3.0% | 4.6% / 6.5% | 8.3% / 12.1% | – |
| Qt, offscreen platform (software) | 1 | 4.4% | 5.2% | 6.3% | 0.27 / 0.63 |
| | 2 | 4.4% | 7.9% | 11.9% | 1.24 / 2.29 |
| | 3 | 4.2% | 11.2% | 18.3% | 2.85 / 6.18 |
| Qt, xcb on Xvfb, `QT_QUICK_BACKEND=software` | 1 | 4.2% | 5.3% | 6.5% | 0.34 / 0.52 |
| | 2 | 4.4% | 7.8% | 11.7% | 1.31 / 2.04 |
| | 3 | 4.8% | 11.5% | 18.3% | 2.93 / 5.08 |
| Qt, xcb on Xvfb, RHI OpenGL on llvmpipe (no GPU) | 1 | 4.8% | 12.6% | 21.5% | 0.60 / 0.78 |
| | 2 | 4.6% | 44.9% | 68.0% | 2.18 / 5.29 |
| | 3 | 4.4% | 96.7% | 145.7% | 3.46 / 10.88 |
| SDL, dummy video driver | 1 | 23% | 24% | 23% | – |
| SDL, x11 on Xvfb (its GL renderer on llvmpipe) | 1 / 3 | 194% / 936% | 195% / 831% | 195% / 766% | – |

- Uploads happen only on change: 0 while idle; at 1× one per changed frame (39 in the knob
  phase), with `--hires` one per published canvas (56: the hi-res side publishes whenever
  it drew, even the same pixels). `createTextureFromImage` itself takes 0.005 ms; the copy
  to the texture happens in the render pass, which the upload frame figure contains.
- The SDL window composes and presents the whole panel every 16 ms whether or not anything
  changed; that, not the frame copy, is its cost.
- Not measured: a real GPU. There is no GPU-backed surface without a display here, and I did
  not open windows on the desktop in use. By hand: `build/electra --card DIR --ui qt
  --hires 3`, turn knobs and switch pages for a while, then `tools/electra_ctl.py wstats`
  (the figures since the last call) and `top` for the CPU.
- `QSG_RHI_BACKEND=vulkan` with the offscreen platform crashes inside Qt (no Vulkan surface
  there); with a display it is Qt's choice as usual.

**Recommendation for Q1:** go ahead with Qt Quick. The software backend is a fallback good
enough for every scale (3 ms a frame and 18% CPU at 3× while switching pages, about what the
hi-res rendering costs anyway); RHI on a real GPU should only be cheaper. Without a GPU, RHI
on llvmpipe is the one bad case (146% CPU at 3×): prefer the software backend when Qt reports
a software rasteriser (`QQuickWindow::graphicsApi()`/renderer string at start-up), or
document `QT_QUICK_BACKEND=software`. In Q1, also: wake the item from the firmware's publish
(a queued call) instead of polling at 120 Hz, and let the hi-res side skip a publish whose
canvas did not change in pixels. Dirty-rectangle uploads are not needed at these costs.

### Q1 result (2026-11-22)

**Done:**
- **The panel in QML** (`host/qt/qml/Main.qml`, `Knob.qml`, `HwButton.qml`) at its logical
  1304×870 in a scaled `Item`, laid out as `host/linux/window.cpp`: the screen with its
  bezel at (140, 40), 12 knobs (cap, pointer at the decoder's angle, blue ring while touched,
  a dot under the selected one; pressed = knob touch, dragging up turns clockwise a quarter
  step per 4 pixels, the wheel a step a click, Shift fine), the 6 buttons (drawn down while
  the firmware sees them down), and the touch ring. `PanelBackend` (a QML singleton) reads
  `hostPanelState()` and queues input as the SDL window does.
- **Keys:** the SDL window's map (1–6, Q–Y and Z, arrows, F1–F6, F12 = `window-N.png` of the
  window grab, Ctrl+Q), `--scale` (never larger than the desktop, as SDL).
- **Resizable** at any size and device pixel ratio: everything maps through the panel item's
  transform, so touch, knobs and buttons stay where they are shown
  (`tests/qtwindow.sim`, now `tests/window.sim`, resizes to tall and to wide shapes; `tests/qtwindow-dpr.sim` runs at
  `QT_SCALE_FACTOR=2`).
- **Q0's recommendations:** the window wakes on the firmware's publish and on the hi-res
  renderer's (`hiresSetPublishCallback`), a queued call with at most one waiting, instead of
  a 120 Hz timer; a hi-res canvas whose pixels did not change is not published again; and
  where OpenGL is a software rasteriser (checked once with an offscreen GL context before the
  window exists), Qt's software scene graph is used: on Xvfb at 3× while switching pages,
  20% CPU instead of 146%.
- **Tests:** `winput` on the Qt window takes the panel's logical pixels, as SDL's did
  (`press|release|move X Y [fine]`, `click X Y [MS]`, `wheel X Y N [fine]`,
  `key|keydown|keyup NAME` with SDL's or Qt's key names, `resize W H`); `wpixel X Y` is
  logical too. `tests/qtwindow.sim` is `tests/window.sim` step by step plus a knob drag and
  two resizes; `tests/run.sh` reads `# env:` for a script's environment.

**Costs now** (the whole panel at N×, offscreen software; idle / knobs / pages): 1× 4.4 / 5.6 /
6.1% CPU, upload frame 0.32 ms; 3× (a 3912×2610 window) 4.4 / 12.3 / 20.0%, 4.3–4.5 ms.
Frames without an upload (a knob's pointer moving) take 0.1–0.25 ms.

**Left for the user (by hand):** a desktop session and a hi-DPI screen; real-GPU numbers.

### The compact panel (2026-11-22, after Q1)

`--panel compact`: one row of 6 encoders, 6 row buttons on the left beside the screen rows
of the mk2's 6×6 grid (row r's band at screen y 25 + 6 + 90 r), and the 3 right buttons. The
rows were first muxed in the host; since the surface contract (`docs/surface-link.md` §6b)
the active row is the firmware's: a row button asks for it (`hostRequestRow`, applied on
the firmware thread as the device's own change), and `host/linux/panelmux.cpp` routes the
6 encoders and their touch to the active row's half, read back in
`host/bsp/hostcontrolset.cpp`. `--rows marker|button` turns the firmware's dimming of the other sets off
by imposing `activeControlSetType` none (firmware: `PageView::controlSetType()`, host only;
the dimming behind windows is `dimAll` and stays) and marks the active row in QML: a bar on
the bezel and a thin frame (the normal panel: the set's two rows), and/or the row's (set's)
button lit. Tests: `tests/qtwindow-compact.sim` (encoder turns checked by the CC the grid
preset gives each cell), `tests/qtwindow-rows.sim`.

### Q2 and Q3 result (2026-11-23)

**Q2, test parity:** `tests/run.sh` runs a `# window` script (and a `# qt` one, the older
marker) on the Qt window, `QT_QPA_PLATFORM=offscreen`, with the script's `# env:`.
`tests/window.sim` is the former SDL test on the Qt window, merged with `qtwindow.sim`: the
screen by `wpixel`, the wheel, a button by click and by key, knob touch and its ring, the
arrows, fine wheel steps, a knob drag, the long touch's detail and closing it, F12
(`window-N.png`, written to `$ELECTRA_SCREENSHOT_DIR` when set and announced in the firmware
log), `wscreenshot`, two resizes and `wstats`. With `qtwindow-compact.sim`, `-rows.sim` and
`-dpr.sim` every window sim passes plain, under ASan, and under TSan with
`tests/tsan.supp` (no race reports).

**Q3, SDL dropped:**
- Removed: `host/linux/window.cpp` and `window.h` (the SDL window, its `winput`,
  `wscreenshot`, `wpixel`), the SDL2 lookup and `HOST_WITH_WINDOW` in CMake, `hiresFetch()`
  (the hi-res frame copied for SDL; the Qt window takes `hiresFetchImage()`), the SDL branch
  of `main.cpp` and `control.cpp`, and the SDL run in `tests/run.sh`.
- Kept, and used by the Qt window: the panel state (`hostPanelState`), the 1× publish and
  fetch (`hostPanelPublish`/`hostPanelFetch`), the input queue, `panelmux`; nothing else
  used SDL (checked: the host's sources, the tools, the tests).
- The window is the Qt one by default; `--ui qt` is still accepted, `--ui sdl` is refused
  with a message. `--panel compact` needs no `--ui` any more.
- Without Qt 6 Quick (or without Qt 6 at all) the build is headless only: CMake says so, and
  window mode exits with "built without Qt 6 Quick: no window; run with --headless"; the
  window sims SKIP. The window commands answer "no window" when headless.
- The SDL-specific numbers above (Q0's table) are history.

### 6a. Decoupling rendering from processing (alongside Q0–Q2)

The front end is already off the firmware thread. The rest of the rendering isn't:

| Layer | Today | Decoupling |
| --- | --- | --- |
| Hi-res (QPainter in `hostDrawHook`) | synchronous in the firmware thread; a stress-max page switch takes 51–61 ms instead of 25 ms | **R1:** record the operations per frame, replay them on a render thread. The firmware never reads the hi-res canvases, so no barriers are needed. The render thread hands its finished canvas to `ScreenItem` (generation counter), which is Q0's frame source |
| 1× RA8876 (16 MB display memory) | synchronous in the firmware thread | **R3, optional:** a chip thread with a command queue. Reads (`readRAM*`, `readRamBulk`, BTE from memory) wait until the queue is drained; `waitForStatus` is the natural sync point, as on the real chip, which draws in parallel with the MCU. Small gain on a PC |
| The firmware's painting (`repaintGraphics` → `Component::paint` → `LookAndFeel`, Lua paint callbacks) | a cooperative task; since R5 the timers (MIDI in, the router, the internal clock, the USB output) run from inside its display operations, and only a SysEx waits for the end of a repaint | **R4, optional:** an mk2-style display thread under a model and Lua lock with frame skipping (the mk2 docs: a paint callback runs on a display thread and skips the frame if the lock isn't free within 20 ms). A firmware change to the core's threading |

Order: R1 with or right after Q0 (it shapes the frame source). **R2:** profile a 1× page
switch, then do R3 and R4 only if the numbers show repaints hurt MIDI or Lua timing. Done
when: with `--hires 3`, the longest main-loop pass on a stress-max page switch equals the
1× figure, and the phase 9 pixel-identity checks still pass (1× unchanged, hi-res frames
identical after replay).

**When to drop SDL:** right after Q2. Keeping SDL beyond that means two input paths, two
`winput` implementations and two screenshot paths to keep in step, while the multi-touch
work (Q4–Q5) would have to be done twice or SDL would fall behind. SDL2 can do multi-touch
(`SDL_FINGERDOWN`), but it offers nothing Qt doesn't, and Qt is already required for
hi-res. If Q0 shows a blocker (e.g. no GPU on a target and the software scene graph too
slow), stop and re-plan before Q1. The software backend (`QT_QUICK_BACKEND=software`) is
the first fallback to try.

## 7. Risks and open questions

- **The Quick scene graph on the targets.** OpenGL ES is fine on most ARM boards; otherwise
  the software backend. Measure in Q0 with the 3× canvas: 3072×1800 is 22 MB per upload.
  Uploading only on a new generation, and only the dirty rectangle, keeps it cheap
  (`hostDrawHook` already knows the dirty areas).
- **`QGuiApplication` and the firmware thread.** Moving the application to the main thread
  must not change hi-res output. The phase 9 pixel-identity checks (walker 1× with and
  without `--hires`, `tests/hires.sim`) catch regressions.
- **Headless mode:** stays SDL-free and Quick-free; it only uses `QGuiApplication`
  offscreen when `--hires` is given, as today.
- **ASan with Qt.** Qt's own leaks and suppressions: keep the leak check off for Qt
  (`detect_leaks=0` or a suppression file), as most Qt projects do.
- **QML in the repo:** small, declarative, compiled into the binary (`qt_add_qml_module`),
  so there are no loose files at run time.
- **Open:**
  - Do the targets have touchscreens (which ones, how many points)?
  - Should the mouse multi-touch emulation be part of Q5 or wait until someone needs it?
  - Is a settings and preset drawer in QML wanted? It would also host the `--load` item
    from TODO.md.
