#!/usr/bin/python3
# -*- coding: utf-8 -*-
# ******************************************************************************
# ZYNTHIAN PROJECT: Zynelectra widget display lists
#
# The display lists of libzynelectra's Lua widgets (electra-one:
# docs/electra-display-list.md, include/zynelectra.h "Lua widgets"):
#
#   decode(data)            -> DisplayList (header and ops; standard library)
#   to_json(data)           -> a JSON text of it (tests, debugging)
#   render(data, w, h, dpr) -> QImage of the frame at w x h logical pixels
#                              (PySide6; the fallback when the ElectraWidget
#                              QML item cannot be loaded)
#   paint(painter, data, rect)  the same onto any QPainter
#
# The replayer draws as the C++ ElectraWidget item does (host/widget/
# ElectraReplay.cpp): the Electra's pixel model at any scale, anti-aliased,
# text with vector faces at the firmware's glyph positions. Unknown ops are
# skipped (each op carries its length).
# ******************************************************************************

import json
import math
import struct

FORMAT_VERSION = 1
HEADER_MAGIC = b"ED"

FLAG_BITMAP = 1
FLAG_TRUNCATED = 2

OP_SAVE = 0x01
OP_RESTORE = 0x02
OP_CLIP_RECT = 0x03
OP_SET_COLOR = 0x04
OP_SET_TEXT_BACKGROUND = 0x05
OP_CLEAR = 0x06
OP_PIXEL = 0x10
OP_LINE = 0x11
OP_RECT = 0x12
OP_FILL_RECT = 0x13
OP_ROUND_RECT = 0x14
OP_FILL_ROUND_RECT = 0x15
OP_TRIANGLE = 0x16
OP_FILL_TRIANGLE = 0x17
OP_ELLIPSE = 0x1A
OP_FILL_ELLIPSE = 0x1B
OP_FILL_CURVE = 0x1C
OP_ARC = 0x1D
OP_TEXT = 0x20
OP_BITMAP = 0x30

PALETTE_NONE = 0xFF
PALETTE_BACKGROUND = 16
PALETTE_NAMES = {0: "WHITE", 1: "RED", 2: "ORANGE", 3: "BLUE", 4: "GREEN", 5: "PURPLE",
	PALETTE_BACKGROUND: "BACKGROUND"}

# name, payload layout (struct, little-endian), field names
_SHAPES = {
	OP_PIXEL: ("pixel", "<2f", ("x", "y")),
	OP_LINE: ("line", "<4f", ("x1", "y1", "x2", "y2")),
	OP_RECT: ("rect", "<4f", ("x", "y", "w", "h")),
	OP_FILL_RECT: ("fillRect", "<4f", ("x", "y", "w", "h")),
	OP_ROUND_RECT: ("roundRect", "<5f", ("x", "y", "w", "h", "r")),
	OP_FILL_ROUND_RECT: ("fillRoundRect", "<5f", ("x", "y", "w", "h", "r")),
	OP_TRIANGLE: ("triangle", "<6f", ("x1", "y1", "x2", "y2", "x3", "y3")),
	OP_FILL_TRIANGLE: ("fillTriangle", "<6f", ("x1", "y1", "x2", "y2", "x3", "y3")),
	OP_ELLIPSE: ("ellipse", "<4f", ("cx", "cy", "rx", "ry")),
	OP_FILL_ELLIPSE: ("fillEllipse", "<4f", ("cx", "cy", "rx", "ry")),
	OP_FILL_CURVE: ("fillCurve", "<3fI", ("cx", "cy", "r", "segment")),
	OP_ARC: ("arc", "<6f", ("cx", "cy", "r", "from", "to", "thickness")),
	OP_CLIP_RECT: ("clipRect", "<4f", ("x", "y", "w", "h")),
}
_COLOURS = {OP_SET_COLOR: "setColor", OP_SET_TEXT_BACKGROUND: "setTextBackground",
	OP_CLEAR: "clear"}


class DisplayListError(ValueError):
	pass


class Op:
	"""One op: opcode, name, its fields (a dict); unknown ops keep their raw
	payload."""

	__slots__ = ("opcode", "name", "fields", "raw")

	def __init__(self, opcode, name, fields, raw=b""):
		self.opcode = opcode
		self.name = name
		self.fields = fields
		self.raw = raw

	def __repr__(self):
		return "Op(%s %r)" % (self.name, self.fields)


class DisplayList:
	def __init__(self, version, width, height, flags, ops, declared):
		self.version = version
		self.width = width
		self.height = height
		self.flags = flags
		self.ops = ops
		self.declared = declared  # the header's op count

	@property
	def bitmap(self):
		return bool(self.flags & FLAG_BITMAP)

	@property
	def unknown(self):
		return [op for op in self.ops if op.name == "unknown"]


def _unpack(layout, payload, at=0):
	"""struct.unpack_from as the C++ replayer reads (ElectraReplay.cpp
	Reader): zeros past the payload's end, a float that is not finite as 0"""
	need = at + struct.calcsize(layout)
	if len(payload) < need:
		payload = bytes(payload) + bytes(need - len(payload))
	return tuple(0.0 if isinstance(v, float) and not math.isfinite(v) else v
		for v in struct.unpack_from(layout, payload, at))


def _text(payload):
	x, y, width, align, face, size, spacing, baseline, line_height, family, weight, pixel_size, \
		text_width, n = _unpack("<3f4B2f2H2fI", payload)
	at = struct.calcsize("<3f4B2f2H2fI")
	if n * 5 > len(payload) - at:
		n = 0  # more characters than the op holds: none drawn (as the C++ replayer)
	pens = list(_unpack("<%df" % n, payload, at))
	at += 4 * n
	raw = bytes(payload[at:at + n])
	return {"x": x, "y": y, "width": width, "align": align, "face": face, "size": size,
		"spacing": spacing, "baseline": baseline, "lineHeight": line_height, "family": family,
		"weight": weight, "pixelSize": pixel_size, "textWidth": text_width, "pens": pens,
		"bytes": raw, "text": raw.decode("utf-8", "replace")}


def _bitmap(payload):
	x, y, w, h, pw, ph, fmt = _unpack("<4f3I", payload)
	at = struct.calcsize("<4f3I")
	return {"x": x, "y": y, "w": w, "h": h, "pixelWidth": pw, "pixelHeight": ph, "format": fmt,
		"pixels": bytes(payload[at:at + pw * ph * 4])}


def decode(data):
	"""The display list in data (bytes) as a DisplayList; unknown ops are
	kept (name "unknown") and skipped by the replayer."""
	data = memoryview(bytes(data))
	if len(data) < 16 or bytes(data[0:2]) != HEADER_MAGIC:
		raise DisplayListError("not a display list")
	version, header_length, width, height, count, flags = struct.unpack_from("<BBHHIH", data, 2)
	if version < 1 or version > FORMAT_VERSION:
		raise DisplayListError("display list version %d (this decoder: %d)" % (
			version, FORMAT_VERSION))
	at = max(header_length, 16)
	ops = []
	while at + 8 <= len(data):
		opcode, _flags, length = struct.unpack_from("<HHI", data, at)
		at += 8
		if at + length > len(data):
			raise DisplayListError("op 0x%02x at %d runs past the end" % (opcode, at - 8))
		payload = data[at:at + length]
		at += length
		if opcode in _SHAPES:
			name, layout, names = _SHAPES[opcode]
			ops.append(Op(opcode, name, dict(zip(names, _unpack(layout, payload)))))
		elif opcode in _COLOURS:
			argb, palette = _unpack("<IB", payload)
			ops.append(Op(opcode, _COLOURS[opcode], {"argb": argb, "palette": palette}))
		elif opcode in (OP_SAVE, OP_RESTORE):
			ops.append(Op(opcode, "save" if opcode == OP_SAVE else "restore", {}))
		elif opcode == OP_TEXT:
			ops.append(Op(opcode, "text", _text(payload)))
		elif opcode == OP_BITMAP:
			ops.append(Op(opcode, "bitmap", _bitmap(payload)))
		else:
			ops.append(Op(opcode, "unknown", {"opcode": opcode, "length": length},
				bytes(payload)))
	return DisplayList(version, width, height, flags, ops, count)


def to_json(data, indent=None):
	"""The display list as JSON: {"version","width","height","flags","ops":
	[{"op": name, ...fields}]} (a bitmap's pixels and a text's bytes left
	out)."""
	dl = decode(data)
	ops = []
	for op in dl.ops:
		entry = {"op": op.name}
		for key, value in op.fields.items():
			if key in ("pixels", "bytes"):
				continue
			if key in ("argb",):
				value = "#%08X" % value
			entry[key] = value
		ops.append(entry)
	return json.dumps({"version": dl.version, "width": dl.width, "height": dl.height,
		"flags": dl.flags, "count": dl.declared, "ops": ops}, indent=indent)


# --- the replayer (PySide6) ---------------------------------------------------

# the vector faces of the firmware's (host/bsp/hosthires.h hostHiResFont*)
FONT_FAMILIES = ("Liberation Sans", "Open Sans", "DejaVu Sans Mono", "Open Sans")
# family 1 is Open Sans SemiCondensed on the unit: Open Sans narrowed
FONT_STRETCH = (1.0, 0.875, 1.0, 1.0)


def _qt():
	from PySide6 import QtCore, QtGui
	return QtCore, QtGui


def _colour(QtGui, argb, palette_index, palette):
	if palette and palette_index in palette:
		return QtGui.QColor(palette[palette_index])
	return QtGui.QColor.fromRgba(argb)


_fonts = {}


def _font(QtGui, family, weight, pixel_size):
	key = (family, weight, pixel_size)
	font = _fonts.get(key)
	if font is None:
		font = QtGui.QFont(FONT_FAMILIES[family if 0 <= family < 4 else 0])
		# held to 1-1024 pixels, as the C++ replayer (a list's size can be anything)
		font.setPixelSize(min(1024, max(1, int(round(pixel_size)))))
		font.setWeight(QtGui.QFont.Weight(weight))
		font.setHintingPreference(QtGui.QFont.PreferNoHinting)
		font.setKerning(False)
		_fonts[key] = font
	return font


def paint(painter, data, rect=None, palette=None, preserve_aspect=False):
	"""Draws the display list into rect (a QRectF; None: the painter's
	device at its logical size), scaled from the list's logical size.
	palette: {palette index: QColor or colour text} overriding the list's
	colours (theme tokens; PALETTE_BACKGROUND the control's background)."""
	QtCore, QtGui = _qt()
	dl = data if isinstance(data, DisplayList) else decode(data)
	if dl.width <= 0 or dl.height <= 0:
		return
	if rect is None:
		device = painter.device()
		rect = QtCore.QRectF(0, 0, device.width() / device.devicePixelRatio(),
			device.height() / device.devicePixelRatio())
	sx = rect.width() / dl.width
	sy = rect.height() / dl.height
	ox, oy = rect.x(), rect.y()
	if preserve_aspect:
		sx = sy = min(sx, sy)
		ox += (rect.width() - dl.width * sx) / 2
		oy += (rect.height() - dl.height * sy) / 2
	painter.save()
	painter.translate(ox, oy)
	painter.scale(sx, sy)
	painter.setClipRect(QtCore.QRectF(0, 0, dl.width, dl.height))
	painter.setRenderHint(QtGui.QPainter.Antialiasing, True)
	painter.setRenderHint(QtGui.QPainter.TextAntialiasing, True)
	colour = QtGui.QColor(255, 255, 255)
	saved = []  # SAVE keeps the clip (the painter's) and the colour
	P = QtCore.QPointF

	def pen(cap=QtCore.Qt.SquareCap):
		p = QtGui.QPen(colour, 1.0)
		p.setCapStyle(cap)
		p.setJoinStyle(QtCore.Qt.RoundJoin)
		return p

	def centre(x, y):
		return P(x + 0.5, y + 0.5)

	def line(x1, y1, x2, y2):
		painter.setPen(pen())
		painter.setBrush(QtCore.Qt.NoBrush)
		painter.drawLine(centre(x1, y1), centre(x2, y2))

	for op in dl.ops:
		f = op.fields
		o = op.opcode
		if o == OP_SET_COLOR:
			colour = _colour(QtGui, f["argb"], f["palette"], palette)
		elif o == OP_CLEAR:
			painter.fillRect(QtCore.QRectF(0, 0, dl.width, dl.height),
				_colour(QtGui, f["argb"], f["palette"], palette))
		elif o == OP_SET_TEXT_BACKGROUND:
			pass  # what the unit's anti-aliasing blends onto: nothing to do here
		elif o == OP_SAVE:
			painter.save()
			saved.append(colour)
		elif o == OP_RESTORE:
			if saved:
				painter.restore()
				colour = saved.pop()
		elif o == OP_CLIP_RECT:
			painter.setClipRect(QtCore.QRectF(f["x"], f["y"], f["w"], f["h"]),
				QtCore.Qt.IntersectClip)
		elif o == OP_PIXEL:
			painter.fillRect(QtCore.QRectF(f["x"], f["y"], 1, 1), colour)
		elif o == OP_LINE:
			line(f["x1"], f["y1"], f["x2"], f["y2"])
		elif o in (OP_RECT, OP_FILL_RECT, OP_ROUND_RECT, OP_FILL_ROUND_RECT):
			x, y, w, h = f["x"], f["y"], f["w"], f["h"]
			if w <= 0 or h <= 0:
				continue
			r = f.get("r", 0)
			fill = o in (OP_FILL_RECT, OP_FILL_ROUND_RECT)
			if r <= 0:
				if fill:
					painter.fillRect(QtCore.QRectF(x, y, w, h), colour)
				else:
					for edge in ((x, y, w, 1), (x, y + h - 1, w, 1), (x, y, 1, h),
							(x + w - 1, y, 1, h)):
						painter.fillRect(QtCore.QRectF(*edge), colour)
				continue
			box = QtCore.QRectF(x, y, w, h)
			most = min(w, h) / 2
			if fill:
				radius = min(r + 0.5, most)
				path = QtGui.QPainterPath()
				path.addRoundedRect(box, radius, radius)
				painter.fillPath(path, colour)
			else:
				radius = min(r, most)
				painter.setPen(pen())
				painter.setBrush(QtCore.Qt.NoBrush)
				painter.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius)
		elif o == OP_TRIANGLE:
			line(f["x1"], f["y1"], f["x2"], f["y2"])
			line(f["x2"], f["y2"], f["x3"], f["y3"])
			line(f["x3"], f["y3"], f["x1"], f["y1"])
		elif o == OP_FILL_TRIANGLE:
			painter.setPen(pen())
			painter.setBrush(colour)
			painter.drawPolygon([centre(f["x1"], f["y1"]), centre(f["x2"], f["y2"]),
				centre(f["x3"], f["y3"])])
		elif o == OP_ELLIPSE:
			painter.setPen(pen(QtCore.Qt.FlatCap))
			painter.setBrush(QtCore.Qt.NoBrush)
			painter.drawEllipse(centre(f["cx"], f["cy"]), f["rx"], f["ry"])
		elif o == OP_FILL_ELLIPSE:
			painter.setPen(QtCore.Qt.NoPen)
			painter.setBrush(colour)
			painter.drawEllipse(centre(f["cx"], f["cy"]), f["rx"] + 0.5, f["ry"] + 0.5)
		elif o == OP_FILL_CURVE:
			c = centre(f["cx"], f["cy"])
			a = f["r"] + 0.5
			segment = f["segment"] & 3
			left = segment in (0, 1)
			upper = segment in (1, 2)
			x0 = c.x() - a - 1 if left else c.x() - 0.5
			x1 = c.x() + 0.5 if left else c.x() + a + 1
			y0 = c.y() - a - 1 if upper else c.y() - 0.5
			y1 = c.y() + 0.5 if upper else c.y() + a + 1
			painter.save()
			painter.setClipRect(QtCore.QRectF(x0, y0, x1 - x0, y1 - y0), QtCore.Qt.IntersectClip)
			painter.setPen(QtCore.Qt.NoPen)
			painter.setBrush(colour)
			painter.drawEllipse(c, a, a)
			painter.restore()
		elif o == OP_ARC:
			r = f["r"]
			thickness = max(1.0, f["thickness"])
			if r <= 0:
				continue
			inner = max(0.0, r - thickness / 2)
			outer = r + thickness / 2
			start = min(f["from"], f["to"])
			sweep = min(abs(f["to"] - f["from"]), 360.0)
			radius = (inner + outer) / 2
			p = QtGui.QPen(colour, outer - inner)
			p.setCapStyle(QtCore.Qt.FlatCap)
			painter.setPen(p)
			painter.setBrush(QtCore.Qt.NoBrush)
			cx, cy = f["cx"] + 0.5, f["cy"] + 0.5
			box = QtCore.QRectF(cx - radius, cy - radius, 2 * radius, 2 * radius)
			# Qt: degrees counter-clockwise from three o'clock; the Electra's
			# clockwise from twelve
			path = QtGui.QPainterPath()
			path.arcMoveTo(box, 90 - start)
			path.arcTo(box, 90 - start, -sweep)
			painter.drawPath(path)
		elif o == OP_TEXT:
			family = f["family"]
			font = _font(QtGui, family, f["weight"], f["pixelSize"])
			stretch = FONT_STRETCH[family if 0 <= family < 4 else 0]
			painter.setFont(font)
			painter.setPen(colour)
			baseline = f["y"] + f["baseline"]
			# the unit's fonts have 0x20-0x7E; any other byte (each of a UTF-8
			# sequence, a control character, DEL) is its space glyph
			# (TextAtlas::glyphIndex): no ink, the pens advanced by a space
			for i, byte in enumerate(f["bytes"]):
				if byte <= 0x20 or byte > 0x7E or i >= len(f["pens"]):
					continue
				painter.save()
				painter.translate(f["x"] + f["pens"][i], baseline)
				if stretch != 1.0:
					painter.scale(stretch, 1.0)
				painter.drawText(P(0, 0), chr(byte))
				painter.restore()
		elif o == OP_BITMAP:
			pw, ph = f["pixelWidth"], f["pixelHeight"]
			if f["format"] != 1 or pw <= 0 or ph <= 0 or pw > 4096 or ph > 4096 \
					or len(f["pixels"]) < pw * ph * 4:
				continue
			image = QtGui.QImage(f["pixels"], pw, ph, pw * 4, QtGui.QImage.Format_ARGB32)
			painter.save()
			painter.setRenderHint(QtGui.QPainter.SmoothPixmapTransform, False)
			painter.drawImage(QtCore.QRectF(f["x"], f["y"], f["w"], f["h"]), image)
			painter.restore()
		# anything else: an op of a newer format, skipped
	for _ in saved:
		painter.restore()
	painter.restore()


def render(data, width, height, dpr=1.0, palette=None, preserve_aspect=False,
		background=None):
	"""The frame as a QImage of width x height logical pixels at dpr
	(Format_ARGB32_Premultiplied, devicePixelRatio set)."""
	QtCore, QtGui = _qt()
	image = QtGui.QImage(int(math.ceil(width * dpr)), int(math.ceil(height * dpr)),
		QtGui.QImage.Format_ARGB32_Premultiplied)
	image.setDevicePixelRatio(dpr)
	image.fill(QtGui.QColor(background) if background is not None else QtCore.Qt.transparent)
	painter = QtGui.QPainter(image)
	paint(painter, data, QtCore.QRectF(0, 0, width, height), palette, preserve_aspect)
	painter.end()
	return image
