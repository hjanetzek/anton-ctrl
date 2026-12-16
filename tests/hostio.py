"""hostio.py - include/anton_hostio.h (libanton's host-I/O backend) through
ctypes, for the tests (tests/hostio_test.py): a port, its cycles driven
like a host's audio thread, a synthetic transport (BBT from a tempo) and the
output's note ons at their transport frames."""
import ctypes

ANTON_PORT_PORT1 = 0


class anton_hostio_options(ctypes.Structure):
	_fields_ = [("struct_size", ctypes.c_int), ("rate", ctypes.c_double),
		("max_block", ctypes.c_int)]


class anton_hostio_event(ctypes.Structure):
	_fields_ = [("frame", ctypes.c_uint32), ("port", ctypes.c_int32), ("size", ctypes.c_uint32),
		("data", ctypes.POINTER(ctypes.c_uint8))]


class anton_hostio_position(ctypes.Structure):
	_fields_ = [("at_frame", ctypes.c_uint32), ("rolling", ctypes.c_int),
		("frame", ctypes.c_double), ("bbt", ctypes.c_int), ("bar", ctypes.c_double),
		("bar_beat", ctypes.c_double), ("beats_per_bar", ctypes.c_double),
		("beat_unit", ctypes.c_double), ("bpm", ctypes.c_double)]


class anton_hostio_cycle_args(ctypes.Structure):
	_fields_ = [("struct_size", ctypes.c_int), ("nframes", ctypes.c_uint32),
		("in_", ctypes.POINTER(anton_hostio_event)), ("in_count", ctypes.c_int),
		("position", ctypes.POINTER(anton_hostio_position)),
		("out", ctypes.POINTER(anton_hostio_event)), ("out_max", ctypes.c_int),
		("out_bytes", ctypes.POINTER(ctypes.c_uint8)), ("out_bytes_size", ctypes.c_uint32),
		("out_count", ctypes.c_int)]


def declare(lib):
	p = ctypes.c_void_p
	lib.anton_hostio_options_init.restype = None
	lib.anton_hostio_options_init.argtypes = [ctypes.POINTER(anton_hostio_options)]
	lib.anton_hostio_open.restype = p
	lib.anton_hostio_open.argtypes = [p, ctypes.c_int, ctypes.POINTER(anton_hostio_options),
		ctypes.c_int]
	lib.anton_hostio_close.restype = ctypes.c_int
	lib.anton_hostio_close.argtypes = [p, ctypes.c_int]
	lib.anton_hostio_cycle.restype = ctypes.c_int
	lib.anton_hostio_cycle.argtypes = [p, ctypes.POINTER(anton_hostio_cycle_args)]


class Port:
	"""a host-I/O port of slot; cycle() one cycle: [(frame, port, bytes)] out"""

	OUT_MAX = 512
	OUT_BYTES = 65536

	def __init__(self, an, slot, rate=48000, max_block=4096):
		self.an = an
		self.lib = an.libanton
		declare(self.lib)
		options = anton_hostio_options()
		self.lib.anton_hostio_options_init(ctypes.byref(options))
		options.rate = rate
		options.max_block = max_block
		handle = self.lib.anton_hostio_open(an.rt, slot, ctypes.byref(options), 5000)
		if not handle:
			raise RuntimeError("anton_hostio_open: " + an.last_error())
		self.handle = ctypes.c_void_p(handle)
		self.out = (anton_hostio_event * self.OUT_MAX)()
		self.out_bytes = (ctypes.c_uint8 * self.OUT_BYTES)()
		self.args = anton_hostio_cycle_args()
		self.args.struct_size = ctypes.sizeof(anton_hostio_cycle_args)
		self._keep = []

	def cycle(self, nframes, position=None, inputs=(), out_max=None):
		a = self.args
		a.nframes = nframes
		if inputs:
			events = (anton_hostio_event * len(inputs))()
			self._keep = []
			for e, (frame, port, data) in zip(events, inputs):
				buf = (ctypes.c_uint8 * len(data))(*data)
				self._keep.append(buf)
				e.frame, e.port, e.size = frame, port, len(data)
				e.data = ctypes.cast(buf, ctypes.POINTER(ctypes.c_uint8))
			a.in_ = ctypes.cast(events, ctypes.POINTER(anton_hostio_event))
			a.in_count = len(inputs)
			self._keep.append(events)
		else:
			a.in_ = None
			a.in_count = 0
		a.position = ctypes.pointer(position) if position is not None else None
		a.out = ctypes.cast(self.out, ctypes.POINTER(anton_hostio_event))
		a.out_max = out_max or self.OUT_MAX
		a.out_bytes = ctypes.cast(self.out_bytes, ctypes.POINTER(ctypes.c_uint8))
		a.out_bytes_size = self.OUT_BYTES
		result = self.lib.anton_hostio_cycle(self.handle, ctypes.byref(a))
		if result != 0:
			raise RuntimeError("anton_hostio_cycle: %d" % result)
		out = []
		for i in range(a.out_count):
			e = self.out[i]
			out.append((e.frame, e.port, bytes(e.data[:e.size])))
		return out

	def close(self):
		if self.handle:
			self.lib.anton_hostio_close(self.handle, 5000)
			self.handle = None


def position(frame, rolling, bpm, rate=48000, beats_per_bar=4, bbt=True, quantize_ticks=None):
	"""the transport at frame (a constant tempo from frame 0) as LV2's
	time:Position; quantize_ticks: the beat cut down to whole ticks of that
	many a beat (jalv's from JACK's BBT)"""
	p = anton_hostio_position()
	p.rolling = 1 if rolling else 0
	p.frame = frame
	p.bbt = 1 if bbt else 0
	beats = frame / rate * bpm / 60.0
	if quantize_ticks:
		beats = int(beats * quantize_ticks) / quantize_ticks
	p.bar = float(int(beats // beats_per_bar))
	p.bar_beat = beats - p.bar * beats_per_bar
	p.beats_per_bar = beats_per_bar
	p.beat_unit = 4
	p.bpm = bpm
	return p
