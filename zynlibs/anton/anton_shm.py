#!/usr/bin/python3
# -*- coding: utf-8 -*-
# ******************************************************************************
# ZYNTHIAN PROJECT: the Anton plugin's UI over shared memory, the reader side
#
# docs/lv2-shm-protocol.md (protocol 1.1): anton.lv2 publishes one slot's UI state
# in /dev/shm/anton_<pid>_<slot>; a UI reads it and writes what it shows (its
# reader block) and its input (the command ring) into anton_<pid>_<slot>.cmd.
# This module is that UI side in pure Python (standard library only; no Qt, no
# Tk, no uniwidgets), shared by zynthian-ui and the anton.lv2 bundle's widget:
#
#   shm = AntonShm(pid)                 one attachment (or acquire(): shared per process)
#   shm.show(page=0)                    the UI shows the slot: heartbeat, page, widgets
#   ch = shm.poll()                     each UI tick; cheap when nothing moved
#   if ch: ... shm.pages, shm.view, shm.detail, shm.values, shm.frames, shm.status
#   shm.set_value(control, 0.5)         commands (queued when the lock is busy)
#   shm.close()
#
# Protocol 1.1 (§11-§15; used when the writer's features say so, else 1.0):
#
#   shm.watch([2, 3]) / shm.watch_all() the pages mirrored (the block's watch_pages)
#   shm.page_view(p), shm.page_meta(p)  a page's view from its PAGE_VIEWS entry (parsed
#                                       when asked for, the shown page at once, others
#                                       at most PARSE_PER_POLL a poll)
#   shm.page_fresh(p), shm.page_gen(p)  its stamp against PAGE_GENS
#   shm.followed                        the source's current page as a reader shows it (§12.3)
#   shm.view_of(p)                      p's view: its entry, else VIEW / DETAIL_VIEW showing p
#   shm.settled                         no burst (§13.5) or fill in progress
#
# Threads: poll(), show(), hide() and close() from one thread (the UI's); the
# command calls from any thread (a mutex serialises the producer path).
# ******************************************************************************

import errno
import fcntl
import json
import logging
import mmap
import os
import stat
import struct
import threading
import time
from collections import deque, namedtuple

log = logging.getLogger("anton_shm")

M = 0xFFFFFFFF
NONE_BLOCK = 0xFFFFFFFF
SHM_DIR = "/dev/shm"
PROTOCOL_MAJOR, PROTOCOL_MINOR = 1, 1

# ---- the state file (§2) --------------------------------------------------------------------------

STATE_MAGIC = b"ANTN"
HEADER_LEN = 256
H_MAGIC, H_MAJOR, H_MINOR, H_HDRLEN, H_FILELEN = 0, 4, 6, 8, 12
W_GEN_ANY, W_SLOT, W_WRITER_PID, W_FLAGS = 4, 5, 6, 7         # u32 word indices
H_NONCE = 32
W_WRITER_BEAT, W_FEATURES, W_NSEC, W_SECTAB = 10, 11, 12, 13
W_STATUS, W_READERS_PRESENT, W_ERROR_GEN = 14, 15, 16
H_ERROR = 68            # i32 last_error, u32 cmd, u32 pid, char[64] text

FLAG_ALIVE, FLAG_DEVICE_MINI = 1, 2
STATUS_RUNTIME_ALIVE, STATUS_LOADING, STATUS_NO_PRESET = 1, 2, 4
FEATURE_VIEW_PER_READER, FEATURE_BITMAP_ONLY = 1, 2
FEATURE_PAGE_GENS, FEATURE_PAGE_VIEWS = 4, 8                   # 1.1 (§11, §12-§14)

SEC_PAGES, SEC_VIEW, SEC_DETAIL_VIEW, SEC_VALUES, SEC_WIDGETS = 1, 2, 3, 4, 5
SEC_PAGE_GENS, SEC_PAGE_VIEWS = 6, 7                            # 1.1
SECTIONS = (SEC_PAGES, SEC_VIEW, SEC_DETAIL_VIEW, SEC_VALUES, SEC_WIDGETS, SEC_PAGE_GENS, SEC_PAGE_VIEWS)
SINGLE_BUFFERED = (SEC_VALUES, SEC_PAGE_GENS)                   # (buffer 1's offset is 0)
SECTION_ENTRY = 32
VIEW_PREFIX = 16

PAGE_GENS_HEADER = 16                                           # n, pages_gen, all_gen, reserved; u32[n]
PV_DIR_HEADER = 16                                              # n, states, pool, pool size
PV_DIR_ENTRY = struct.Struct("<IIII")                           # page id, capacity, offset 0, offset 1
PV_PAGES = 32                                                   # entries 0-31 (page ids 1-31; 0 unused)
PV_STATES = 33                                                  # state 0 (burst_done), states 1-32
PV_STATE = 32                                                   # page id, gen, active, len0, len1

VALUE_RECORD = 128
VALUE_FMT = struct.Struct("<Iiiid32s48s")       # seq, control, midi, origin, display, value id, text

DIR_HEADER = 16
DIR_ENTRY = struct.Struct("<iIII")              # control, capacity, offset 0, offset 1
ENTRY_STATE = 32                                # control, gen, active, len0, len1, frame gen

# ---- the .cmd file (§5, §6) -----------------------------------------------------------------------

CMD_MAGIC = b"ANTC"
C_WRITE_INDEX, C_READ_INDEX = 4, 5              # u32 word indices
C_NONCE = 24
BLOCK_SIZE = 64
B_OWNER, B_BEAT, B_PAGE, B_WGEN, B_WMODE, B_WN, B_MAJOR, B_MINOR, B_CAPS, B_RATE, B_WATCH = range(11)
WIDGET_LIST_MAX = 64
RECORD = struct.Struct("<HHiiIdd32s")           # cmd, flags, control, arg, producer, value, y, value id

WIDGETS_NONE, WIDGETS_PAGE, WIDGETS_LIST = 0, 1, 2
CAP_ED, CAP_BITMAP_ONLY, CAP_ALL_VALUES = 1, 2, 4
CAPS_DEFAULT = CAP_ED | CAP_ALL_VALUES

CMD_SET_VALUE, CMD_STEP_VALUE, CMD_RESET_VALUE = 1, 2, 3
CMD_TURN_POT, CMD_TOUCH_POT, CMD_SWITCH_POT = 4, 5, 6
CMD_SET_ACTIVE_VALUE, CMD_STEP_ACTIVE_VALUE = 7, 8
CMD_TOUCH_CONTROL, CMD_POT_CONTROL, CMD_SWITCH_CONTROL = 9, 10, 11
CMD_DETAIL_CLOSE, CMD_REQUEST_PAINT = 12, 13
_POT_CMDS = (CMD_TURN_POT, CMD_TOUCH_POT, CMD_SWITCH_POT)

# ---- timing (§1.4, §1.5, §5) ------------------------------------------------------------------------

BEAT_EVERY = 0.2            # the reader's heartbeat (the spec: at least every 250 ms)
WRITER_SILENT = 2.0         # writer_beat unchanged that long: not responding
CHECK_EVERY = 1.0           # inode / magic checks, attach retries, block claims
STALE_BLOCK = 5.0           # a live owner's beat unchanged that long may be taken over
LOCK_RETRY = 0.002          # the producer's retry window, in 0.2 ms sleeps
LOCK_SLEEP = 0.0002
FOLLOW_MAX = 1.0            # §12.3: a page switch shown with a stale entry at the latest after this
SETTLE_MAX = 1.0            # §13.5: a burst or fill counts as complete at the latest after this
PRESENT_GAP = 1.0           # polls missing this long: the writer saw the block absent (a fill follows)
PARSE_PER_POLL = 2          # hidden pages' entries parsed a poll (§13.6)

ViewMeta = namedtuple("ViewMeta", "values_at layout_gen page block")
PageMeta = namedtuple("PageMeta", "values_at layout_gen page stamp")        # a PAGE_VIEWS entry's prefix
PageGens = namedtuple("PageGens", "pages_gen all_gen gens")                 # PAGE_GENS (gens: u32[n])
Value = namedtuple("Value", "display midi text origin")
Frame = namedtuple("Frame", "data frame_gen")
Error = namedtuple("Error", "code cmd pid text")


class Changes:
	"""What one poll found: kinds (a set of "attach", "detach", "pages", "view", "layout", "detail",
	"detail_layout", "values", "frames", "status", "error", "readers", "responding", "block"; 1.1:
	"page_gens" (PAGE_GENS moved), "page_list" (its pages_gen), "all_pages" (its all_gen: a bulk
	change), "page_views" (entries with new content), "page_layout" (an entry's layout_gen moved),
	"follow" (followed moved), "settled" (a burst or fill completed)), values (the (control, value
	id) keys that changed), frames (control ids); 1.1: page_gens (the page ids whose page_gen moved),
	page_views (the page ids whose entry has new content), page_layouts (those whose layout_gen moved:
	rebuild; the others: diff by control id)"""

	__slots__ = ("kinds", "values", "frames", "page_gens", "page_views", "page_layouts")

	def __init__(self):
		self.kinds, self.values, self.frames = set(), set(), set()
		self.page_gens, self.page_views, self.page_layouts = set(), set(), set()

	def __bool__(self):
		return bool(self.kinds)

	def merge(self, other):
		for k in self.__slots__:
			getattr(self, k).update(getattr(other, k))

	def __repr__(self):
		pv = f", page_views={sorted(self.page_views)}, page_layouts={sorted(self.page_layouts)}" if self.page_views else ""
		return f"Changes({sorted(self.kinds)}, values={len(self.values)}, frames={sorted(self.frames)}{pv})"


def _args(arg2=0, arg3=0):
	"""arg2 and arg3 of a command without a value id (9, 10): i32 at 32 and 36 of the record (§6.1)"""
	return struct.pack("<ii", int(arg2), int(arg3))


def cmd_args(value_id_bytes):
	"""(arg2, arg3) of a record's value id field (commands 9, 10)"""
	return struct.unpack_from("<ii", bytes(value_id_bytes).ljust(8, b"\0"), 0)


def _cstr(b):
	return bytes(b).split(b"\0", 1)[0].decode("utf-8", "replace")


def pid_alive(pid):
	"""kill(pid, 0): ESRCH = gone; EPERM = alive (another user's)"""
	if pid <= 0:
		return False
	try:
		os.kill(pid, 0)
	except ProcessLookupError:
		return False
	except PermissionError:
		return True
	return True


def find_slots(pid, shm_dir=SHM_DIR):
	"""The slots of pid's state files in shm_dir (§1.2): names anton_<pid>_<slot>, no .cmd/.tmp"""
	prefix = f"anton_{pid}_"
	out = []
	try:
		names = os.listdir(shm_dir)
	except OSError:
		return out
	for n in names:
		if n.startswith(prefix) and n[len(prefix):].isdigit():
			out.append(int(n[len(prefix):]))
	return sorted(out)


def state_path(pid, slot, shm_dir=SHM_DIR):
	return os.path.join(shm_dir, f"anton_{pid}_{slot}")


def _open_cmd(path):
	"""The .cmd file read-write (a hook: tests make it fail as another user's file would)"""
	return os.open(path, os.O_RDWR)


class _Section:
	__slots__ = ("sid", "index", "gen_w", "active_w", "len_w", "cap", "off", "seen", "bad")

	def __init__(self, sid, index, base, cap, off0, off1):
		self.sid, self.index = sid, index
		self.gen_w, self.active_w, self.len_w = (base + 4) // 4, (base + 8) // 4, (base + 24) // 4
		self.cap, self.off = cap, (off0, off1)
		self.seen = 0               # (gen 0: never published)
		self.bad = None


class AntonShm:
	"""One attachment to an instance's two files. pid: the plugin host's (plugin_pid()); slot: the
	instance's slot, or None to find it (§1.2: the only file of pid, else slot_port() -> the
	plugin's shm_slot output port). caps: the reader block's (§5.2). minor: the protocol minor this
	reader speaks (1; 0: as a 1.0 reader, the writer's 1.1 features ignored). shm_dir, clock: for
	tests."""

	def __init__(self, pid=None, slot=None, caps=CAPS_DEFAULT, slot_port=None, shm_dir=SHM_DIR,
				 clock=time.monotonic, minor=PROTOCOL_MINOR):
		self.pid, self.slot_hint = pid, slot
		self.minor = minor
		self.caps, self.slot_port, self.shm_dir, self.clock = caps, slot_port, shm_dir, clock
		self.mypid = os.getpid()
		# what the UI asks for (show / hide)
		self.shown = False
		self.page = 0
		self.widgets_mode = WIDGETS_PAGE
		self.widget_list = ()
		self.widget_rate = 0
		self.frame_filter = None        # None: every directory entry's frames; else a set of controls
		self._watch_set = frozenset()  # 1.1: the pages mirrored (watch())
		self._watch_all = False    # 1.1: every page PAGES lists (watch_all())
		self._qlock = threading.Lock()
		self._queue = deque()
		self._after_copy = None         # tests: called between a copy and its re-check
		self._reset()
		self._t_try = -1e9

	# ---- state ------------------------------------------------------------------------------------

	def _reset(self):
		self.attached = False
		self.full = False               # the .cmd file is ours to write (a full UI, §1.1)
		self.block = None               # our reader block's index
		self.slot = None
		self.path = None
		self.nonce = None
		self.writer_pid = None
		self.features = 0
		self.flags = 0
		self.status = 0
		self.readers_present = 0
		self.responding = False
		self.pages = None
		self._view = self._detail = None
		self._vraw = {}                 # "view" / "detail" -> content not parsed yet (1.1: parsed when asked for)
		self.view_meta = None
		self.detail_meta = None
		self.page_gens = None           # 1.1: PageGens
		self.followed = None            # 1.1 (1.0: VIEW's page): the source's current page as shown (§12.3)
		self.burst_done = None          # 1.1: PAGE_VIEWS state 0
		self.values = {}                # (control, value id) -> Value
		self.frames = {}                # control -> Frame
		self.directory = {}             # control -> (entry index, capacity, off0, off1)
		self.error = None
		self.error_gen = None
		self.sent = 0                   # records written into the ring
		self.dropped = 0                # (never: full rings keep commands queued)
		self._fd = self._mm = self._w = None
		self._cfd = self._cmm = self._cw = None
		self._ino = None
		self._sections = {}
		self._values = None
		self._widgets = None
		self._pg = None                 # 1.1: the PAGE_GENS section
		self._pv = None                 # 1.1: the PAGE_VIEWS directory section
		self._pv_dir = {}               # page -> (capacity, offset 0, offset 1), of the directory content taken
		self._pv_dir_gen = None         # the gen of that content (§13.3's d.seen)
		self._pv_states = None
		self._pv_seen = {}              # page -> its state's gen taken
		self._pv_raw = {}               # page -> content copied, not parsed yet
		self._pv_view = {}              # page -> the parsed view
		self._pv_meta = {}              # page -> PageMeta of the newest content
		self._pv_bad = {}               # page -> the state gen whose content failed to parse
		self._pv_scanned = frozenset()  # the pages whose entries the last scan read
		self._follow_wait = None        # (page, since): PAGES' current page waiting for a fresh entry
		self._burst = None              # (all_gen, since): a bulk change's burst in progress
		self._fill = None               # since: a fill without a bulk change in progress (§13.5)
		self._t_poll = None
		self._rewound = False
		self._recheck = True            # the wanted pages or the block's page may have changed: look again
		self._lazy = False              # wanted entries wait to be parsed
		self._dir_seen = None           # the gen of the WIDGETS directory content taken (§3.4's d.seen)
		self._entry_seen = {}
		self._r = 0
		self._gen_any = None
		self._beat = 0
		self._t_beat = -1e9
		self._writer_beat = None
		self._t_writer = 0.0
		self._t_check = 0.0
		self._t_claim = -1e9
		self._block_obs = {}
		self._wgen = 0
		self._block_sent = None
		self._pending = Changes()

	# ---- the UI's side: what it shows -----------------------------------------------------------

	def show(self, page=0, widgets=WIDGETS_PAGE, widget_rate=0):
		"""The UI shows the slot: heartbeat from the next poll on. page: 0 the source's current
		page; widgets: WIDGETS_NONE, WIDGETS_PAGE (all Lua widgets of the page and its detail) or
		a list of control ids (at most 64); widget_rate: frames a second wanted (0: the writer's)"""
		if isinstance(widgets, int):
			mode, lst = widgets, ()
		else:
			lst = tuple(int(c) for c in widgets)[:WIDGET_LIST_MAX]
			mode = WIDGETS_LIST
		self.shown, self.page, self.widgets_mode, self.widget_list = True, int(page), mode, lst
		self.widget_rate = int(widget_rate)
		self._recheck = True
		self._write_block()

	def hide(self):
		"""The UI no longer shows the slot: the heartbeat stops (the block is kept)"""
		self.shown = False

	# ---- 1.1: the watch set (§12) ---------------------------------------------------------------

	def watch(self, pages):
		"""The pages this reader mirrors besides the one it shows (page ids 1-31; the source's
		current page and its open detail page are served anyway). Written into the block only for
		a writer with PAGE_VIEWS; a set that grew starts a fill (settled waits for it, §13.5)"""
		new = frozenset(int(p) for p in pages if 0 < int(p) < PV_PAGES)
		old = self._watched()
		self._watch_set, self._watch_all = new, False
		self._watch_changed(old)

	def watch_all(self, on=True):
		"""Mirror every page PAGES lists (follows the list as it changes)"""
		old = self._watched()
		self._watch_all = bool(on)
		self._watch_changed(old)

	def _watch_changed(self, old):
		self._recheck = True
		if self._watched() - old and self.attached and self.has_page_views:
			self._fill = self.clock()
		self._write_block()

	def _watched(self):
		if self._watch_all:
			return frozenset(p.get("id") for p in (self.pages or {}).get("pages") or ()
							 if isinstance(p.get("id"), int) and 0 < p.get("id") < PV_PAGES)
		return self._watch_set

	@property
	def watching(self):
		"""The pages watched (watch(), watch_all())"""
		return self._watched()

	def watch_mask(self):
		"""The block's watch_pages (0 unless the writer has PAGE_VIEWS: nothing 1.1-only for a 1.0 writer)"""
		if not self.features & FEATURE_PAGE_VIEWS:
			return 0
		m = 0
		for p in self._watched():
			m |= 1 << p
		return m

	@property
	def has_page_gens(self):
		return bool(self.features & FEATURE_PAGE_GENS) and self._pg is not None

	@property
	def has_page_views(self):
		return bool(self.features & FEATURE_PAGE_VIEWS) and self._pv is not None

	# ---- 1.1: page views (§13) --------------------------------------------------------------------

	def page_gen(self, p):
		"""page_gen[p] of PAGE_GENS (entry 0 for ids beyond the table), None without it"""
		pg = self.page_gens
		if pg is None or not pg.gens:
			return None
		return pg.gens[p] if 0 < p < len(pg.gens) else pg.gens[0]

	def page_meta(self, p):
		"""The prefix of p's newest entry content (PageMeta), None"""
		return self._pv_meta.get(p)

	def page_view(self, p):
		"""p's view from its PAGE_VIEWS entry (parsed now if it wasn't), None while it has none"""
		if p in self._pv_raw:
			self._rewound = False
			self._parse_page(p)
			if self._rewound:
				self._read_values()
		return self._pv_view.get(p)

	def page_fresh(self, p):
		"""p's entry has content whose stamp is page_gen[p] (without PAGE_GENS: has content)"""
		meta = self._pv_meta.get(p)
		if meta is None:
			return False
		g = self.page_gen(p)
		return g is None or meta.stamp == g

	def page_stale(self, p):
		"""p's entry has content, but its stamp is behind PAGE_GENS (shown; a republish follows while p is served)"""
		return p in self._pv_meta and not self.page_fresh(p)

	def view_of(self, p):
		"""Page p's view: its PAGE_VIEWS entry, else VIEW or DETAIL_VIEW when they show p, else None"""
		if p is None:
			return None
		v = self.page_view(p) if p in self._pv_meta else None
		if v is not None:
			return v
		if self.view_meta is not None and self.view_meta.page == p:
			return self.view
		if self.detail_meta is not None and self.detail_meta.page == p:
			return self.detail
		return None

	@property
	def settled(self):
		"""No bulk change's burst and no fill in progress (§13.5): a reader that builds from several
		pages rebuilds once this turns True ("settled" in Changes)"""
		return self._burst is None and self._fill is None

	# ---- VIEW and DETAIL_VIEW (parsed when asked for while the writer has PAGE_VIEWS) ------------

	@property
	def view(self):
		if "view" in self._vraw:
			self._parse_view("view")
		return self._view

	@property
	def detail(self):
		if "detail" in self._vraw:
			self._parse_view("detail")
		return self._detail

	@property
	def view_served(self):
		"""VIEW is the one this reader asked for (§3.2: served iff the prefix's block is ours)"""
		return self.view_meta is not None and self.block is not None and self.view_meta.block == self.block

	# ---- attaching ------------------------------------------------------------------------------

	def set_pid(self, pid, slot=None):
		"""The plugin's host process changed (plugin_pid()): re-attach"""
		if pid != self.pid or slot != self.slot_hint:
			self.close()
			self.pid, self.slot_hint = pid, slot
			self._t_try = -1e9

	def _find(self):
		if self.slot_hint is not None:
			return self.slot_hint
		slots = find_slots(self.pid, self.shm_dir)
		if len(slots) == 1:
			return slots[0]
		if len(slots) > 1 and callable(self.slot_port):
			try:
				s = int(self.slot_port())
			except Exception:
				return None
			return s if s in slots else None
		return None

	def _attach(self, now):
		self._t_try = now
		if self.pid is None:
			return False
		slot = self._find()
		if slot is None:
			return False
		path = state_path(self.pid, slot, self.shm_dir)
		try:
			self._map_state(path, slot)
			self._map_cmd(path + ".cmd")
		except (OSError, ValueError) as e:
			log.debug(f"attach {path}: {e}")
			self._unmap()
			return False
		self.attached, self.slot, self.path = True, slot, path
		self._r = self._w_values_gen()
		self._writer_beat, self._t_writer = self._w[W_WRITER_BEAT], now
		self.responding = True
		self._t_check = now
		if self.has_page_views and (self._watch_set or self._watch_all):
			self._fill = now
		self._pending.kinds.add("attach")
		if self.full:
			self._claim(now)
		return True

	def _map_state(self, path, slot):
		fd = os.open(path, os.O_RDONLY)
		self._fd = fd
		st = os.fstat(fd)
		if st.st_size < 4096 or st.st_size % 4:
			raise ValueError("short")
		mm = mmap.mmap(fd, st.st_size, access=mmap.ACCESS_READ)
		self._mm, self._w = mm, memoryview(mm).cast("I")
		if mm[0:4] != STATE_MAGIC:
			raise ValueError("magic")
		major, _minor = struct.unpack_from("<HH", mm, H_MAJOR)
		hlen, flen = self._w[H_HDRLEN // 4], self._w[H_FILELEN // 4]
		if major != PROTOCOL_MAJOR or hlen < HEADER_LEN or flen > st.st_size or flen < hlen:
			raise ValueError(f"version {major} / lengths {hlen} {flen}")
		if self._w[W_SLOT] != slot or self._w[W_WRITER_PID] != self.pid:
			raise ValueError("slot or pid differ from the name")
		if not self._w[W_FLAGS] & FLAG_ALIVE:
			raise ValueError("not alive")
		self._ino = st.st_ino
		self._flen = flen
		self.nonce = struct.unpack_from("<Q", mm, H_NONCE)[0]
		self.writer_pid = self._w[W_WRITER_PID]
		self.features = self._w[W_FEATURES]
		if self.minor < 1:
			self.features &= ~(FEATURE_PAGE_GENS | FEATURE_PAGE_VIEWS)
		self._read_table(hlen, flen)

	def _read_table(self, hlen, flen):
		n, tab = self._w[W_NSEC], self._w[W_SECTAB]
		if n > 1024 or tab < hlen or tab % 4 or tab + n * SECTION_ENTRY > flen:
			raise ValueError("section table")
		end = tab + n * SECTION_ENTRY
		secs = {}
		for i in range(n):
			base = tab + i * SECTION_ENTRY
			sid, index = struct.unpack_from("<HH", self._mm, base)
			if sid not in SECTIONS:
				continue                    # (an id this reader doesn't know: skipped before its buffers, §2.2)
			if sid == SEC_PAGE_GENS and not self.features & FEATURE_PAGE_GENS or \
					sid == SEC_PAGE_VIEWS and not self.features & FEATURE_PAGE_VIEWS:
				continue                    # (a section its features bit doesn't announce)
			cap, off0, off1 = struct.unpack_from("<III", self._mm, base + 12)
			single = sid in SINGLE_BUFFERED
			offs = (off0,) if single else (off0, off1)
			if any(o < end or o + cap > flen for o in offs) or cap == 0 or \
					not single and off0 < off1 + cap and off1 < off0 + cap:
				log.warning(f"section {sid}/{index}: buffers outside the file, ignored")
				continue
			secs[(sid, index)] = _Section(sid, index, base, cap, off0, 0 if single else off1)
		if (SEC_VALUES, 0) not in secs or (SEC_VIEW, 0) not in secs:
			raise ValueError("no VALUES or VIEW")
		self._sections = secs
		self._values = secs[(SEC_VALUES, 0)]
		self._ring = self._values.cap // VALUE_RECORD
		self._widgets = secs.get((SEC_WIDGETS, 0))
		self._pg = secs.get((SEC_PAGE_GENS, 0))
		self._pv = secs.get((SEC_PAGE_VIEWS, 0))
		if self._pv is not None and self._pv.cap < PV_DIR_HEADER + PV_PAGES * PV_DIR_ENTRY.size:
			log.warning(f"section {SEC_PAGE_VIEWS}: directory capacity {self._pv.cap} too small, ignored")
			self._pv = None
		self._table_end = end

	def _map_cmd(self, path):
		self.full = False
		try:
			cfd = _open_cmd(path)
		except PermissionError:
			log.info(f"{path}: not ours to write, display-only")
			return
		self._cfd = cfd
		st = os.fstat(cfd)
		if st.st_size < 4096:
			raise ValueError("cmd short")
		cmm = mmap.mmap(cfd, st.st_size)
		self._cmm, self._cw = cmm, memoryview(cmm).cast("I")
		if cmm[0:4] != CMD_MAGIC or struct.unpack_from("<H", cmm, 4)[0] != PROTOCOL_MAJOR:
			raise ValueError("cmd magic")
		if struct.unpack_from("<Q", cmm, C_NONCE)[0] != self.nonce:
			raise ValueError("cmd nonce differs (re-created meanwhile)")
		cap, rs, flen, nb, boff, loff, roff = struct.unpack_from("<II", cmm, 8) + struct.unpack_from("<IIIII", cmm, 32)
		if (cap & (cap - 1)) or cap == 0 or rs < RECORD.size or flen > st.st_size or nb == 0 or nb > 32 \
				or boff + nb * BLOCK_SIZE > flen or loff + nb * 256 > flen or roff + cap * rs > flen:
			raise ValueError("cmd geometry")
		self._ccap, self._crs, self._cnb, self._cboff, self._cloff, self._croff = cap, rs, nb, boff, loff, roff
		self.full = True

	def _unmap(self):
		for mv in (self._w, self._cw):
			if mv is not None:
				mv.release()
		for x in (self._mm, self._cmm):
			if x is not None:
				x.close()
		for fd in (self._fd, self._cfd):
			if fd is not None:
				os.close(fd)
		self._w = self._mm = self._fd = self._cw = self._cmm = self._cfd = None

	def close(self):
		"""Free the block, unmap, forget the instance"""
		if self.attached:
			self._free_block()
			self._pending.kinds.add("detach")
		self._unmap()
		pending = self._pending
		self._reset()
		self._pending = pending
		with self._qlock:
			self._queue.clear()

	def _detach(self, why):
		log.info(f"anton shm {self.path}: {why}")
		self.close()
		self._t_try = self.clock()

	def _check(self, now):
		"""Once a second: the file still ours (§1.5)"""
		self._t_check = now
		try:
			st = os.stat(self.path)
		except FileNotFoundError:
			return self._detach("gone")
		if st.st_ino != self._ino:
			return self._detach("re-created")
		if self._mm[0:4] != STATE_MAGIC or not self._w[W_FLAGS] & FLAG_ALIVE:
			return self._detach("cleaned up")

	# ---- polling ------------------------------------------------------------------------------------

	def poll(self, now=None):
		"""Read what moved; returns Changes (falsy when nothing did)"""
		now = self.clock() if now is None else now
		if not self.attached:
			if self.pid is not None and now - self._t_try >= CHECK_EVERY:
				self._attach(now)
		if self.attached:
			if now - self._t_check >= CHECK_EVERY:
				self._check(now)
		if self.attached:
			self._poll_attached(now)
		ch, self._pending = self._pending, Changes()
		return ch

	def _poll_attached(self, now):
		w = self._w
		wb = w[W_WRITER_BEAT]
		if wb != self._writer_beat:
			self._writer_beat, self._t_writer = wb, now
			if not self.responding:
				self.responding = True
				self._pending.kinds.add("responding")
		elif self.responding and now - self._t_writer >= WRITER_SILENT:
			self.responding = False
			self._pending.kinds.add("responding")
		if self._t_poll is not None and now - self._t_poll > PRESENT_GAP and self.shown and self._pv is not None \
				and self._watched():
			self._fill = now            # (not polled: the block was absent, the writer may have released our entries)
		self._t_poll = now
		if self.full:
			self._tend_block(now)
		g = w[W_GEN_ANY]
		self._rewound = False
		scanned = g != self._gen_any
		if scanned:
			self._gen_any = g
			self._scan()
		if scanned or self._recheck or self._follow_wait or self._lazy or self._burst or self._fill:
			# (an idle poll skips this: one read of gen_any, as protocol 1.0)
			if not scanned and self._pv is not None and self._wanted() - self._pv_scanned:
				new = self._wanted() - self._pv_scanned
				self._pv_scanned |= new
				self._read_entries(new)
			self._recheck = False
			self._follow(now)
			if self._pv is not None:
				self._after_scan(now)
			if self._rewound:
				self._read_values()
		if self._queue:
			self.flush()

	def _scan(self):
		w, ch = self._w, self._pending
		flags, status, present = w[W_FLAGS], w[W_STATUS], w[W_READERS_PRESENT]
		if (flags, status) != (self.flags, self.status):
			self.flags, self.status = flags, status
			ch.kinds.add("status")
		if present != self.readers_present:
			self.readers_present = present
			ch.kinds.add("readers")
		self._read_error()
		s = self._sections.get((SEC_PAGES, 0))
		if s is not None:
			data = self._take(s)
			if data is not None:
				self._parse(s, data, self._take_pages)
		if self._pg is not None:
			# (after PAGES: the writer publishes PAGE_GENS first, so a "current" seen here already
			# has its bump in the table read now, §11.2, §12.3)
			self._read_page_gens()
		idx = self._view_index()
		for sid, kind in ((SEC_VIEW, "view"), (SEC_DETAIL_VIEW, "detail")):
			s = self._sections.get((sid, idx)) or self._sections.get((sid, 0))
			if s is None:
				continue
			data = self._take(s)
			if data is not None:
				self._parse(s, data, lambda d, kind=kind: self._take_view(kind, d))
		if self._pv is not None:
			self._read_page_views()
		self._read_values()
		if self._widgets is not None:
			self._read_widgets()

	def _view_index(self):
		if self.features & FEATURE_VIEW_PER_READER and self.block is not None:
			return self.block
		return 0

	def _take(self, s):
		"""A double buffer's content (§2.3), or None (unchanged, or moved during the copy)"""
		w = self._w
		sg = w[s.gen_w]
		if sg == s.seen:
			return None
		a = w[s.active_w] & 1
		n = min(w[s.len_w + a], s.cap)
		data = self._mm[s.off[a]:s.off[a] + n]
		if self._after_copy is not None:
			self._after_copy(s.sid)
		if w[s.gen_w] != sg:
			return None
		s.seen = sg
		return data

	def _parse(self, s, data, take):
		try:
			take(data)
		except (ValueError, UnicodeDecodeError, struct.error) as e:
			if s.bad != s.seen:
				s.bad = s.seen
				log.warning(f"anton shm section {s.sid}/{s.index} gen {s.seen}: {e}")

	def _take_pages(self, data):
		old = self._watched()
		self.pages = json.loads(data) if data else None
		self._pending.kinds.add("pages")
		if self._watch_all and self._watched() != old:
			if self._watched() - old and self.has_page_views:
				self._fill = self.clock()
			self._write_block()

	def _take_view(self, kind, data):
		if len(data) < VIEW_PREFIX:
			if kind == "detail" and not data:
				self._vraw.pop("detail", None)
				if self.detail_meta is not None or self._detail is not None:
					self._detail, self.detail_meta = None, None
					self._pending.kinds.add("detail")
				return
			raise ValueError("short view")
		meta = ViewMeta(*struct.unpack_from("<IIII", data, 0))
		old = self.view_meta if kind == "view" else self.detail_meta
		if kind == "view":
			self.view_meta = meta
		else:
			self.detail_meta = meta
		ch = self._pending
		ch.kinds.add(kind)
		if old is None or old.layout_gen != meta.layout_gen or old.page != meta.page:
			ch.kinds.add("layout" if kind == "view" else "detail_layout")
		s = self._sections.get((SEC_VIEW if kind == "view" else SEC_DETAIL_VIEW, self._view_index()))
		self._vraw[kind] = (data, s.seen if s is not None else None)
		if not self.has_page_views:
			self._parse_view(kind)      # (1.0: at once; 1.1: the entries carry the same, VIEW is parsed when asked for)

	def _parse_view(self, kind):
		data, gen = self._vraw.pop(kind)
		meta = self.view_meta if kind == "view" else self.detail_meta
		try:
			view = json.loads(data[VIEW_PREFIX:]) if len(data) > VIEW_PREFIX else None
		except (ValueError, UnicodeDecodeError) as e:
			log.warning(f"anton shm {kind} gen {gen}: {e}")
			return
		if kind == "view":
			self._view = view
		else:
			self._detail = view
		if view:
			self._values_from_view(view)
		self._rewind(meta.values_at)

	# ---- 1.1: PAGE_GENS (§11) -----------------------------------------------------------------------

	def _read_page_gens(self):
		"""§11.3: copy the table when the section's gen moved; remember the gen loaded before the copy"""
		s, w = self._pg, self._w
		g = w[s.gen_w]
		if g == s.seen and self.page_gens is not None:
			return
		raw = self._mm[s.off[0]:s.off[0] + min(s.cap, PAGE_GENS_HEADER + 4 * 256)]
		if self._after_copy is not None:
			self._after_copy(SEC_PAGE_GENS)
		s.seen = g
		if len(raw) < PAGE_GENS_HEADER:
			return
		n, pages_gen, all_gen, _r = struct.unpack_from("<IIII", raw, 0)
		n = max(0, min(n, (len(raw) - PAGE_GENS_HEADER) // 4))
		gens = struct.unpack_from(f"<{n}I", raw, PAGE_GENS_HEADER)
		old = self.page_gens
		new = PageGens(pages_gen, all_gen, gens)
		if new == old:
			return
		self.page_gens = new
		ch = self._pending
		ch.kinds.add("page_gens")
		if old is None:
			ch.page_gens.update(range(1, n))
			return
		for p in range(1, n):
			if p >= len(old.gens) or old.gens[p] != gens[p]:
				ch.page_gens.add(p)
		if pages_gen != old.pages_gen:
			ch.kinds.add("page_list")
		if all_gen != old.all_gen:
			ch.kinds.add("all_pages")
			self._burst = (all_gen, self.clock())

	# ---- 1.1: PAGE_VIEWS (§13) ----------------------------------------------------------------------

	def _wanted(self):
		"""The pages whose entries this reader takes: the watched ones, its block's page, the
		source's current page (and the one it waits to follow), the open detail page"""
		want = set(self._watched())
		if self.page:
			want.add(self.page)
		cur = (self.pages or {}).get("current")
		for p in (cur, self.followed, self._follow_wait[0] if self._follow_wait else None,
				  self.detail_meta.page if self.detail_meta is not None else None, self._open_detail()):
			if isinstance(p, int) and 0 < p < PV_PAGES:
				want.add(p)
		return frozenset(want)

	def _open_detail(self):
		"""The detail page open over the shown page, as its parsed entry says (else None)"""
		shown = self.page or self.followed
		v = self._pv_view.get(shown) if shown else None
		ov = v.get("overlay") if isinstance(v, dict) else None
		p = ov.get("page") if isinstance(ov, dict) else None
		return p if isinstance(p, int) else None

	def _read_page_views(self):
		s = self._pv
		data = self._take(s)
		if data is not None:
			try:
				self._take_pv_directory(data)
			except (ValueError, struct.error) as e:
				log.warning(f"anton shm section {SEC_PAGE_VIEWS} gen {s.seen}: {e}")
				self._pv_dir = {}
			self._pv_dir_gen = s.seen       # (the gen of the content whose offsets are held: d.seen)
		if self._pv_states is not None:
			bd = self._w[self._pv_states // 4]
			if bd != self.burst_done:
				self.burst_done = bd
		self._pv_scanned = self._wanted()
		self._read_entries(self._pv_scanned)

	def _take_pv_directory(self, data):
		if len(data) < PV_DIR_HEADER:
			raise ValueError("short directory")
		n, states, pool, size = struct.unpack_from("<IIII", data, 0)
		if states < self._table_end or states % 4 or states + PV_STATES * PV_STATE > self._flen:
			raise ValueError("entry states outside the file")
		if pool < self._table_end or pool + size > self._flen:
			raise ValueError("pool outside the file")
		n = min(n, PV_PAGES, (len(data) - PV_DIR_HEADER) // PV_DIR_ENTRY.size)
		d = {}
		for p in range(1, n):
			page, cap, o0, o1 = PV_DIR_ENTRY.unpack_from(data, PV_DIR_HEADER + p * PV_DIR_ENTRY.size)
			if page != p or cap == 0:
				continue
			if any(o < pool or o + cap > pool + size for o in (o0, o1)) or (o0 < o1 + cap and o1 < o0 + cap):
				continue                    # (buffers leaving the pool or overlapping each other: ignored)
			d[p] = (cap, o0, o1)
		self._pv_states = states
		for p in list(self._pv_seen):
			if d.get(p) != self._pv_dir.get(p):
				del self._pv_seen[p]        # (moved or released: its next content is new)
		self._pv_dir = d

	def _read_entries(self, pages):
		"""§13.3 for each page of pages that has buffers: copy new content, keep it raw"""
		if self._pv_dir_gen is None or self._pv_states is None:
			return
		w, mm, s = self._w, self._mm, self._pv
		ch = self._pending
		base = self._pv_states // 4
		for p in sorted(pages):
			e = self._pv_dir.get(p)
			if e is None:
				continue
			cap, o0, o1 = e
			sw = base + p * (PV_STATE // 4)
			g = w[sw + 1]
			if g == self._pv_seen.get(p):
				continue
			if w[sw] != p:
				continue                    # (reset or released: a newer directory comes)
			a = w[sw + 2] & 1
			n = min(w[sw + 3 + a], cap)
			off = o1 if a else o0
			data = mm[off:off + n]
			if self._after_copy is not None:
				self._after_copy(("page", p))
			if w[sw + 1] != g or w[s.gen_w] != self._pv_dir_gen:
				continue                    # republished, or not the directory whose offsets were used
			self._pv_seen[p] = g
			if n == 0:
				continue                    # no content yet: keep the last
			if n < VIEW_PREFIX:
				log.warning(f"anton shm page {p} gen {g}: short content")
				continue
			meta = PageMeta(*struct.unpack_from("<IIII", data, 0))
			if meta.page != p:
				log.warning(f"anton shm page {p} gen {g}: content of page {meta.page}")
				continue
			old = self._pv_meta.get(p)
			self._pv_meta[p] = meta
			self._pv_raw[p] = (data, g)
			ch.page_views.add(p)
			ch.kinds.add("page_views")
			if old is None or old.layout_gen != meta.layout_gen:
				ch.page_layouts.add(p)
				ch.kinds.add("page_layout")

	def _parse_page(self, p):
		"""An entry's content: the view, its values, then the VALUES rewind to its values_at (§13.3 5)"""
		data, g = self._pv_raw.pop(p)
		meta = self._pv_meta[p]
		try:
			view = json.loads(data[VIEW_PREFIX:]) if len(data) > VIEW_PREFIX else None
		except (ValueError, UnicodeDecodeError) as e:
			if self._pv_bad.get(p) != g:
				self._pv_bad[p] = g
				log.warning(f"anton shm page {p} gen {g}: {e}")
			return
		self._pv_view[p] = view
		if view:
			self._values_from_view(view)
		self._rewind(meta.values_at)

	def _after_scan(self, now):
		"""Each poll with PAGE_VIEWS: the page followed (§12.3), the shown pages parsed at once and
		up to PARSE_PER_POLL hidden ones (§13.6), bursts and fills (§13.5)"""
		focus = [p for p in (self.page or self.followed, (self.pages or {}).get("current")) if p]
		for p in focus:
			if p in self._pv_raw:
				self._parse_page(p)
		d = self._open_detail()
		if d in self._pv_raw:
			self._parse_page(d)
		if d is not None and d not in self._pv_scanned:
			self._pv_scanned |= {d}
			self._read_entries([d])     # (the overlay just seen: its entry may be there already)
			if d in self._pv_raw:
				self._parse_page(d)
		watched = self._wanted()
		budget = PARSE_PER_POLL
		self._lazy = False
		for p in sorted(self._pv_raw):
			if p in watched:
				if budget <= 0:
					self._lazy = True
					break
				self._parse_page(p)
				budget -= 1
		self._settle(now)

	def _follow(self, now):
		"""§12.3: follow the source's current page by VIEW's prefix page while VIEW follows it for
		this reader; else by PAGES' current, showing the page shown until the new page's entry is
		fresh by its stamp, or FOLLOW_MAX (1.0: at once)"""
		vm = self.view_meta
		cur = (self.pages or {}).get("current")
		new = self.followed
		if vm is not None and (vm.block == NONE_BLOCK or self.block is not None and vm.block == self.block and
							   self.page == 0):
			new, self._follow_wait = vm.page, None
		elif isinstance(cur, int):
			if self.followed is None or cur == self.followed or self.page_fresh(cur) or not self.has_page_views:
				new, self._follow_wait = cur, None
			else:
				if self._follow_wait is None or self._follow_wait[0] != cur:
					self._follow_wait = (cur, now)
				if now - self._follow_wait[1] >= FOLLOW_MAX:
					new, self._follow_wait = cur, None
		if new != self.followed:
			self.followed = new
			self._pending.kinds.add("follow")

	def _settle(self, now):
		ch = self._pending
		if self._burst is not None:
			a, since = self._burst
			if self.burst_done is not None and (self.burst_done - a) & M < 0x80000000 or now - since >= SETTLE_MAX:
				self._burst = None
				if self._fill is None:
					ch.kinds.add("settled")
		if self._fill is not None:
			listed = {p.get("id") for p in (self.pages or {}).get("pages") or ()}
			want = [p for p in self._watched() if p in listed]
			if self.pages is not None and all(self.page_fresh(p) for p in want) or now - self._fill >= SETTLE_MAX:
				self._fill = None
				if self._burst is None:
					ch.kinds.add("settled")

	def _values_from_view(self, view):
		ch = self._pending
		for c in view.get("controls") or ():
			cid = c.get("id")
			if not isinstance(cid, int):
				continue
			for v in c.get("values") or ():
				vid = v.get("id", "value")
				try:
					disp = float(v.get("value", 0))
				except (TypeError, ValueError):
					continue
				midi = v.get("midiValue")
				val = Value(disp, midi if isinstance(midi, int) else -1, str(v.get("text", "")),
							self.values.get((cid, vid), Value(0, -1, "", 0)).origin)
				if self.values.get((cid, vid)) != val:
					self.values[(cid, vid)] = val
					ch.values.add((cid, vid))
		if ch.values:
			ch.kinds.add("values")

	def _rewind(self, values_at):
		"""§4.3: a snapshot older than the records applied: re-apply values_at .. gen-1 on top"""
		if 0 < (self._r - values_at) & M < 0x80000000:
			self._r = values_at
			self._rewound = True

	# ---- VALUES (§4) ----------------------------------------------------------------------------

	def _w_values_gen(self):
		return self._w[self._values.gen_w]

	def _read_values(self):
		s, w, mm, ring = self._values, self._w, self._mm, self._ring
		base = s.off[0]
		resumed = False
		ch = self._pending
		while True:
			g = w[s.gen_w]
			r = self._r
			if r == g:
				break
			if (g - r) & M >= ring:
				lapped = True
			else:
				off = base + (r % ring) * VALUE_RECORD
				rec = mm[off:off + VALUE_RECORD]
				if self._after_copy is not None:
					self._after_copy(SEC_VALUES)
				seq = int.from_bytes(rec[0:4], "little")
				lapped = seq != (r + 1) & M or (w[s.gen_w] - r) & M >= ring
			if lapped:
				if resumed:
					# (a resume into slots never written, or lapped again at once: give up on the
					# older records; the next snapshot brings their values back)
					self._r = w[s.gen_w]
					break
				self._r = (w[s.gen_w] - ring * 3 // 4) & M
				resumed = True
				continue
			_seq, cid, midi, origin, disp, vid, text = VALUE_FMT.unpack(rec[:VALUE_FMT.size])
			key = (cid, _cstr(vid))
			val = Value(disp, midi, _cstr(text), origin)
			if self.values.get(key) != val:
				self.values[key] = val
				ch.values.add(key)
			self._r = (r + 1) & M
			resumed = False
		if ch.values:
			ch.kinds.add("values")

	# ---- WIDGETS (§3.4) -------------------------------------------------------------------------

	def _read_widgets(self):
		s = self._widgets
		w, mm = self._w, self._mm
		data = self._take(s)
		if data is not None:
			self._parse(s, data, self._take_directory)
		dir_gen = self._dir_seen       # (the gen of the directory whose offsets are held, not s.seen:
		if dir_gen is None or not self.directory:  # a failed parse moves s.seen but keeps the older offsets)
			return
		ch = self._pending
		for control, (k, cap, off0, off1) in self.directory.items():
			if self.frame_filter is not None and control not in self.frame_filter:
				continue
			sw = (self._states_off + k * ENTRY_STATE) // 4
			eg = w[sw + 1]
			key = (k, control)
			if self._entry_seen.get(key) == eg:
				continue
			if w[sw] & M != control & M:
				continue                    # (reassigned: a newer directory comes)
			a = w[sw + 2] & 1
			n = min(w[sw + 3 + a], cap)
			if n == 0:
				self._entry_seen[key] = eg
				continue                    # no frame yet: keep the last
			off = off1 if a else off0
			frame = mm[off:off + n]
			fg = w[sw + 5]
			if self._after_copy is not None:
				self._after_copy(SEC_WIDGETS)
			if w[sw + 1] != eg or w[s.gen_w] != dir_gen:
				continue                    # moved during the copy: the next poll
			self._entry_seen[key] = eg
			self.frames[control] = Frame(frame, fg)
			ch.frames.add(control)
		if ch.frames:
			ch.kinds.add("frames")

	def _take_directory(self, data):
		if len(data) < DIR_HEADER:
			raise ValueError("short directory")
		n, states = struct.unpack_from("<II", data, 0)
		n = min(n, (len(data) - DIR_HEADER) // DIR_ENTRY.size, 64)
		if states < self._table_end or states % 4 or states + 64 * ENTRY_STATE > self._flen:
			raise ValueError("entry states outside the file")
		d = {}
		for k in range(n):
			control, cap, off0, off1 = DIR_ENTRY.unpack_from(data, DIR_HEADER + k * DIR_ENTRY.size)
			if control == 0 or cap == 0:
				continue
			if any(o < self._table_end or o + cap > self._flen for o in (off0, off1)):
				continue
			d[control] = (k, cap, off0, off1)
		self._states_off = states
		self._dir_seen = self._widgets.seen
		if d != self.directory:
			# (an entry reassigned or moved: its frames are new; unchanged ones keep their gen)
			self._entry_seen = {key: g for key, g in self._entry_seen.items()
								if key[1] in d and d[key[1]] == self.directory.get(key[1])}
		self.directory = d

	# ---- the error fields (§2.1, a seqlock) -------------------------------------------------------

	def _read_error(self):
		w = self._w
		g = w[W_ERROR_GEN]
		if g == self.error_gen or g & 1:
			return
		raw = self._mm[H_ERROR:H_ERROR + 76]
		if w[W_ERROR_GEN] != g:
			return
		self.error_gen = g
		code, cmd, pid = struct.unpack_from("<iII", raw, 0)
		err = Error(code, cmd, pid, _cstr(raw[12:76])) if code else None
		if err != self.error:
			self.error = err
			self._pending.kinds.add("error")

	# ---- the reader block (§5) ------------------------------------------------------------------

	def _bw(self, i, field):
		return (self._cboff + i * BLOCK_SIZE) // 4 + field

	def _lock(self):
		"""flock(LOCK_EX | LOCK_NB), retried for up to 2 ms; False when still busy (§6.2)"""
		end = time.monotonic() + LOCK_RETRY
		while True:
			try:
				fcntl.flock(self._cfd, fcntl.LOCK_EX | fcntl.LOCK_NB)
				return True
			except BlockingIOError:
				if time.monotonic() >= end:
					return False
				time.sleep(LOCK_SLEEP)
			except OSError as e:
				if e.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
					if time.monotonic() >= end:
						return False
					time.sleep(LOCK_SLEEP)
				else:
					raise

	def _unlock(self):
		fcntl.flock(self._cfd, fcntl.LOCK_UN)

	def _observe_blocks(self, now):
		cw = self._cw
		for i in range(self._cnb):
			beat = cw[self._bw(i, B_BEAT)]
			owner = cw[self._bw(i, B_OWNER)]
			o = self._block_obs.get(i)
			if o is None or o[0] != (owner, beat):
				self._block_obs[i] = ((owner, beat), now)

	def _claim(self, now):
		"""Take a reader block (§5.3): free, a dead owner's, or a live one silent for 5 s"""
		self._t_claim = now
		self._observe_blocks(now)
		with self._qlock:
			if not self._lock():
				return False
			try:
				cw = self._cw
				pick = None
				for i in range(self._cnb):
					owner = cw[self._bw(i, B_OWNER)]
					if owner == 0 or not pid_alive(owner):
						pick = i
						break
				if pick is None:
					for i in range(self._cnb):
						o = self._block_obs.get(i)
						if o is not None and now - o[1] > STALE_BLOCK:
							pick = i
							break
				if pick is None:
					return False
				b = self._bw(pick, 0)
				cw[b + B_OWNER] = 0
				for f in range(1, BLOCK_SIZE // 4):
					cw[b + f] = 0
				cw[b + B_MAJOR], cw[b + B_MINOR] = PROTOCOL_MAJOR, min(self.minor, PROTOCOL_MINOR)
				cw[b + B_CAPS] = self.caps
				self.block = pick
				self._wgen = 0
				self._block_sent = None
				self._write_block_locked()
				cw[b + B_OWNER] = self.mypid
			finally:
				self._unlock()
		self._pending.kinds.add("block")
		self._recheck = True
		return True

	def _free_block(self):
		if self.block is None or self._cw is None:
			return
		with self._qlock:
			if self._lock():
				try:
					b = self._bw(self.block, 0)
					if self._cw[b + B_OWNER] == self.mypid:
						for f in range(1, BLOCK_SIZE // 4):
							self._cw[b + f] = 0
						self._cw[b + B_OWNER] = 0
				finally:
					self._unlock()
		self.block = None

	def _tend_block(self, now):
		if self.block is not None and self._cw[self._bw(self.block, B_OWNER)] != self.mypid:
			log.info(f"anton shm {self.path}: reader block {self.block} taken over")
			self.block = None
			self._pending.kinds.add("block")
			self._recheck = True
		if self.block is None:
			if now - self._t_claim >= CHECK_EVERY:
				self._claim(now)
			return
		if self.shown and now - self._t_beat >= BEAT_EVERY:
			self._t_beat = now
			self._beat = (self._beat + 1) & M
			self._cw[self._bw(self.block, B_BEAT)] = self._beat

	def _write_block(self):
		if self.block is None or self._cw is None:
			return
		self._write_block_locked()

	def _write_block_locked(self):
		lst = self.widget_list if self.widgets_mode == WIDGETS_LIST else ()
		mask = self.watch_mask()
		want = (self.page, self.widgets_mode, lst, self.widget_rate, self.caps, mask)
		if want == self._block_sent:
			return
		cw, b = self._cw, self._bw(self.block, 0)
		cw[b + B_PAGE] = self.page & M
		cw[b + B_RATE] = self.widget_rate & M
		cw[b + B_CAPS] = self.caps
		if self.features & FEATURE_PAGE_VIEWS:
			cw[b + B_WATCH] = mask      # (1.1, §12.1: one aligned store; never for a 1.0 writer)
		if self._block_sent is None or want[1:3] != self._block_sent[1:3]:
			# widgets_gen is a seqlock: odd while the set changes (§5.2)
			g = cw[b + B_WGEN]
			g = (g + 1) & M if not g & 1 else g
			cw[b + B_WGEN] = g
			lw = (self._cloff + self.block * 256) // 4
			for k, c in enumerate(lst):
				cw[lw + k] = c & M
			cw[b + B_WN] = len(lst)
			cw[b + B_WMODE] = self.widgets_mode
			cw[b + B_WGEN] = (g + 1) & M
		self._block_sent = want

	# ---- commands (§6) --------------------------------------------------------------------------

	def _send(self, cmd, control=0, arg=0, value=0.0, y=0.0, value_id="", flags=0):
		vid = value_id.encode("utf-8") if isinstance(value_id, str) else bytes(value_id)
		if len(vid) > 32:
			raise ValueError(f"value id longer than 32 bytes: {value_id!r}")
		if not self.full:
			return False
		rec = [cmd, flags, int(control), int(arg), float(value), float(y), vid]
		with self._qlock:
			self._enqueue(rec)
		self.flush()
		return True

	def _enqueue(self, rec):
		cmd = rec[0]
		if cmd in (CMD_TURN_POT, CMD_POT_CONTROL):
			pot = cmd in _POT_CMDS
			for q in reversed(self._queue):
				if (q[0] in _POT_CMDS) == pot and q[2] == rec[2]:
					# (the latest command for the same pot or control: merge only into a turn
					# with the same flags, never across a touch or switch in between)
					if q[0] == cmd and q[1] == rec[1] and q[6] == rec[6]:
						q[3] += rec[3]
						return
					break
		self._queue.append(rec)

	def flush(self):
		"""Write the queued commands into the ring (called by poll() and each command); what
		doesn't fit (the lock busy for 2 ms, the ring full) stays queued for the next call"""
		if not self.full or self._cw is None:
			return
		with self._qlock:
			q = self._queue
			if not q or not self._lock():
				return
			try:
				cw = self._cw
				w, r = cw[C_WRITE_INDEX], cw[C_READ_INDEX]
				while q and (w - r) & M < self._ccap:
					cmd, flags, control, arg, value, y, vid = q[0]
					RECORD.pack_into(self._cmm, self._croff + (w % self._ccap) * self._crs,
									 cmd, flags, control, arg, self.mypid, value, y, vid)
					w = (w + 1) & M
					cw[C_WRITE_INDEX] = w
					q.popleft()
					self.sent += 1
			finally:
				self._unlock()

	@property
	def queued(self):
		return len(self._queue)

	def set_value(self, control, value, value_id=""):
		return self._send(CMD_SET_VALUE, control, value=value, value_id=value_id)

	def step_value(self, control, steps, value_id=""):
		return self._send(CMD_STEP_VALUE, control, arg=steps, value_id=value_id)

	def reset_value(self, control, value_id=""):
		return self._send(CMD_RESET_VALUE, control, value_id=value_id)

	def turn_pot(self, pot, delta, flags=0):
		return self._send(CMD_TURN_POT, pot, arg=delta, flags=flags)

	def touch_pot(self, pot, on):
		return self._send(CMD_TOUCH_POT, pot, arg=1 if on else 0)

	def switch_pot(self, pot, down):
		return self._send(CMD_SWITCH_POT, pot, arg=1 if down else 0)

	def set_active_value(self, control, value_id):
		return self._send(CMD_SET_ACTIVE_VALUE, control, value_id=value_id)

	def step_active_value(self, control, direction):
		return self._send(CMD_STEP_ACTIVE_VALUE, control, arg=direction)

	def touch_control(self, control, event, x, y, touch_id=0):
		"""anton_touch_control: event ANTON_TOUCH_*, x, y in the control's logical coordinates,
		touch_id (the finger) as arg2 (§6.1)"""
		return self._send(CMD_TOUCH_CONTROL, control, arg=event, value=x, y=y, value_id=_args(touch_id))

	def pot_control(self, control, pot, event, delta=0):
		"""anton_pot_control: delta as arg, the pot (1-12) as arg2, the event (ANTON_POT_TOUCH_DOWN,
		_CHANGE, _TOUCH_UP, _TURN, _TURN_FINE) as arg3 (§6.1); turns of the same pot and event merge
		in the local queue"""
		return self._send(CMD_POT_CONTROL, control, arg=delta, value_id=_args(pot, event))

	def switch_control(self, control, down, pot=0):
		return self._send(CMD_SWITCH_CONTROL, control, arg=1 if down else 0, flags=pot)

	def detail_close(self):
		return self._send(CMD_DETAIL_CLOSE)

	def request_paint(self, control=0):
		return self._send(CMD_REQUEST_PAINT, control)


# ---- one attachment per process (§5.3) -----------------------------------------------------------

_shared = {}
_shared_lock = threading.Lock()


class Viewer:
	"""One widget instance's handle on the process' shared attachment (acquire()). Its show/hide
	feed the attachment's block: the most recently shown viewer's page; its widgets the union of
	the shown viewers on that page (WIDGETS_PAGE wins over lists); 1.1: its watched pages the union
	of the shown viewers' (watch, watch_all). poll() returns this viewer's changes since its last
	poll (each viewer sees every change). Command calls pass through."""

	def __init__(self, shm, key):
		self.shm, self._key = shm, key
		self.shown, self.page, self.widgets, self.widget_rate = False, 0, WIDGETS_PAGE, 0
		self.watch_pages, self.watch_all_pages = frozenset(), False
		self._t = 0
		self._changes = Changes()

	def watch(self, pages):
		self.watch_pages, self.watch_all_pages = frozenset(pages), False
		_combine(self.shm)

	def watch_all(self, on=True):
		self.watch_all_pages = bool(on)
		_combine(self.shm)

	def show(self, page=0, widgets=WIDGETS_PAGE, widget_rate=0):
		self.shown, self.page, self.widgets, self.widget_rate = True, page, widgets, widget_rate
		Viewer._order = getattr(Viewer, "_order", 0) + 1
		self._t = Viewer._order
		_combine(self.shm)

	def hide(self):
		self.shown = False
		_combine(self.shm)

	def poll(self, now=None):
		ch = self.shm.poll(now)
		if ch:
			for v in self.shm._viewers:
				v._changes.merge(ch)
		out, self._changes = self._changes, Changes()
		return out

	def release(self):
		with _shared_lock:
			self.shm._viewers.remove(self)
			if not self.shm._viewers:
				_shared.pop(self._key, None)
				self.shm.close()
			else:
				_combine(self.shm)

	def __getattr__(self, name):
		return getattr(self.shm, name)


def _combine(shm):
	shown = [v for v in shm._viewers if v.shown]
	if any(v.watch_all_pages for v in shown):
		shm.watch_all()
	else:
		shm.watch(frozenset().union(*(v.watch_pages for v in shown)))
	if not shown:
		shm.hide()
		return
	top = max(shown, key=lambda v: v._t)
	same = [v for v in shown if v.page == top.page]
	if any(isinstance(v.widgets, int) and v.widgets == WIDGETS_PAGE for v in same):
		widgets = WIDGETS_PAGE
	else:
		ids = []
		for v in same:
			if not isinstance(v.widgets, int):
				ids += [c for c in v.widgets if c not in ids]
		widgets = ids[:WIDGET_LIST_MAX] if ids else WIDGETS_NONE
	shm.show(top.page, widgets, max(v.widget_rate for v in same))


def acquire(pid, slot=None, **kw):
	"""A Viewer on the process-wide attachment for (pid, slot) (refcounted; release() it); one per
	shm_dir too (tests and demos use their own directories)"""
	key = (pid, slot, kw.get("shm_dir", SHM_DIR))
	with _shared_lock:
		shm = _shared.get(key)
		if shm is None:
			shm = AntonShm(pid, slot, **kw)
			shm._viewers = []
			_shared[key] = shm
		v = Viewer(shm, key)
		shm._viewers.append(v)
		return v
