#!/usr/bin/python3
# -*- coding: utf-8 -*-
# ******************************************************************************
# ZYNTHIAN PROJECT: Anton Python Wrapper
#
# A Python wrapper for libanton.so: the Electra One runtime inside the
# process (anton-ctrl: include/anton.h, README "The library",
# docs/zynthian-inprocess-plan.md). Kept so zynthian-ui can carry this file
# unchanged (zynlibs/anton/anton.py); standard library only.
#
#   from zynlibs.anton import anton
#   an = anton.anton()                    # loads the library
#   an.create("/zynthian/zynthian-my-data/anton") # one runtime per process
#   an.source_load(0, "Send LFO.eproj", jackname="anton-01")
#   an.source_load(1, "Euclidean 1.2.eproj", jackname="anton-02")  # up to 16
#   an.source_layout(2, "mini")          # a project's Mini layout (API 11)
#   an.source_load(2, "HARP 2.4.eproj")  # page_view(2)["grid"]: 4 x 2
#   an.source_ports(1, {"outputs": {"midi1": {"label": "Chain", "to": "chain"}}})
#   an.read_lanes()  -> [(slot, name, value, seq)]
#   an.read_lane_samples() -> [LaneSample(slot, lane_id, name, time_us, jack_frames, value, seq)]
#   an.page_view(0)  -> dict (01 52's document)
#   an.widget_watch(1, 7)                # a Lua widget (L3): FRAME_READY events
#   ops, generation = an.widget_frame(1, 7)   # its display list (bytes)
#   an.touch_control(1, 7, ANTON_TOUCH_CLICK, 20, 10)
#   an.destroy()
#
# The display lists are decoded and drawn by anton_widget.py (beside
# this file; the replayer needs PySide6) or by the AntonWidget QML item.
#
# The library: $ANTON_LIB, else build/libanton.so or
# libanton.so beside this file, else the system's libanton.so.1.
# ******************************************************************************

import collections
import ctypes
import logging
import json
import os

ANTON_API_VERSION = 13

ANTON_OK = 0
ANTON_EINVAL = -1
ANTON_ENOMEM = -2
ANTON_EBUSY = -3
ANTON_ETIMEDOUT = -4
ANTON_ENOSOURCE = -5
ANTON_EREFUSED = -6
ANTON_EIO = -7
ANTON_ENOTIMPL = -8
ANTON_EDEAD = -9
ANTON_EJACK = -10

ERROR_NAMES = {
	ANTON_EINVAL: "EINVAL", ANTON_ENOMEM: "ENOMEM", ANTON_EBUSY: "EBUSY", ANTON_ETIMEDOUT: "ETIMEDOUT",
	ANTON_ENOSOURCE: "ENOSOURCE", ANTON_EREFUSED: "EREFUSED", ANTON_EIO: "EIO", ANTON_ENOTIMPL: "ENOTIMPL",
	ANTON_EDEAD: "EDEAD", ANTON_EJACK: "EJACK"
}

ANTON_PAINT_PURITY_OFF = 0
ANTON_PAINT_PURITY_WARN = 1
ANTON_PAINT_PURITY_REFUSE = 2

ANTON_TRANSPORT_INTERNAL = 0
ANTON_TRANSPORT_JACK = 1
ANTON_TRANSPORT_MIDI = 2

ANTON_PORT_PORT1 = 0
ANTON_PORT_PORT2 = 1
ANTON_PORT_CTRL = 2
ANTON_PORT_DIN1 = 3
ANTON_PORT_DIN2 = 4
ANTON_JACK_OUT_MERGE = -1

ANTON_POT_FINE = 1
ANTON_POT_WITH_TOUCH = 2
ANTON_POT_KNOB_STEPS = 4  # API 6: knob steps on a source off screen too

ANTON_ORIGIN_INTERNAL = 0
ANTON_ORIGIN_MIDI = 1
ANTON_ORIGIN_LUA = 2
ANTON_ORIGIN_MODULATION = 3
ANTON_ORIGIN_FILE = 4

ANTON_VIEW_CHANGED = 1
ANTON_VIEW_PAGE_SWITCHED = 2
ANTON_VIEW_CONTROLS_CHANGED = 3
ANTON_VIEW_ROW_CHANGED = 4
ANTON_VIEW_SELECTION = 5
ANTON_VIEW_FRAME_READY = 6
# API next (S1b-1): a detail page over the current page opened (arg 1) or closed (0)
ANTON_VIEW_OVERLAY = 7

ANTON_TOUCH_DOWN = 1
ANTON_TOUCH_MOVE = 2
ANTON_TOUCH_UP = 3
ANTON_TOUCH_LONG_HOLD = 4
# API next (S1b-1): a long press, the host's (no CLICK after it)
ANTON_TOUCH_LONG = 4
ANTON_TOUCH_CLICK = 5
ANTON_TOUCH_DOUBLECLICK = 6

ANTON_POT_TOUCH_DOWN = 1
ANTON_POT_CHANGE = 2
ANTON_POT_TOUCH_UP = 3
ANTON_POT_TURN = 4       # delta knob steps of 1/64 turn, scaled as the unit's knob (API 4)
ANTON_POT_TURN_FINE = 5  # delta knob steps of 1/512 turn

ANTON_LOG_ERROR = 0
ANTON_LOG_WARNING = 1
ANTON_LOG_INFO = 2
ANTON_LOG_TRACE = 3
ANTON_LOG_LUA = 4
ANTON_LOG_HOST = 5
ANTON_LOG_DEBUG = 6

# a log line's level -> its severity for Python's logging (include/anton.h)
LOG_SEVERITY = {
	ANTON_LOG_ERROR: logging.ERROR,
	ANTON_LOG_WARNING: logging.WARNING,
	ANTON_LOG_INFO: logging.INFO,
	ANTON_LOG_HOST: logging.INFO,
	ANTON_LOG_DEBUG: logging.DEBUG,
	ANTON_LOG_LUA: logging.DEBUG,
	ANTON_LOG_TRACE: logging.DEBUG,
}


class anton_options(ctypes.Structure):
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


class anton_value_event(ctypes.Structure):
	_fields_ = [
		("slot", ctypes.c_int32),
		("control", ctypes.c_int32),
		("value", ctypes.c_double),
		("midi_value", ctypes.c_int32),
		("origin", ctypes.c_int32),
		("value_id", ctypes.c_char * 32),
		("text", ctypes.c_char * 48),
	]


class anton_lane_sample(ctypes.Structure):
	_fields_ = [
		("seq", ctypes.c_uint64),
		("slot", ctypes.c_int32),
		("value", ctypes.c_float),
		("name", ctypes.c_char * 64),
	]


ANTON_LANE_JACK_FRAMES = 1


class anton_lane_stamped(ctypes.Structure):
	_fields_ = [
		("seq", ctypes.c_uint64),
		("time_us", ctypes.c_uint64),
		("lane_id", ctypes.c_uint32),
		("slot", ctypes.c_int32),
		("value", ctypes.c_float),
		("jack_frames", ctypes.c_uint32),
		("flags", ctypes.c_int32),
		("reserved", ctypes.c_int32),
		("name", ctypes.c_char * 64),
	]


# a timestamped lane sample (read_lane_samples): time_us on CLOCK_MONOTONIC
# (time.monotonic_ns() // 1000), jack_frames its JACK frame time or None
LaneSample = collections.namedtuple("LaneSample",
	"slot lane_id name time_us jack_frames value seq")


class anton_view_event(ctypes.Structure):
	_fields_ = [
		("slot", ctypes.c_int32),
		("kind", ctypes.c_int32),
		("page", ctypes.c_int32),
		("arg", ctypes.c_int32),
	]


class anton_log_line(ctypes.Structure):
	_fields_ = [
		("level", ctypes.c_int32),
		("time_ms", ctypes.c_uint32),
		("text", ctypes.c_char * 160),
	]


class AntonError(Exception):
	"""A anton_* call failed: code (ANTON_E*) and the library's message."""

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
	if os.environ.get("ANTON_LIB"):
		return os.environ["ANTON_LIB"]
	here = os.path.dirname(os.path.realpath(__file__))
	for candidate in ("build/libanton.so", "libanton.so"):
		path = os.path.join(here, candidate)
		if os.path.exists(path):
			return path
	return "libanton.so.1"


class anton:
	"""The library and its one runtime. Every call that waits takes timeout_ms
	(milliseconds; 0: do not wait, for the calls that hand back nothing; < 0:
	as long as it takes). Failures raise AntonError."""

	VALUES_RING = 1024
	VIEW_RING = 256
	LOG_RING = 256
	LANES = 64
	LANE_SAMPLES = 2048

	def __init__(self, path=None):
		self.libanton = ctypes.cdll.LoadLibrary(path or library_path())
		self.rt = None
		self._declare()
		if self.libanton.anton_api_version() != ANTON_API_VERSION:
			raise RuntimeError("libanton API %d, the wrapper speaks %d" % (
				self.libanton.anton_api_version(), ANTON_API_VERSION))
		self._values = (anton_value_event * self.VALUES_RING)()
		self._view = (anton_view_event * self.VIEW_RING)()
		self._log = (anton_log_line * self.LOG_RING)()
		self._lanes = (anton_lane_sample * self.LANES)()
		self._lane_samples = (anton_lane_stamped * self.LANE_SAMPLES)()

	def _declare(self):
		lib = self.libanton
		p = ctypes.c_void_p
		i = ctypes.c_int
		s = ctypes.c_char_p
		out = ctypes.POINTER(ctypes.c_void_p)
		signatures = {
			"anton_api_version": (i, []),
			"anton_version": (s, []),
			"anton_options_init": (None, [ctypes.POINTER(anton_options)]),
			"anton_create": (p, [ctypes.POINTER(anton_options)]),
			"anton_destroy": (None, [p]),
			"anton_alive": (i, [p]),
			"anton_last_error": (i, [p, ctypes.c_char_p, i]),
			"anton_free": (None, [p]),
			"anton_source_load": (i, [p, i, s, s, s, i, i]),
			"anton_source_layout": (i, [p, i, s]),
			"anton_source_unload": (i, [p, i, i]),
			"anton_source_foreground": (i, [p, i, i]),
			"anton_source_ports": (i, [p, i, s, i]),
			"anton_page_view": (i, [p, i, i, out, i]),
			"anton_pages": (i, [p, i, out, i]),
			"anton_detail_close": (i, [p, i, i]),
			"anton_set_value": (i, [p, i, i, s, ctypes.c_double, i]),
			"anton_step_value": (i, [p, i, i, s, i, i]),
			"anton_reset_value": (i, [p, i, i, s, i]),
			"anton_turn_pot": (i, [p, i, i, i, i, i]),
			"anton_touch_pot": (i, [p, i, i, i, i]),
			"anton_switch_pot": (i, [p, i, i, i, i]),
			"anton_switch_control": (i, [p, i, i, i, i, i]),
			"anton_set_active_value": (i, [p, i, i, s, i]),
			"anton_step_active_value": (i, [p, i, i, i, i]),
			"anton_read_values": (i, [p, ctypes.POINTER(anton_value_event), i, ctypes.POINTER(i)]),
			"anton_read_lanes": (i, [p, ctypes.POINTER(anton_lane_sample), i, ctypes.POINTER(i)]),
			"anton_read_lane_samples": (i, [p, ctypes.POINTER(anton_lane_stamped), i, ctypes.POINTER(i)]),
			"anton_read_view": (i, [p, ctypes.POINTER(anton_view_event), i, ctypes.POINTER(i)]),
			"anton_read_log": (i, [p, ctypes.POINTER(anton_log_line), i, ctypes.POINTER(i)]),
			"anton_lanes": (i, [p, i, out, i]),
			"anton_state_get": (i, [p, i, s, i]),
			"anton_state_set": (i, [p, i, s, i]),
			"anton_stats": (i, [p, out]),
			"anton_request_paint": (i, [p, i, i, i]),
			"anton_widget_watch": (i, [p, i, i, i, i]),
			"anton_widget_frame": (i, [p, i, i, out, ctypes.POINTER(i), ctypes.POINTER(ctypes.c_uint32)]),
			"anton_touch_control": (i, [p, i, i, i, ctypes.c_float, ctypes.c_float, i, i]),
			"anton_pot_control": (i, [p, i, i, i, i, i, i]),
		}
		for name, (restype, argtypes) in signatures.items():
			function = getattr(lib, name)
			function.restype = restype
			function.argtypes = argtypes

	# --- errors ---

	def last_error(self):
		buffer = ctypes.create_string_buffer(512)
		self.libanton.anton_last_error(self.rt, buffer, len(buffer))
		return _text(buffer.value)

	def _check(self, call, result):
		if result < 0:
			raise AntonError(call, result, self.last_error())
		return result

	def _json(self, call, function, *args):
		pointer = ctypes.c_void_p()
		self._check(call, function(*args[:-1], ctypes.byref(pointer), *args[-1:]))
		try:
			return json.loads(ctypes.string_at(pointer.value).decode("utf-8", "replace"))
		finally:
			self.libanton.anton_free(pointer)

	# --- the runtime ---

	def version(self):
		return _text(self.libanton.anton_version())

	def create(self, directory, transport=ANTON_TRANSPORT_JACK, lane_rate=200, model="mk2",
			clock_port=ANTON_PORT_DIN1, timeout_ms=30000, tools_dir=None, log_trace=False,
			widget_op_cap=4096, widget_rate=30, paint_purity=ANTON_PAINT_PURITY_WARN,
			lua_watchdog_ms=250):
		"""The runtime (one per process, created once): starts the firmware and
		waits until it runs. directory: the instance directory (card, EEPROM).
		paint_purity: ANTON_PAINT_PURITY_OFF, _WARN or _REFUSE (anton.h
		"Paint purity"). lua_watchdog_ms: a main-loop pass's budget for a
		preset's Lua before the call running over gets a Lua error (250; -1:
		off)."""
		options = anton_options()
		self.libanton.anton_options_init(ctypes.byref(options))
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
		rt = self.libanton.anton_create(ctypes.byref(options))
		if not rt:
			raise AntonError("anton_create", ANTON_EIO, self.last_error())
		self.rt = ctypes.c_void_p(rt)
		return self

	def destroy(self):
		"""Also of a dead runtime: its JACK clients close."""
		if self.rt:
			self.libanton.anton_destroy(self.rt)
			self.rt = None

	def alive(self):
		"""True while the runtime runs; False once it is dead (ANTON_EDEAD: the
		firmware asked for a reset; read_log tells why) or there is none.
		Lock-free: for every tick."""
		return bool(self.rt) and self.libanton.anton_alive(self.rt) == 1

	# --- sources ---

	def source_load(self, slot, preset, lua=None, jackname=None, jack_out=ANTON_PORT_PORT1,
			timeout_ms=30000):
		"""A preset (.epr with lua, or the .lua beside it; or an .eproj) as the
		source in slot (0-71), its JACK client named jackname (None: none); the
		other sources run on. The files are checked and written on this thread
		(in-process, milliseconds); the wait for onReady is the long part."""
		return self._check("anton_source_load", self.libanton.anton_source_load(
			self.rt, slot, _bytes(str(preset)), _bytes(lua and str(lua)), _bytes(jackname),
			jack_out, timeout_ms))

	def source_layout(self, slot, layout="auto"):
		"""Which layout of an editor project the next source_load into slot
		places (API 11): "auto" (None; the mk2 one when it has controls,
		else the Mini's), "mk2" or "mini". Kept for the slot until set
		again; an .epr ignores it. A Mini layout's source reports the Mini's
		4 x 2 grid in its page view ("grid", "buttons"; docs/mini-plan.md)."""
		return self._check("anton_source_layout", self.libanton.anton_source_layout(
			self.rt, slot, _bytes(layout)))

	def source_unload(self, slot, timeout_ms=10000):
		return self._check("anton_source_unload", self.libanton.anton_source_unload(self.rt, slot, timeout_ms))

	def source_foreground(self, slot, timeout_ms=1000):
		"""The source on the firmware's screen (-1: none)."""
		return self._check("anton_source_foreground", self.libanton.anton_source_foreground(
			self.rt, slot, timeout_ms))

	def source_ports(self, slot, map=None, timeout_ms=2000):
		"""The port map of the source in slot (API 10; include/anton.h "The
		port map"): map a dict (or its JSON text)
		{"outputs": {"midi1": {"label": "Chain", "to": "chain"}, "usbdev1":
		{"label": "Off", "to": None}, ...}, "inputs": {"midi1": {"label":
		"Keys"}}, "merge": False}, ids midi1, midi2, usbdev1, usbdev2,
		usbhost1, usbhost2, ctrl; "to" "chain", "port" or None. None: back
		to the default. A refused map raises AntonError (EINVAL, EREFUSED for
		two interfaces of one port to the chain without "merge"), its reason
		in the message."""
		text = map if isinstance(map, str) or map is None else json.dumps(map)
		return self._check("anton_source_ports", self.libanton.anton_source_ports(
			self.rt, slot, _bytes(text), timeout_ms))

	# --- page views and input ---

	def page_view(self, slot, page=0, timeout_ms=2000):
		"""01 52's document of page (1-based; 0: the current one), as a dict."""
		return self._json("anton_page_view", self.libanton.anton_page_view, self.rt, slot, page, timeout_ms)

	def pages(self, slot, timeout_ms=2000):
		"""{"current": id, "device": "mk2" | "mini", "pages": [{"id", "name",
		"hidden"[, "detail": True]}]}"""
		return self._json("anton_pages", self.libanton.anton_pages, self.rt, slot, timeout_ms)

	def detail_close(self, slot, timeout_ms=1000):
		"""The detail page shown over the slot's current page closed (a back
		button), as its script's pages.closeDetail(); ANTON_EREFUSED when none
		was shown (the page view's "overlay" says beforehand). API next
		(S1b-1)."""
		return self._check("anton_detail_close", self.libanton.anton_detail_close(
			self.rt, slot, timeout_ms))

	def set_value(self, slot, control, value, value_id=None, timeout_ms=1000):
		return self._check("anton_set_value", self.libanton.anton_set_value(
			self.rt, slot, control, _bytes(value_id), float(value), timeout_ms))

	def step_value(self, slot, control, steps, value_id=None, timeout_ms=1000):
		return self._check("anton_step_value", self.libanton.anton_step_value(
			self.rt, slot, control, _bytes(value_id), steps, timeout_ms))

	def reset_value(self, slot, control, value_id=None, timeout_ms=1000):
		return self._check("anton_reset_value", self.libanton.anton_reset_value(
			self.rt, slot, control, _bytes(value_id), timeout_ms))

	def turn_pot(self, slot, pot, delta, flags=0, timeout_ms=1000):
		return self._check("anton_turn_pot", self.libanton.anton_turn_pot(
			self.rt, slot, pot, delta, flags, timeout_ms))

	def touch_pot(self, slot, pot, on, timeout_ms=1000):
		return self._check("anton_touch_pot", self.libanton.anton_touch_pot(
			self.rt, slot, pot, 1 if on else 0, timeout_ms))

	def switch_pot(self, slot, pot, down, timeout_ms=1000):
		"""Knob pot (1-12, the page view's "knobs"; a Mini preset's 9-12 are
		its context buttons) pushed (down True) or let go: the control on it
		hears it in its setSwitchCallback (API 11)."""
		return self._check("anton_switch_pot", self.libanton.anton_switch_pot(
			self.rt, slot, pot, 1 if down else 0, timeout_ms))

	def set_active_value(self, slot, control, value_id, timeout_ms=1000):
		return self._check("anton_set_active_value", self.libanton.anton_set_active_value(
			self.rt, slot, control, _bytes(value_id), timeout_ms))

	def step_active_value(self, slot, control, direction, timeout_ms=1000):
		return self._check("anton_step_active_value", self.libanton.anton_step_active_value(
			self.rt, slot, control, direction, timeout_ms))

	# --- rings (non-blocking); each returns (entries, overflowed); a dead
	# runtime's values, lanes and view raise AntonError(ANTON_EDEAD) once
	# drained, read_log keeps working ---

	def read_values(self):
		"""[(slot, control, value_id, value, midi_value|None, origin, text)], overflowed"""
		overflow = ctypes.c_int(0)
		n = self._check("anton_read_values", self.libanton.anton_read_values(
			self.rt, self._values, self.VALUES_RING, ctypes.byref(overflow)))
		events = [(e.slot, e.control, _text(e.value_id), e.value,
			None if e.midi_value < 0 else e.midi_value, e.origin, _text(e.text))
			for e in self._values[:n]]
		return events, bool(overflow.value)

	def read_lanes(self):
		"""[(slot, name, value, seq)] of the lanes with new samples, overflowed"""
		overflow = ctypes.c_int(0)
		n = self._check("anton_read_lanes", self.libanton.anton_read_lanes(
			self.rt, self._lanes, self.LANES, ctypes.byref(overflow)))
		lanes = [(e.slot, _text(e.name), e.value, e.seq) for e in self._lanes[:n]]
		return lanes, bool(overflow.value)

	def read_lane_samples(self, max_samples=None):
		"""[LaneSample(slot, lane_id, name, time_us, jack_frames|None, value, seq)],
		overflowed: every sample of every lane since the last read, oldest first
		(API 13; the ring holds 8192, overflowed: the oldest were lost).
		time_us is CLOCK_MONOTONIC in microseconds (time.monotonic_ns() // 1000),
		the sender's stamp (a native modulation's: its 1 ms grid); jack_frames
		the JACK frame time of time_us when a JACK client runs. Reads until the
		ring is empty, or max_samples."""
		samples, overflowed = [], False
		while max_samples is None or len(samples) < max_samples:
			room = self.LANE_SAMPLES if max_samples is None else min(
				self.LANE_SAMPLES, max_samples - len(samples))
			overflow = ctypes.c_int(0)
			n = self._check("anton_read_lane_samples", self.libanton.anton_read_lane_samples(
				self.rt, self._lane_samples, room, ctypes.byref(overflow)))
			overflowed = overflowed or bool(overflow.value)
			samples += [LaneSample(e.slot, e.lane_id, _text(e.name), e.time_us,
				e.jack_frames if e.flags & ANTON_LANE_JACK_FRAMES else None, e.value, e.seq)
				for e in self._lane_samples[:n]]
			if n < room:
				break
		return samples, overflowed

	def read_view(self):
		"""[(slot, kind, page, arg)], overflowed (then re-read the page views)"""
		overflow = ctypes.c_int(0)
		n = self._check("anton_read_view", self.libanton.anton_read_view(
			self.rt, self._view, self.VIEW_RING, ctypes.byref(overflow)))
		return [(e.slot, e.kind, e.page, e.arg) for e in self._view[:n]], bool(overflow.value)

	def read_log(self):
		"""[(level, time_ms, text)], overflowed"""
		overflow = ctypes.c_int(0)
		n = self._check("anton_read_log", self.libanton.anton_read_log(
			self.rt, self._log, self.LOG_RING, ctypes.byref(overflow)))
		return [(e.level, e.time_ms, _text(e.text)) for e in self._log[:n]], bool(overflow.value)

	def lanes(self, slot=-1, timeout_ms=2000):
		"""[{"slot", "bank", "bankSlot", "name", "id", "samples", "min", "max", "range",
		"declared", "timing"}]: "range" the declared one ("0..1", "-1..1") from the
		start where the sender declared it (a modulation), else what has been seen;
		"id" the lane_id of its timestamped samples (None before its first)"""
		return self._json("anton_lanes", self.libanton.anton_lanes, self.rt, slot, timeout_ms)

	# --- state ---

	def state_get(self, slot, path, timeout_ms=10000):
		return self._check("anton_state_get", self.libanton.anton_state_get(
			self.rt, slot, _bytes(str(path)), timeout_ms))

	def state_set(self, slot, path, timeout_ms=30000):
		return self._check("anton_state_set", self.libanton.anton_state_set(
			self.rt, slot, _bytes(str(path)), timeout_ms))

	# --- Lua widgets (L3) ---

	def request_paint(self, slot, control, timeout_ms=2000):
		"""The widget's paint recorded now (a FRAME_READY follows)."""
		return self._check("anton_request_paint", self.libanton.anton_request_paint(
			self.rt, slot, control, timeout_ms))

	def widget_watch(self, slot, control, on=True, timeout_ms=2000):
		"""The widget in (on) or out of the visible set: recorded now, then
		whenever dirty, at most widget_rate times a second. control 0 with
		on False: every widget of the slot out."""
		return self._check("anton_widget_watch", self.libanton.anton_widget_watch(
			self.rt, slot, control, 1 if on else 0, timeout_ms))

	def widget_frame(self, slot, control):
		"""(display list as bytes, generation); (b"", 0) before the first
		frame. Copied out of the library's buffer."""
		pointer = ctypes.c_void_p()
		length = ctypes.c_int(0)
		generation = ctypes.c_uint32(0)
		self._check("anton_widget_frame", self.libanton.anton_widget_frame(
			self.rt, slot, control, ctypes.byref(pointer), ctypes.byref(length),
			ctypes.byref(generation)))
		if not pointer.value or length.value <= 0:
			return b"", generation.value
		return ctypes.string_at(pointer.value, length.value), generation.value

	def touch_control(self, slot, control, event, x, y, touch_id=0, timeout_ms=1000):
		"""A touch (ANTON_TOUCH_*) at x, y (the control's logical coordinates)
		to the widget's touch callback."""
		return self._check("anton_touch_control", self.libanton.anton_touch_control(
			self.rt, slot, control, event, float(x), float(y), touch_id, timeout_ms))

	def pot_control(self, slot, control, pot, event, delta=0, timeout_ms=1000):
		"""Knob pot (1-12, one of the control's inputs) to the widget's knob
		callbacks: ANTON_POT_CHANGE by delta (the callback's own units), a touch,
		or ANTON_POT_TURN/ANTON_POT_TURN_FINE: delta knob steps scaled as the unit
		scales its knob (an encoder detent: 3 ANTON_POT_TURN steps)."""
		return self._check("anton_pot_control", self.libanton.anton_pot_control(
			self.rt, slot, control, pot, event, delta, timeout_ms))

	def switch_control(self, slot, control, pot, down, timeout_ms=1000):
		"""Knob pot (1-12, one of the control's inputs; a Mini preset's
		context button 9-12) pushed (down True) or let go, to that control's
		setSwitchCallback on any page (switch_pot reaches the current page's
		only); ANTON_EINVAL when the pot is not one of its inputs,
		ANTON_EREFUSED without such a control or switch callback (API 12)."""
		return self._check("anton_switch_control", self.libanton.anton_switch_control(
			self.rt, slot, control, pot, 1 if down else 0, timeout_ms))

	# --- statistics ---

	def stats(self):
		pointer = ctypes.c_void_p()
		self._check("anton_stats", self.libanton.anton_stats(self.rt, ctypes.byref(pointer)))
		try:
			return json.loads(ctypes.string_at(pointer.value).decode("utf-8", "replace"))
		finally:
			self.libanton.anton_free(pointer)

# ******************************************************************************
