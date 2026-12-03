#!/usr/bin/python3
# -*- coding: utf-8 -*-
# ******************************************************************************
# ZYNTHIAN PROJECT: Zynelectra Python Wrapper
#
# A Python wrapper for libzynelectra.so: the Electra One runtime inside the
# process (electra-one: include/zynelectra.h, README "The library",
# docs/zynthian-inprocess-plan.md). Kept so zynthian-ui can carry this file
# unchanged (zynlibs/zynelectra/zynelectra.py); standard library only.
#
#   from zynlibs.zynelectra import zynelectra
#   ze = zynelectra.zynelectra()                    # loads the library
#   ze.create("/zynthian/zynthian-my-data/electra") # one runtime per process
#   ze.source_load(0, "Send LFO.eproj", jackname="electra-01")
#   ze.source_load(1, "Euclidean 1.2.eproj", jackname="electra-02")  # up to 16
#   ze.read_lanes()  -> [(slot, name, value, seq)]
#   ze.page_view(0)  -> dict (01 52's document)
#   ze.widget_watch(1, 7)                # a Lua widget (L3): FRAME_READY events
#   ops, generation = ze.widget_frame(1, 7)   # its display list (bytes)
#   ze.touch_control(1, 7, ZE_TOUCH_CLICK, 20, 10)
#   ze.destroy()
#
# The display lists are decoded and drawn by zynelectra_widget.py (beside
# this file; the replayer needs PySide6) or by the ElectraWidget QML item.
#
# The library: $ZYNELECTRA_LIB, else build/libzynelectra.so or
# libzynelectra.so beside this file, else the system's libzynelectra.so.
# ******************************************************************************

import ctypes
import logging
import json
import os

ZE_API_VERSION = 7

ZE_OK = 0
ZE_EINVAL = -1
ZE_ENOMEM = -2
ZE_EBUSY = -3
ZE_ETIMEDOUT = -4
ZE_ENOSOURCE = -5
ZE_EREFUSED = -6
ZE_EIO = -7
ZE_ENOTIMPL = -8
ZE_EDEAD = -9
ZE_EJACK = -10

ERROR_NAMES = {
	ZE_EINVAL: "EINVAL", ZE_ENOMEM: "ENOMEM", ZE_EBUSY: "EBUSY", ZE_ETIMEDOUT: "ETIMEDOUT",
	ZE_ENOSOURCE: "ENOSOURCE", ZE_EREFUSED: "EREFUSED", ZE_EIO: "EIO", ZE_ENOTIMPL: "ENOTIMPL",
	ZE_EDEAD: "EDEAD", ZE_EJACK: "EJACK"
}

ZE_PAINT_PURITY_OFF = 0
ZE_PAINT_PURITY_WARN = 1
ZE_PAINT_PURITY_REFUSE = 2

ZE_TRANSPORT_INTERNAL = 0
ZE_TRANSPORT_JACK = 1
ZE_TRANSPORT_MIDI = 2

ZE_PORT_PORT1 = 0
ZE_PORT_PORT2 = 1
ZE_PORT_CTRL = 2
ZE_PORT_DIN1 = 3
ZE_PORT_DIN2 = 4
ZE_JACK_OUT_MERGE = -1

ZE_POT_FINE = 1
ZE_POT_WITH_TOUCH = 2
ZE_POT_KNOB_STEPS = 4  # API 6: knob steps on a source off screen too

ZE_ORIGIN_INTERNAL = 0
ZE_ORIGIN_MIDI = 1
ZE_ORIGIN_LUA = 2
ZE_ORIGIN_MODULATION = 3
ZE_ORIGIN_FILE = 4

ZE_VIEW_CHANGED = 1
ZE_VIEW_PAGE_SWITCHED = 2
ZE_VIEW_CONTROLS_CHANGED = 3
ZE_VIEW_ROW_CHANGED = 4
ZE_VIEW_SELECTION = 5
ZE_VIEW_FRAME_READY = 6

ZE_TOUCH_DOWN = 1
ZE_TOUCH_MOVE = 2
ZE_TOUCH_UP = 3
ZE_TOUCH_LONG_HOLD = 4
ZE_TOUCH_CLICK = 5
ZE_TOUCH_DOUBLECLICK = 6

ZE_POT_TOUCH_DOWN = 1
ZE_POT_CHANGE = 2
ZE_POT_TOUCH_UP = 3
ZE_POT_TURN = 4       # delta knob steps of 1/64 turn, scaled as the unit's knob (API 4)
ZE_POT_TURN_FINE = 5  # delta knob steps of 1/512 turn

ZE_LOG_ERROR = 0
ZE_LOG_WARNING = 1
ZE_LOG_INFO = 2
ZE_LOG_TRACE = 3
ZE_LOG_LUA = 4
ZE_LOG_HOST = 5
ZE_LOG_DEBUG = 6

# a log line's level -> its severity for Python's logging (include/zynelectra.h)
LOG_SEVERITY = {
	ZE_LOG_ERROR: logging.ERROR,
	ZE_LOG_WARNING: logging.WARNING,
	ZE_LOG_INFO: logging.INFO,
	ZE_LOG_HOST: logging.INFO,
	ZE_LOG_DEBUG: logging.DEBUG,
	ZE_LOG_LUA: logging.DEBUG,
	ZE_LOG_TRACE: logging.DEBUG,
}


class ze_options(ctypes.Structure):
	_fields_ = [
		("struct_size", ctypes.c_int),
		("dir", ctypes.c_char_p),
		("transport", ctypes.c_int),
		("lane_rate", ctypes.c_int),
		("model", ctypes.c_char_p),
		("clock_port", ctypes.c_int),
		("timeout_ms", ctypes.c_int),
		("tools_dir", ctypes.c_char_p),
		("log_trace", ctypes.c_int),
		("widget_op_cap", ctypes.c_int),
		("widget_rate", ctypes.c_int),
		("paint_purity", ctypes.c_int),
		("lua_watchdog_ms", ctypes.c_int),
	]


class ze_value_event(ctypes.Structure):
	_fields_ = [
		("slot", ctypes.c_int32),
		("control", ctypes.c_int32),
		("value", ctypes.c_double),
		("midi_value", ctypes.c_int32),
		("origin", ctypes.c_int32),
		("value_id", ctypes.c_char * 32),
		("text", ctypes.c_char * 48),
	]


class ze_lane_sample(ctypes.Structure):
	_fields_ = [
		("seq", ctypes.c_uint64),
		("slot", ctypes.c_int32),
		("value", ctypes.c_float),
		("name", ctypes.c_char * 64),
	]


class ze_view_event(ctypes.Structure):
	_fields_ = [
		("slot", ctypes.c_int32),
		("kind", ctypes.c_int32),
		("page", ctypes.c_int32),
		("arg", ctypes.c_int32),
	]


class ze_log_line(ctypes.Structure):
	_fields_ = [
		("level", ctypes.c_int32),
		("time_ms", ctypes.c_uint32),
		("text", ctypes.c_char * 160),
	]


class ZynElectraError(Exception):
	"""A ze_* call failed: code (ZE_E*) and the library's message."""

	def __init__(self, call, code, message):
		self.call = call
		self.code = code
		self.message = message
		super().__init__("%s: %s (%s)" % (call, message, ERROR_NAMES.get(code, code)))


def _text(value):
	return value.decode("utf-8", "replace") if isinstance(value, bytes) else value


def _bytes(value):
	if value is None:
		return None
	return value.encode("utf-8") if isinstance(value, str) else bytes(value)


def library_path():
	"""Where the library is looked for."""
	if os.environ.get("ZYNELECTRA_LIB"):
		return os.environ["ZYNELECTRA_LIB"]
	here = os.path.dirname(os.path.realpath(__file__))
	for candidate in ("build/libzynelectra.so", "libzynelectra.so"):
		path = os.path.join(here, candidate)
		if os.path.exists(path):
			return path
	return "libzynelectra.so"


class zynelectra:
	"""The library and its one runtime. Every call that waits takes timeout_ms
	(milliseconds; 0: do not wait, for the calls that hand back nothing; < 0:
	as long as it takes). Failures raise ZynElectraError."""

	VALUES_RING = 1024
	VIEW_RING = 256
	LOG_RING = 256
	LANES = 64

	def __init__(self, path=None):
		self.libze = ctypes.cdll.LoadLibrary(path or library_path())
		self.rt = None
		self._declare()
		if self.libze.ze_api_version() != ZE_API_VERSION:
			raise RuntimeError("libzynelectra API %d, the wrapper speaks %d" % (
				self.libze.ze_api_version(), ZE_API_VERSION))
		self._values = (ze_value_event * self.VALUES_RING)()
		self._view = (ze_view_event * self.VIEW_RING)()
		self._log = (ze_log_line * self.LOG_RING)()
		self._lanes = (ze_lane_sample * self.LANES)()

	def _declare(self):
		lib = self.libze
		p = ctypes.c_void_p
		i = ctypes.c_int
		s = ctypes.c_char_p
		out = ctypes.POINTER(ctypes.c_void_p)
		signatures = {
			"ze_api_version": (i, []),
			"ze_version": (s, []),
			"ze_options_init": (None, [ctypes.POINTER(ze_options)]),
			"ze_create": (p, [ctypes.POINTER(ze_options)]),
			"ze_destroy": (None, [p]),
			"ze_alive": (i, [p]),
			"ze_last_error": (i, [p, ctypes.c_char_p, i]),
			"ze_free": (None, [p]),
			"ze_source_load": (i, [p, i, s, s, s, i, i]),
			"ze_source_unload": (i, [p, i, i]),
			"ze_source_foreground": (i, [p, i, i]),
			"ze_page_view": (i, [p, i, i, out, i]),
			"ze_pages": (i, [p, i, out, i]),
			"ze_set_value": (i, [p, i, i, s, ctypes.c_double, i]),
			"ze_step_value": (i, [p, i, i, s, i, i]),
			"ze_reset_value": (i, [p, i, i, s, i]),
			"ze_turn_pot": (i, [p, i, i, i, i, i]),
			"ze_touch_pot": (i, [p, i, i, i, i]),
			"ze_set_active_value": (i, [p, i, i, s, i]),
			"ze_step_active_value": (i, [p, i, i, i, i]),
			"ze_read_values": (i, [p, ctypes.POINTER(ze_value_event), i, ctypes.POINTER(i)]),
			"ze_read_lanes": (i, [p, ctypes.POINTER(ze_lane_sample), i, ctypes.POINTER(i)]),
			"ze_read_view": (i, [p, ctypes.POINTER(ze_view_event), i, ctypes.POINTER(i)]),
			"ze_read_log": (i, [p, ctypes.POINTER(ze_log_line), i, ctypes.POINTER(i)]),
			"ze_lanes": (i, [p, i, out, i]),
			"ze_state_get": (i, [p, i, s, i]),
			"ze_state_set": (i, [p, i, s, i]),
			"ze_stats": (i, [p, out]),
			"ze_request_paint": (i, [p, i, i, i]),
			"ze_widget_watch": (i, [p, i, i, i, i]),
			"ze_widget_frame": (i, [p, i, i, out, ctypes.POINTER(i), ctypes.POINTER(ctypes.c_uint32)]),
			"ze_touch_control": (i, [p, i, i, i, ctypes.c_float, ctypes.c_float, i, i]),
			"ze_pot_control": (i, [p, i, i, i, i, i, i]),
		}
		for name, (restype, argtypes) in signatures.items():
			function = getattr(lib, name)
			function.restype = restype
			function.argtypes = argtypes

	# --- errors ---

	def last_error(self):
		buffer = ctypes.create_string_buffer(512)
		self.libze.ze_last_error(self.rt, buffer, len(buffer))
		return _text(buffer.value)

	def _check(self, call, result):
		if result < 0:
			raise ZynElectraError(call, result, self.last_error())
		return result

	def _json(self, call, function, *args):
		pointer = ctypes.c_void_p()
		self._check(call, function(*args[:-1], ctypes.byref(pointer), *args[-1:]))
		try:
			return json.loads(ctypes.string_at(pointer.value).decode("utf-8", "replace"))
		finally:
			self.libze.ze_free(pointer)

	# --- the runtime ---

	def version(self):
		return _text(self.libze.ze_version())

	def create(self, directory, transport=ZE_TRANSPORT_JACK, lane_rate=200, model="mk2",
			clock_port=ZE_PORT_DIN1, timeout_ms=30000, tools_dir=None, log_trace=False,
			widget_op_cap=4096, widget_rate=30, paint_purity=ZE_PAINT_PURITY_WARN,
			lua_watchdog_ms=250):
		"""The runtime (one per process, created once): starts the firmware and
		waits until it runs. directory: the instance directory (card, EEPROM).
		paint_purity: ZE_PAINT_PURITY_OFF, _WARN or _REFUSE (zynelectra.h
		"Paint purity"). lua_watchdog_ms: a main-loop pass's budget for a
		preset's Lua before the call running over gets a Lua error (250; -1:
		off)."""
		options = ze_options()
		self.libze.ze_options_init(ctypes.byref(options))
		self._keep = [_bytes(directory), _bytes(model), _bytes(tools_dir)]
		options.dir, options.model, options.tools_dir = self._keep
		options.transport = transport
		options.lane_rate = lane_rate
		options.clock_port = clock_port
		options.timeout_ms = timeout_ms
		options.log_trace = 1 if log_trace else 0
		options.widget_op_cap = widget_op_cap
		options.widget_rate = widget_rate
		options.paint_purity = paint_purity
		options.lua_watchdog_ms = lua_watchdog_ms
		rt = self.libze.ze_create(ctypes.byref(options))
		if not rt:
			raise ZynElectraError("ze_create", ZE_EIO, self.last_error())
		self.rt = ctypes.c_void_p(rt)
		return self

	def destroy(self):
		"""Also of a dead runtime: its JACK clients close."""
		if self.rt:
			self.libze.ze_destroy(self.rt)
			self.rt = None

	def alive(self):
		"""True while the runtime runs; False once it is dead (ZE_EDEAD: the
		firmware asked for a reset; read_log tells why) or there is none.
		Lock-free: for every tick."""
		return bool(self.rt) and self.libze.ze_alive(self.rt) == 1

	# --- sources ---

	def source_load(self, slot, preset, lua=None, jackname=None, jack_out=ZE_PORT_PORT1,
			timeout_ms=30000):
		"""A preset (.epr with lua, or the .lua beside it; or an .eproj) as the
		source in slot (0-71), its JACK client named jackname (None: none); the
		other sources run on. The files are checked and written on this thread
		(in-process, milliseconds); the wait for onReady is the long part."""
		return self._check("ze_source_load", self.libze.ze_source_load(
			self.rt, slot, _bytes(str(preset)), _bytes(lua and str(lua)), _bytes(jackname),
			jack_out, timeout_ms))

	def source_unload(self, slot, timeout_ms=10000):
		return self._check("ze_source_unload", self.libze.ze_source_unload(self.rt, slot, timeout_ms))

	def source_foreground(self, slot, timeout_ms=1000):
		"""The source on the firmware's screen (-1: none)."""
		return self._check("ze_source_foreground", self.libze.ze_source_foreground(
			self.rt, slot, timeout_ms))

	# --- page views and input ---

	def page_view(self, slot, page=0, timeout_ms=2000):
		"""01 52's document of page (1-based; 0: the current one), as a dict."""
		return self._json("ze_page_view", self.libze.ze_page_view, self.rt, slot, page, timeout_ms)

	def pages(self, slot, timeout_ms=2000):
		"""{"current": id, "pages": [{"id", "name", "hidden"}]}"""
		return self._json("ze_pages", self.libze.ze_pages, self.rt, slot, timeout_ms)

	def set_value(self, slot, control, value, value_id=None, timeout_ms=1000):
		return self._check("ze_set_value", self.libze.ze_set_value(
			self.rt, slot, control, _bytes(value_id), float(value), timeout_ms))

	def step_value(self, slot, control, steps, value_id=None, timeout_ms=1000):
		return self._check("ze_step_value", self.libze.ze_step_value(
			self.rt, slot, control, _bytes(value_id), steps, timeout_ms))

	def reset_value(self, slot, control, value_id=None, timeout_ms=1000):
		return self._check("ze_reset_value", self.libze.ze_reset_value(
			self.rt, slot, control, _bytes(value_id), timeout_ms))

	def turn_pot(self, slot, pot, delta, flags=0, timeout_ms=1000):
		return self._check("ze_turn_pot", self.libze.ze_turn_pot(
			self.rt, slot, pot, delta, flags, timeout_ms))

	def touch_pot(self, slot, pot, on, timeout_ms=1000):
		return self._check("ze_touch_pot", self.libze.ze_touch_pot(
			self.rt, slot, pot, 1 if on else 0, timeout_ms))

	def set_active_value(self, slot, control, value_id, timeout_ms=1000):
		return self._check("ze_set_active_value", self.libze.ze_set_active_value(
			self.rt, slot, control, _bytes(value_id), timeout_ms))

	def step_active_value(self, slot, control, direction, timeout_ms=1000):
		return self._check("ze_step_active_value", self.libze.ze_step_active_value(
			self.rt, slot, control, direction, timeout_ms))

	# --- rings (non-blocking); each returns (entries, overflowed); a dead
	# runtime's values, lanes and view raise ZynElectraError(ZE_EDEAD) once
	# drained, read_log keeps working ---

	def read_values(self):
		"""[(slot, control, value_id, value, midi_value|None, origin, text)], overflowed"""
		overflow = ctypes.c_int(0)
		n = self._check("ze_read_values", self.libze.ze_read_values(
			self.rt, self._values, self.VALUES_RING, ctypes.byref(overflow)))
		events = [(e.slot, e.control, _text(e.value_id), e.value,
			None if e.midi_value < 0 else e.midi_value, e.origin, _text(e.text))
			for e in self._values[:n]]
		return events, bool(overflow.value)

	def read_lanes(self):
		"""[(slot, name, value, seq)] of the lanes with new samples, overflowed"""
		overflow = ctypes.c_int(0)
		n = self._check("ze_read_lanes", self.libze.ze_read_lanes(
			self.rt, self._lanes, self.LANES, ctypes.byref(overflow)))
		lanes = [(e.slot, _text(e.name), e.value, e.seq) for e in self._lanes[:n]]
		return lanes, bool(overflow.value)

	def read_view(self):
		"""[(slot, kind, page, arg)], overflowed (then re-read the page views)"""
		overflow = ctypes.c_int(0)
		n = self._check("ze_read_view", self.libze.ze_read_view(
			self.rt, self._view, self.VIEW_RING, ctypes.byref(overflow)))
		return [(e.slot, e.kind, e.page, e.arg) for e in self._view[:n]], bool(overflow.value)

	def read_log(self):
		"""[(level, time_ms, text)], overflowed"""
		overflow = ctypes.c_int(0)
		n = self._check("ze_read_log", self.libze.ze_read_log(
			self.rt, self._log, self.LOG_RING, ctypes.byref(overflow)))
		return [(e.level, e.time_ms, _text(e.text)) for e in self._log[:n]], bool(overflow.value)

	def lanes(self, slot=-1, timeout_ms=2000):
		"""[{"slot", "bank", "bankSlot", "name", "samples", "min", "max", "range"}]"""
		return self._json("ze_lanes", self.libze.ze_lanes, self.rt, slot, timeout_ms)

	# --- state ---

	def state_get(self, slot, path, timeout_ms=10000):
		return self._check("ze_state_get", self.libze.ze_state_get(
			self.rt, slot, _bytes(str(path)), timeout_ms))

	def state_set(self, slot, path, timeout_ms=30000):
		return self._check("ze_state_set", self.libze.ze_state_set(
			self.rt, slot, _bytes(str(path)), timeout_ms))

	# --- Lua widgets (L3) ---

	def request_paint(self, slot, control, timeout_ms=2000):
		"""The widget's paint recorded now (a FRAME_READY follows)."""
		return self._check("ze_request_paint", self.libze.ze_request_paint(
			self.rt, slot, control, timeout_ms))

	def widget_watch(self, slot, control, on=True, timeout_ms=2000):
		"""The widget in (on) or out of the visible set: recorded now, then
		whenever dirty, at most widget_rate times a second. control 0 with
		on False: every widget of the slot out."""
		return self._check("ze_widget_watch", self.libze.ze_widget_watch(
			self.rt, slot, control, 1 if on else 0, timeout_ms))

	def widget_frame(self, slot, control):
		"""(display list as bytes, generation); (b"", 0) before the first
		frame. Copied out of the library's buffer."""
		pointer = ctypes.c_void_p()
		length = ctypes.c_int(0)
		generation = ctypes.c_uint32(0)
		self._check("ze_widget_frame", self.libze.ze_widget_frame(
			self.rt, slot, control, ctypes.byref(pointer), ctypes.byref(length),
			ctypes.byref(generation)))
		if not pointer.value or length.value <= 0:
			return b"", generation.value
		return ctypes.string_at(pointer.value, length.value), generation.value

	def touch_control(self, slot, control, event, x, y, touch_id=0, timeout_ms=1000):
		"""A touch (ZE_TOUCH_*) at x, y (the control's logical coordinates)
		to the widget's touch callback."""
		return self._check("ze_touch_control", self.libze.ze_touch_control(
			self.rt, slot, control, event, float(x), float(y), touch_id, timeout_ms))

	def pot_control(self, slot, control, pot, event, delta=0, timeout_ms=1000):
		"""Knob pot (1-12, one of the control's inputs) to the widget's knob
		callbacks: ZE_POT_CHANGE by delta (the callback's own units), a touch,
		or ZE_POT_TURN/ZE_POT_TURN_FINE: delta knob steps scaled as the unit
		scales its knob (an encoder detent: 3 ZE_POT_TURN steps)."""
		return self._check("ze_pot_control", self.libze.ze_pot_control(
			self.rt, slot, control, pot, event, delta, timeout_ms))

	# --- statistics ---

	def stats(self):
		pointer = ctypes.c_void_p()
		self._check("ze_stats", self.libze.ze_stats(self.rt, ctypes.byref(pointer)))
		try:
			return json.loads(ctypes.string_at(pointer.value).decode("utf-8", "replace"))
		finally:
			self.libze.ze_free(pointer)

# ******************************************************************************
