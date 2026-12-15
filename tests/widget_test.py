#!/usr/bin/env python3
"""widget_test.py - the Lua widgets' replayers (L3, docs/display-list.md):
the AntonWidget QML module (build/qml) and the Python replayer
(zynlibs/anton/anton_widget.py), in one PySide6 process with
libanton.so, as zynthian will run them:

- the module loads into PySide6's QML engine (import AntonWidget), its
  NEEDED Qt libraries are libQt6*.so.6 sonames only, and in the process every
  libQt6 is mapped once, from PySide's own Qt (the system's here; with
  --python a venv's PySide6 wheel runs the same check in a child);
- frames recorded by the library: a step grid's PATTERNS (and its QUICK
  MODE: STEP GRID's, tests/fixtures/stepgrid, and Euclidean 1.2's with
  data/), every widget of the gallery's custom page (every graphics.* call),
  the widget fixture's PIXELS (the op cap's bitmap);
- each replayed by the item (an offscreen QQuickView at device pixel ratio 2,
  grabbed) and by the Python replayer at the same size and ratio: the step
  grids at 300 x 120, the others at their own logical size;
- both compared with each other and with the emulator's hi-res render of the
  same control (build/anton --hires 2, cropped from the frame at the
  control's bounds, scaled to the item's pixels where the size differs).
  The metric: the mean absolute difference per channel (0-255) and the share
  of pixels that differ by more than 64 in some channel;
- text beyond ASCII (the text fixture: UTF-8, DEL, a control character):
  drawn as the unit draws it, a space per byte - the item, the Python
  replayer and the emulator each draw UTF8 exactly as they draw ASCII, the
  same text with spaces;
- an unknown op in a step grid's frame skipped by the item (and the picture
  unchanged); clip, save and restore (a list made by hand); a theme
  replacing the palette's colours;
- a mouse click on the item: touched(Down, Up, Click) in the frame's logical
  coordinates; a press held 600 ms: Down, Long (while held), Up, no Click.

The images go to tests/build/widgets/ (NAME-item.png, NAME-python.png,
NAME-hires.png). The step grid checks run on STEP GRID (ours, made for CI:
tools/make_ci_fixtures.py) always and on Euclidean 1.2 too when data/ (or
$ANTON_DATA) has it; without it Euclidean's part is reported as SKIP.

    tests/widget_test.py [--lib build/libanton.so] [--qml build/qml]
                         [--anton build/anton] [--python VENV/bin/python]
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton as z  # noqa: E402
import anton_widget as zw  # noqa: E402

DATA = Path(os.environ.get("ANTON_DATA", REPO / "data"))
EUCLIDEAN = DATA / "Euclidean 1.2.eproj"
STEPGRID = HERE / "fixtures" / "stepgrid" / "stepgrid.epr"
# the step grids: slot, preset, PATTERNS' logical size, and a point of a
# hit of channel 1 filled in BLUE (palette 3) there
GRIDS = [{"slot": 1, "path": EUCLIDEAN, "name": "Euclidean", "size": (981, 416),
          "blue": (190, 26)},  # channel 1's fifth step
         {"slot": 5, "path": STEPGRID, "name": "STEP GRID", "size": (981, 416),
          "blue": (91, 52)}]   # channel 1's first step
GALLERY = HERE / "fixtures" / "gallery" / "gallery-custom.epr"
WIDGETS = HERE / "fixtures" / "widgets" / "widgets.epr"
TEXT = HERE / "fixtures" / "widgets" / "text.epr"
OUT = HERE / "build" / "widgets"
# the firmware's window starts 25 pixels down the screen (the status bar):
# a control's bounds are the window's
WINDOW_Y = 25
DPR = 2

failures = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


# --- the plugin in this process ------------------------------------------------

def qt_mappings():
    """soname -> the set of files of the libQt6 libraries mapped in this process."""
    found = {}
    for line in open("/proc/self/maps"):
        path = line.split()[-1] if len(line.split()) >= 6 else ""
        name = os.path.basename(path)
        if name.startswith("libQt6") and ".so" in name:
            soname = name[:name.index(".so") + 3] + ".6"
            found.setdefault(soname, set()).add(os.path.realpath(path))
    return found


def needed(path):
    out = subprocess.run(["readelf", "-d", str(path)], capture_output=True, text=True).stdout
    return [line.split("[")[1].split("]")[0] for line in out.splitlines() if "NEEDED" in line]


def check_plugin(qml_dir, engine_check=True):
    """The module loads; one copy of each Qt library, PySide's. Returns the
    QQmlEngine's component for an AntonWidget."""
    from PySide6 import QtCore, QtQml
    import PySide6
    plugin = Path(qml_dir) / "AntonWidget" / "libantonwidget.so"
    sonames = needed(plugin)
    qt = [n for n in sonames if n.startswith("libQt6")]
    check(qt and all(n.endswith(".so.6") for n in qt)
          and not any("anton" in n or "lua" in n.lower() for n in sonames),
          "the plugin needs %s (no libanton, no Lua)" % qt)
    engine = QtQml.QQmlEngine()
    engine.addImportPath(str(Path(qml_dir).resolve()))
    component = QtQml.QQmlComponent(engine)
    component.setData(b"import QtQuick\nimport AntonWidget\nAntonWidget {}\n", QtCore.QUrl())
    item = component.create()
    check(item is not None and not component.errors(),
          "import AntonWidget in PySide6 %s (Qt %s): %s" % (
              PySide6.__version__, QtCore.qVersion(),
              [e.toString() for e in component.errors()] or "an AntonWidget"))
    mapped = qt_mappings()
    pyside_core = None
    for name in mapped.get("libQt6Core.so.6", ()):
        pyside_core = name
    single = all(len(files) == 1 for files in mapped.values())
    directory = os.path.dirname(pyside_core) if pyside_core else None
    same = all(os.path.dirname(next(iter(files))) == directory for files in mapped.values())
    check(single and same and all(n in mapped for n in qt),
          "one copy of each Qt library in the process, all from %s (%d mapped, the plugin's %s "
          "among them)" % (directory, len(mapped), ", ".join(qt)))
    return engine, item


# --- images ----------------------------------------------------------------------

def compare(a, b):
    """(mean absolute difference per channel, share of pixels off by > 64)"""
    from PySide6 import QtGui
    a = a.convertToFormat(QtGui.QImage.Format_RGB32)
    b = b.convertToFormat(QtGui.QImage.Format_RGB32)
    if a.size() != b.size():
        return 255.0, 1.0
    pa = bytes(a.constBits())[:a.width() * a.height() * 4]
    pb = bytes(b.constBits())[:b.width() * b.height() * 4]
    try:
        import numpy
        x = numpy.frombuffer(pa, numpy.uint8).reshape(-1, 4)[:, :3].astype(numpy.int16)
        y = numpy.frombuffer(pb, numpy.uint8).reshape(-1, 4)[:, :3].astype(numpy.int16)
        d = numpy.abs(x - y)
        return float(d.mean()), float((d.max(axis=1) > 64).mean())
    except ImportError:
        total = 0
        bad = 0
        for i in range(0, len(pa), 4):
            d = (abs(pa[i] - pb[i]), abs(pa[i + 1] - pb[i + 1]), abs(pa[i + 2] - pb[i + 2]))
            total += d[0] + d[1] + d[2]
            bad += max(d) > 64
        n = len(pa) // 4
        return total / (3 * n), bad / n


class ItemRenderer:
    """An AntonWidget in an offscreen QQuickView at the device pixel ratio
    (QT_SCALE_FACTOR, set before the application)."""

    def __init__(self, qml_dir):
        from PySide6 import QtCore, QtGui, QtQml, QtQuick
        self.QtCore, self.QtGui = QtCore, QtGui
        self.view = QtQuick.QQuickView()
        self.view.engine().addImportPath(str(Path(qml_dir).resolve()))
        self.view.setColor(QtGui.QColor("black"))
        self.view.setResizeMode(QtQuick.QQuickView.SizeRootObjectToView)
        self.qml = Path(tempfile.mkdtemp(prefix="widget-qml-")) / "item.qml"
        self.qml.write_text("import QtQuick\nimport AntonWidget\nAntonWidget {}\n")
        self.view.setSource(QtCore.QUrl.fromLocalFile(str(self.qml)))
        self.item = self.view.rootObject()
        self.touches = []
        self.item.touched.connect(lambda e, x, y, i: self.touches.append((e, x, y, i)))
        self.view.show()

    def render(self, data, width, height):
        self.view.resize(width, height)
        self.item.setProperty("frame", self.QtCore.QByteArray(data))
        app = self.QtGui.QGuiApplication.instance()
        for _ in range(5):
            app.processEvents()
        return self.view.grabWindow()


def hires_frames(anton, presets, work):
    """The emulator's hi-res frames (2x) of each preset on screen: {slot: QImage}."""
    from PySide6 import QtGui
    card = work / "hires-card"
    subprocess.run([str(REPO / "tools" / "mkcard.sh"), str(card)], check=True,
                   stdout=subprocess.DEVNULL)
    port = 5180 + os.getpid() % 300
    log = open(work / "hires.log", "w")
    # --rows marker: no control dimmed outside the active control set (the
    # widgets have no control sets)
    process = subprocess.Popen([str(anton), "--headless", "--no-alsa", "--hires", "2", "--port",
                                str(port), "--card", str(card), "--rows", "marker"],
                               stdout=log, stderr=log)
    ctl = [sys.executable, str(REPO / "tools" / "anton_remote.py"), "--port", str(port)]

    def ask(*words):
        return subprocess.run(ctl + list(words), capture_output=True, text=True).stdout.strip()
    frames = {}
    try:
        for _ in range(100):
            if ask("--timeout", "0.2", "ping"):
                break
            time.sleep(0.1)
        time.sleep(1.0)
        for slot, preset in presets:
            # the control port's load takes a path without spaces
            copy = work / ("hires-%d%s" % (slot, preset.suffix))
            shutil.copy(preset, copy)
            if preset.with_suffix(".lua").exists():
                shutil.copy(preset.with_suffix(".lua"), copy.with_suffix(".lua"))
            reply = ask("load", str(copy), str(slot))
            time.sleep(2.5)
            file = work / ("hires-%d.png" % slot)
            shot = ask("screenshot", str(file), "hires")
            frames[slot] = QtGui.QImage(str(file))
            check(reply.startswith("ok") and shot.startswith("ok") and not frames[slot].isNull(),
                  "hi-res frame of %s: %s" % (preset.name, frames[slot].size().toTuple()))
        ask("quit")
    finally:
        try:
            process.wait(10)
        except subprocess.TimeoutExpired:
            process.kill()
    return frames


def crop(frame, bounds, size):
    """The control's 2x picture out of the hi-res frame, scaled to size (pixels)."""
    from PySide6 import QtCore
    x, y, w, h = bounds
    piece = frame.copy(x * 2, (y + WINDOW_Y) * 2, w * 2, h * 2)
    if (piece.width(), piece.height()) != size:
        piece = piece.scaled(size[0], size[1], QtCore.Qt.IgnoreAspectRatio,
                             QtCore.Qt.SmoothTransformation)
    return piece


# --- the test ------------------------------------------------------------------

def venv_check(python, qml_dir):
    """The plugin check in another interpreter (a venv's PySide6 wheel)."""
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen")
    result = subprocess.run([python, str(Path(__file__).resolve()), "--plugin-only",
                             "--qml", str(qml_dir)], capture_output=True, text=True, env=env)
    for line in result.stdout.splitlines():
        if line.startswith(("ok", "FAIL")):
            check(line.startswith("ok"), "[%s] %s" % (python, line[5:]))
    check(result.returncode == 0, "the check in %s: exit %d %s" % (python, result.returncode,
                                                                  result.stderr[-500:]))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--qml", default=str(REPO / "build" / "qml"))
    parser.add_argument("--anton", default=str(REPO / "build" / "anton"))
    parser.add_argument("--python", action="append", default=[],
                        help="also check the plugin under this interpreter (a venv's PySide6)")
    parser.add_argument("--plugin-only", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    os.environ["QT_SCALE_FACTOR"] = str(DPR)
    from PySide6 import QtGui
    app = QtGui.QGuiApplication(sys.argv[:1])

    print("-- the module")
    check_plugin(args.qml)
    if args.plugin_only:
        renderer = ItemRenderer(args.qml)
        image = renderer.render(zw_sample(), 40, 20)
        check(image.width() == 40 * DPR and image.pixelColor(10, 10).red() > 200,
              "an AntonWidget draws: %s" % (image.size().toTuple(),))
        return 1 if failures else 0
    for python in args.python:
        print("-- the module under %s" % python)
        venv_check(python, args.qml)
    grids = [g for g in GRIDS if g["path"].exists()]
    if not EUCLIDEAN.exists():
        print("SKIP Euclidean's frames, unknown op, theme and touches: no %s (set ANTON_DATA); "
              "STEP GRID's run" % EUCLIDEAN)
    presets = [(g["slot"], g["path"]) for g in grids] + [(2, GALLERY), (3, WIDGETS), (4, TEXT)]

    OUT.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="widget-test-"))
    print("-- the frames (libanton %s)" % args.lib)
    an = z.anton(args.lib)
    an.create(str(work / "instance"), transport=z.ANTON_TRANSPORT_INTERNAL, timeout_ms=60000)
    for slot, preset in presets:
        an.source_load(slot, preset)
    cases = []  # (name, slot, control, bounds, size)
    names_of = {3: ("PIXELS", "PAD")}
    names_of.update({g["slot"]: ("PATTERNS", "QUICK MODE") for g in grids})
    for slot, names in ((slot, names_of.get(slot)) for slot, _ in presets):
        for c in an.page_view(slot)["controls"]:
            if c["hasPaint"] and (names is None or c["name"] in names):
                size = (300, 120) if c["name"] == "PATTERNS" else tuple(c["bounds"][2:])
                cases.append(("%s-%s" % (slot, c["name"].lower().replace(" ", "-")), slot,
                              c["id"], c["bounds"], size))
    frames = {}
    for name, slot, control, bounds, size in cases:
        an.request_paint(slot, control)
        frames[name] = an.widget_frame(slot, control)[0]
        (OUT / ("%s.json" % name)).write_text(zw.to_json(frames[name], indent=1))
    check(len(frames) == 12 + 2 * len(grids) and zw.decode(frames["3-pixels"]).bitmap,
          "%d frames recorded (PIXELS as a bitmap)" % len(frames))
    an.destroy()

    print("-- the emulator's hi-res frames")
    hires = hires_frames(args.anton, presets, work)

    print("-- replayed: the item and the Python replayer at DPR %d" % DPR)
    renderer = ItemRenderer(args.qml)
    worst = {}
    pictures = {}
    for name, slot, control, bounds, size in cases:
        data = frames[name]
        item = renderer.render(data, *size)
        python = zw.render(data, size[0], size[1], DPR, background="black")
        pixels = (size[0] * DPR, size[1] * DPR)
        reference = crop(hires[slot], bounds, pixels) if slot in hires else None
        pictures[name] = (item, python, reference)
        item.save(str(OUT / ("%s-item.png" % name)))
        python.save(str(OUT / ("%s-python.png" % name)))
        if reference is not None:
            reference.save(str(OUT / ("%s-hires.png" % name)))
        ip = compare(item, python)
        ih = compare(item, reference) if reference is not None else (255, 1)
        ph = compare(python, reference) if reference is not None else (255, 1)
        worst[name] = (ip, ih, ph)
        scaled = size != tuple(bounds[2:])
        # the replayers draw the same list with the same QPainter calls: all
        # but identical. Against the emulator: the same geometry, the hi-res
        # display's colours are the panel's RGB565 and its text in the band
        # colours; a scaled reference is smoothed
        limit = (6.0, 0.06) if scaled else (4.0, 0.04)
        check(item.size().toTuple() == pixels and ip[0] < 0.5 and ip[1] < 0.005
              and ih[0] < limit[0] and ih[1] < limit[1],
              "%-22s %3dx%-3d at DPR %d: item~python mean %.3f, off %.2f%%; item~hi-res mean "
              "%.2f, off %.2f%%; python~hi-res mean %.2f, off %.2f%%" % (
                  name, size[0], size[1], DPR, ip[0], 100 * ip[1], ih[0], 100 * ih[1],
                  ph[0], 100 * ph[1]))

    print("-- text beyond ASCII: a space per byte, as the unit draws it")
    utf8, ascii = pictures["4-utf8"], pictures["4-ascii"]
    for label, i in (("item", 0), ("python", 1), ("emulator", 2)):
        if utf8[i] is None or ascii[i] is None:
            check(False, "%s: no picture" % label)
            continue
        difference = compare(utf8[i], ascii[i])
        check(difference == (0.0, 0.0), "%s: UTF8 (\"A\u00e9\u20acB\", \"x\\x7fy\\x01z\", "
              "\"\u00dcBER\") drawn exactly as ASCII (the same with a space per byte): mean %.3f, "
              "off %.2f%%" % (label, difference[0], 100 * difference[1]))

    for grid in grids:
        grid_checks(app, renderer, frames, grid)
    clip_checks(renderer)

    shutil.rmtree(work, ignore_errors=True)
    print("images in %s" % OUT)
    print("%d failures" % len(failures) if failures else "all ok")
    return 1 if failures else 0


def grid_checks(app, renderer, frames, grid):
    """The unknown op, a theme and touches on a step grid's PATTERNS."""
    from PySide6 import QtCore, QtTest
    width, height = grid["size"]
    print("-- an unknown op (%s)" % grid["name"])
    data = frames["%d-patterns" % grid["slot"]]
    unknown = (0x7E).to_bytes(2, "little") + b"\0\0" + (8).to_bytes(4, "little") + bytes(8)
    patched = data[:16] + unknown + data[16:]
    plain = renderer.render(data, 300, 120)
    skipped = renderer.render(patched, 300, 120)
    check(renderer.item.property("unknownOps") == 1 and compare(plain, skipped) == (0.0, 0.0)
          and len(zw.decode(patched).unknown) == 1,
          "op 0x7E skipped by the item (unknownOps 1, the same picture) and the decoder")

    print("-- a theme (%s)" % grid["name"])
    theme = {zw.PALETTE_BACKGROUND: "#203040", 3: "#00ff00"}
    renderer.item.setProperty("theme", {str(k): v for k, v in theme.items()})
    themed = renderer.render(data, 300, 120)
    python = zw.render(data, 300, 120, DPR, palette=theme, background="black")
    renderer.item.setProperty("theme", {})
    themed.save(str(OUT / ("%d-patterns-themed-item.png" % grid["slot"])))
    # a hit of channel 1, filled in BLUE
    bx, by = grid["blue"]
    cell = themed.pixelColor(round(bx * 300 / width * DPR), round(by * 120 / height * DPR)).name()
    check(compare(themed, python)[0] < 0.5 and cell == "#00ff00" and compare(themed, plain)[0] > 0,
          "theme {BACKGROUND: #203040, BLUE: #00ff00}: channel 1's blue drawn %s, item and "
          "Python alike" % cell)

    print("-- touches (%s)" % grid["name"])
    renderer.render(data, 300, 120)
    renderer.touches.clear()
    QtTest.QTest.mouseClick(renderer.view, QtCore.Qt.LeftButton, QtCore.Qt.NoModifier,
                            QtCore.QPoint(150, 60))
    app.processEvents()
    events = [(e, round(x, 1), round(y, 1)) for e, x, y, _ in renderer.touches]
    want_x, want_y = round(150 * width / 300, 1), round(60 * height / 120, 1)
    check([e[0] for e in events] == [1, 3, 5]
          and all(abs(x - want_x) < 1 and abs(y - want_y) < 1 for _, x, y in events),
          "a click at (150, 60) of 300 x 120: touched %s, at the control's (%.1f, %.1f)"
          % (events, want_x, want_y))
    # a long press: held 600 ms without moving, Long while held, no Click
    renderer.touches.clear()
    QtTest.QTest.mousePress(renderer.view, QtCore.Qt.LeftButton, QtCore.Qt.NoModifier,
                            QtCore.QPoint(150, 60))
    deadline = time.time() + 0.6
    while time.time() < deadline:
        app.processEvents()
        time.sleep(0.01)
    held = [e for e, _, _, _ in renderer.touches]
    QtTest.QTest.mouseRelease(renderer.view, QtCore.Qt.LeftButton, QtCore.Qt.NoModifier,
                              QtCore.QPoint(150, 60))
    app.processEvents()
    events = [e for e, _, _, _ in renderer.touches]
    check(held == [1, 4] and events == [1, 4, 3],
          "a press held 600 ms: touched %s while held, %s in all (Down, Long, Up; no Click)"
          % (held, events))
    renderer.item.setProperty("preserveAspect", True)
    point = renderer.item.toLogical(150, 60)
    renderer.item.setProperty("preserveAspect", False)
    check(abs(point.x() - width / 2) < 1 and abs(point.y() - height / 2) < 1,
          "preserveAspect: the centre maps to the centre (%.1f, %.1f)" % (point.x(), point.y()))


def clip_checks(renderer):
    """Clip, save and restore on a list made by hand."""
    print("-- clip, save and restore")
    clipped = build_list(20, 20, [
        (0x04, struct.pack("<IB3x", 0xFFFF0000, 255)),       # red
        (0x01, b""),                                          # save
        (0x03, struct.pack("<4f", 0, 0, 10, 10)),             # clip
        (0x04, struct.pack("<IB3x", 0xFF00FF00, 255)),       # green
        (0x13, struct.pack("<4f", 0, 0, 20, 20)),             # fill (clipped)
        (0x02, b""),                                          # restore: red, no clip
        (0x13, struct.pack("<4f", 10, 10, 10, 10))])
    for label, image in (("item", renderer.render(clipped, 20, 20)),
                         ("python", zw.render(clipped, 20, 20, DPR, background="black"))):
        got = [image.pixelColor(x * DPR, y * DPR).name() for x, y in ((5, 5), (15, 5), (15, 15))]
        check(got == ["#00ff00", "#000000", "#ff0000"],
              "%s: the clip held the green to its rectangle, restore brought back red and no "
              "clip: %s" % (label, got))


def build_list(width, height, ops):
    """A display list by hand: ops [(opcode, payload)]."""
    data = b"ED" + bytes([1, 16]) + struct.pack("<HHIHH", width, height, len(ops), 0, 0)
    for opcode, payload in ops:
        data += struct.pack("<HHI", opcode, 0, len(payload)) + payload
    return data


def zw_sample():
    """A white 20 x 10 frame."""
    return build_list(20, 10, [(0x04, struct.pack("<IB3x", 0xFFFFFFFF, 0)),
                               (0x13, struct.pack("<4f", 0, 0, 20, 10))])


if __name__ == "__main__":
    sys.exit(main())
