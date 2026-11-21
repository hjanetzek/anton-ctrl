#!/usr/bin/env python3
"""hires_compare.py - the hi-res display against the web editor's SVG preview
of the same page (PLAN.md 3.12, phase 9).

    tools/hires_compare.py SVG FRAME.png --scale N [--out DIR] [--top 25]
                           [--search] [--tolerance 48] [--max-mean M]

SVG is the editor's preview of a page (1024 x 565 for the mk1/mk2 layout:
the screen under the device's own bar of port labels); FRAME.png the hi-res
screenshot of that page ("screenshot FILE hires", 1024 N x 600 N). The SVG is
rendered at N x with QtSvg; the frame is cropped to the 1024 x 565 area
under the bar (`--top` 1x pixels from the top, 25 by default: measured, the
groups' outlines and the faders' tracks of Euclidean's page 3 sit 25 px lower
on our screen than in the SVG, at the same x) and the two are compared pixel
by pixel:

- the share of pixels whose largest channel difference is within the
  tolerance, and the mean difference;
- the same per control (the SVG's <g type=... bounds=...>), worst first;
- DIR/NAME-side.png: the SVG, the frame and the difference side by side;
  DIR/NAME-diff.png: the difference, amplified.

--search finds the bar's height and a horizontal shift (at 1x, by the least
mean difference) instead of taking --top. Exit status 1 when the mean
difference is above --max-mean (when given). Needs PySide6 and numpy.
"""
import argparse
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True

import numpy as np
from PySide6.QtCore import QRectF, Qt
from PySide6.QtGui import QColor, QGuiApplication, QImage, QPainter
from PySide6.QtSvg import QSvgRenderer


def to_array(image):
    image = image.convertToFormat(QImage.Format_RGB888)
    width, height = image.width(), image.height()
    stride = image.bytesPerLine()
    data = np.frombuffer(image.constBits(), dtype=np.uint8, count=stride * height)
    return data.reshape(height, stride)[:, :width * 3].reshape(height, width, 3).copy()


def to_image(array):
    array = np.ascontiguousarray(array.astype(np.uint8))
    height, width = array.shape[:2]
    image = QImage(array.data, width, height, width * 3, QImage.Format_RGB888)
    return image.copy()


def render_svg(path, scale):
    renderer = QSvgRenderer(str(path))
    size = renderer.defaultSize()
    image = QImage(size.width() * scale, size.height() * scale, QImage.Format_RGB32)
    image.fill(QColor(0, 0, 0))
    painter = QPainter(image)
    painter.setRenderHint(QPainter.Antialiasing)
    painter.setRenderHint(QPainter.TextAntialiasing)
    renderer.render(painter, QRectF(0, 0, image.width(), image.height()))
    painter.end()
    return to_array(image), size.width(), size.height()


def controls(path):
    """The SVG's controls: (type, x, y, w, h), from <g type=... bounds=...>."""
    found = []
    for tag in re.findall(r"<g [^>]*>", Path(path).read_text(encoding="utf-8")):
        kind = re.search(r'\btype="([^"]+)"', tag)
        bounds = re.search(r'\bbounds="([0-9,]+)"', tag)
        if kind and bounds:
            x, y, w, h = (int(v) for v in bounds.group(1).split(","))
            found.append((kind.group(1), x, y, w, h))
    return found


def shrink(array, factor):
    if factor == 1:
        return array.astype(np.float32)
    h, w = array.shape[0] // factor, array.shape[1] // factor
    a = array[:h * factor, :w * factor].astype(np.float32)
    return a.reshape(h, factor, w, factor, 3).mean(axis=(1, 3))


def search(svg, frame, scale, width, height):
    """The bar's height and a horizontal shift, at 1x."""
    a = shrink(svg, scale)
    b = shrink(frame, scale)
    best = None
    for top in range(10, 45):
        for dx in range(-4, 5):
            region = b[top:top + height, max(0, dx):width + min(0, dx)]
            ref = a[:, max(0, -dx):width - max(0, dx)]
            if region.shape != ref.shape:
                continue
            mean = float(np.abs(region - ref).max(axis=2).mean())
            if best is None or mean < best[0]:
                best = (mean, top, dx)
    return best


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("svg")
    parser.add_argument("frame")
    parser.add_argument("--scale", type=int, required=True)
    parser.add_argument("--top", type=int, default=25)
    parser.add_argument("--search", action="store_true")
    parser.add_argument("--tolerance", type=int, default=48)
    parser.add_argument("--max-mean", type=float)
    parser.add_argument("--out", default=".")
    parser.add_argument("--name")
    args = parser.parse_args()

    QGuiApplication.setAttribute(Qt.AA_ShareOpenGLContexts)
    app = QGuiApplication(["hires_compare", "-platform", "offscreen"])  # noqa: F841
    n = args.scale
    svg, width, height = render_svg(args.svg, n)
    image = QImage(args.frame)
    if image.isNull():
        print("%s: cannot read it" % args.frame, file=sys.stderr)
        return 2
    frame = to_array(image)
    if frame.shape[1] != 1024 * n:
        print("%s: %d pixels wide, not 1024 x %d" % (args.frame, frame.shape[1], n),
              file=sys.stderr)
        return 2
    top, dx = args.top, 0
    if args.search:
        mean, top, dx = search(svg, frame, n, width, height)
        print("search: the bar is %d px high, shift %+d px (mean difference %.1f at 1x)"
              % (top, dx, mean))
    ours = frame[top * n:(top + height) * n, :width * n]
    if dx:
        ours = np.roll(ours, -dx * n, axis=1)
    difference = np.abs(ours.astype(np.int16) - svg.astype(np.int16)).max(axis=2)
    within = float((difference <= args.tolerance).mean()) * 100
    mean = float(difference.mean())
    print("%s: %.1f%% of the pixels within %d, mean difference %.1f (scale %d, top %d)"
          % (Path(args.frame).name, within, args.tolerance, mean, n, top))
    rows = []
    for kind, x, y, w, h in controls(args.svg):
        box = difference[y * n:(y + h) * n, x * n:(x + w) * n]
        if box.size:
            rows.append((float(box.mean()), float((box <= args.tolerance).mean()) * 100,
                         kind, x, y, w, h))
    rows.sort(reverse=True)
    for m, w_, kind, x, y, w, h in rows:
        print("  %-8s %4d,%-3d %3dx%-3d mean %5.1f, %5.1f%% within" % (kind, x, y, w, h, m, w_))

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    name = args.name or Path(args.frame).stem
    amplified = np.clip(difference.astype(np.int32) * 3, 0, 255).astype(np.uint8)
    diff_rgb = np.stack([amplified, amplified // 3, amplified // 3], axis=2)
    gap = np.full((svg.shape[0], 8 * n, 3), 60, dtype=np.uint8)
    side = np.concatenate([svg, gap, ours, gap, diff_rgb], axis=1)
    to_image(diff_rgb).save(str(out / (name + "-diff.png")))
    to_image(side).save(str(out / (name + "-side.png")))
    print("  %s, %s" % (out / (name + "-side.png"), out / (name + "-diff.png")))
    if args.max_mean is not None and mean > args.max_mean:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
