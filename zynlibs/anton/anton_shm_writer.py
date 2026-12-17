#!/usr/bin/python3
# -*- coding: utf-8 -*-
# ******************************************************************************
# ZYNTHIAN PROJECT: a fake anton.lv2 writer of the shared memory protocol
#
# docs/lv2-shm-protocol.md (protocol 1.1), the plugin's side in pure Python,
# following the spec's C writer sketch (§1.3 creation, §2.3 double buffers,
# §3.4 the WIDGETS directory, §4.2 the value ring, §5.3 the reader blocks,
# §6.2 the command consumer, §7 the publisher's pass). A test fixture: the
# reader (anton_shm.py) is tested against it, in CI without JACK; and the real
# writer (P1) should pass the same reader tests (tests/shm_reader_test.py).
#
#   w = ShmWriter(pid=os.getpid(), slot=0)      # sizes as the v1 writer's (§2.2)
#   w.create()                                   # .cmd, then the state file: .tmp, nonce, magic, rename
#   w.publish_pages({...})                       # PAGES
#   w.push_values([(control, "value", 64.0, 64, "64"), ...])
#   w.publish_view(page_view_json, page=1, block=0, layout=True)
#   w.set_widgets([(control, w, h), ...]); w.publish_frame(control, ed_bytes)
#   w.beat(); w.set_status(...); w.set_error(...)
#   blocks = w.readers()                         # the reader blocks, with presence
#   cmds = w.consume()                           # the command ring
#   w.cleanup()                                  # ALIVE off, magic 0, unlink
#
# Protocol 1.1 as options, a features bit each (a real 1.1 writer sets both):
#
#   w = ShmWriter(page_gens=True, page_views=True)
#   w.bump_pages({2, 3}); w.bump_pages(all_pages=True, pages_list=True)   # PAGE_GENS (§11.2)
#   w.serve({1, 2}, now)                         # the served set (entries kept 10 s after, §12.2)
#   w.publish_page(2, view, values_at, stamp, layout=True)    # a PAGE_VIEWS entry (§13.4: size
#                                                # classes, moves, re-layouts, the 20 ms rules)
#   w.set_burst_done(w.all_gen())                # state 0 (§13.5)
#
# The view worker's scheduling (§14) is anton_shm_fake.Publisher's.
#
# The 20 ms rule (§2.3): publish_* return False (nothing written) when the
# section's last publish was less than min_gap ago; tests that stress the
# reader pass min_gap=0. A Python writer has no release stores: fine on x86
# (TSO) and in practice on aarch64 (the reader's gen re-check is the guard).
# ******************************************************************************

import fcntl
import json
import logging
import mmap
import os
import struct
import threading
import time
from collections import namedtuple

try:        # as zynlibs.anton.anton_shm_writer, or with zynlibs/anton on sys.path
	from . import anton_shm as S
except ImportError:
	import anton_shm as S

PAGE = 4096
KB = 1024
POOL = 2 * (64 * 65536 + 1024 * 600 * 4)        # 13,303,808 (§3.4)
CMD_CAP, CMD_RS, CMD_BLOCKS = 256, 64, 4
CMD_BLOCKS_OFF, CMD_LISTS_OFF, CMD_RECORDS_OFF = 64, 320, 2048
CMD_LEN = 20480

PV_LARGE, PV_SMALL, PV_NLARGE, PV_NSMALL = 256 * KB, 64 * KB, 12, 20    # §13.4: 8,912,896 bytes
RELEASE_S = 10.0                # §12.2: an entry kept this long after its page left the served set

log = logging.getLogger("anton_shm_writer")

Command = namedtuple("Command", "index cmd flags control arg producer value y value_id arg2 arg3")
NO_VALUE_ID = (S.CMD_TOUCH_CONTROL, S.CMD_POT_CONTROL)     # (bytes 32-39: i32 arg2, arg3, §6.1)
ReaderBlock = namedtuple("ReaderBlock", "index owner_pid beat page widgets_mode widgets caps widget_rate "
										"reader_major reader_minor present watch", defaults=(0,))


class _Slot:
	"""A PAGE_VIEWS pool slot (§13.4): two buffers of a size class at fixed offsets"""
	__slots__ = ("cls", "cap", "off", "page", "used", "freed_at")

	def __init__(self, cls, cap, off):
		self.cls, self.cap, self.off = cls, cap, (off, off + cap)
		self.page = None            # the page id it belongs to
		self.used = False           # ever assigned (a region never assigned is free at once)
		self.freed_at = -1e9        # the directory publish that took it from its page


def _round(n):
	return (n + PAGE - 1) // PAGE * PAGE


class _Sec:
	def __init__(self, sid, index, entry, cap, off0, off1):
		self.sid, self.index, self.entry, self.cap, self.off = sid, index, entry, cap, (off0, off1)
		self.active = 0
		self.last = -1e9


class ShmWriter:
	"""One instance's two files, written as the plugin writes them. sizes: {"pages", "view",
	"detail", "values" (records), "dir", "pool"} overrides (defaults: the v1 writer's);
	view_per_reader: the VIEW_PER_READER table (a VIEW and DETAIL_VIEW per block). 1.1: page_gens
	(features bit 2, PAGE_GENS), page_views (bit 3, PAGE_VIEWS; sizes "pv_large", "pv_small",
	"pv_nlarge", "pv_nsmall" override the pool's classes)."""

	def __init__(self, pid=None, slot=0, shm_dir=S.SHM_DIR, min_gap=0.020, clock=time.monotonic,
				 view_per_reader=False, sizes=None, nonce=None, page_gens=False, page_views=False):
		self.pid = os.getpid() if pid is None else pid
		self.slot, self.shm_dir, self.min_gap, self.clock = slot, shm_dir, min_gap, clock
		self.view_per_reader = view_per_reader
		sz = {"pages": 64 * KB, "view": 256 * KB, "detail": 256 * KB, "values": 512, "dir": 4 * KB, "pool": POOL,
			  "pv_large": PV_LARGE, "pv_small": PV_SMALL, "pv_nlarge": PV_NLARGE, "pv_nsmall": PV_NSMALL}
		sz.update(sizes or {})
		self.sizes = sz
		self.page_gens, self.page_views = page_gens, page_views
		self._gen_lock = threading.Lock()   # (gen_any is the one word two threads increment: fetch_add, §2.3)
		self.pv_layout_gen = {}             # page id -> its layout_gen (§13.2: per page id, never moved by a move)
		self.pv_last = {}                   # page id -> last content publish
		self.pv_unserved = {}               # page id -> since when it is out of the served set
		self.pv_dir_t = -1e9                # the last directory publish
		self.relayouts = 0
		self.moves = 0
		self.nonce = int.from_bytes(os.urandom(8), "little") if nonce is None else nonce
		self.path = os.path.join(shm_dir, f"anton_{self.pid}_{slot}")
		self.cmd_path = self.path + ".cmd"
		self.layout_gen = {}
		self.entries = []               # [(control, cap, off0, off1)] by entry index
		self._seen_beats = {}

	# ---- creation (§1.3) ------------------------------------------------------------------------

	def _new(self, path, length, mode):
		tmp = path + ".tmp"
		for attempt in (0, 1):
			try:
				fd = os.open(tmp, os.O_RDWR | os.O_CREAT | os.O_EXCL, mode)
				break
			except FileExistsError:
				if attempt:
					raise
				os.unlink(tmp)
		os.fchmod(fd, mode)
		os.ftruncate(fd, length)
		return fd, tmp

	def create(self):
		""".cmd first, then the state file (each: .tmp, sized, filled, magic last, renamed)"""
		cfd, ctmp = self._new(self.cmd_path, CMD_LEN, 0o600)
		cmm = mmap.mmap(cfd, CMD_LEN)
		struct.pack_into("<HHII", cmm, 4, 1, 0, CMD_CAP, CMD_RS)
		struct.pack_into("<Q", cmm, 24, self.nonce)
		struct.pack_into("<IIIII", cmm, 32, CMD_LEN, CMD_BLOCKS, CMD_BLOCKS_OFF, CMD_LISTS_OFF, CMD_RECORDS_OFF)
		cmm[0:4] = S.CMD_MAGIC
		os.rename(ctmp, self.cmd_path)
		self.cfd, self.cmm, self.cw = cfd, cmm, memoryview(cmm).cast("I")

		sz = self.sizes
		layout = [(S.SEC_PAGES, 0, sz["pages"], 2)]
		for i in (range(CMD_BLOCKS) if self.view_per_reader else (0,)):
			layout += [(S.SEC_VIEW, i, sz["view"], 2), (S.SEC_DETAIL_VIEW, i, sz["detail"], 2)]
		layout += [(S.SEC_VALUES, 0, sz["values"] * S.VALUE_RECORD, 1), (S.SEC_WIDGETS, 0, sz["dir"], 2)]
		if self.page_gens:
			layout.append((S.SEC_PAGE_GENS, 0, PAGE, 1))
		if self.page_views:
			layout.append((S.SEC_PAGE_VIEWS, 0, PAGE, 2))
		tab = 256
		off = PAGE
		secs = []
		for sid, index, cap, nbuf in layout:
			offs = [off + k * cap for k in range(nbuf)] + [0]
			off += nbuf * cap
			secs.append((sid, index, cap, offs[0], offs[1]))
		self.states_off = off
		off += 64 * S.ENTRY_STATE
		self.pv_states_off = off
		off += S.PV_STATES * S.PV_STATE
		self.pool_off = _round(off)
		self.pv_pool_off = _round(self.pool_off + sz["pool"])
		self.pv_pool_size = 2 * (sz["pv_nlarge"] * sz["pv_large"] + sz["pv_nsmall"] * sz["pv_small"]) \
			if self.page_views else 0
		length = _round(self.pv_pool_off + self.pv_pool_size)
		fd, tmp = self._new(self.path, length, 0o644)
		mm = mmap.mmap(fd, length)
		w = memoryview(mm).cast("I")
		minor = 1 if self.page_gens or self.page_views else 0
		struct.pack_into("<HHII", mm, 4, 1, minor, 256, length)
		w[5], w[6], w[7] = self.slot, self.pid, S.FLAG_ALIVE
		struct.pack_into("<Q", mm, 32, self.nonce)
		w[11] = (S.FEATURE_VIEW_PER_READER if self.view_per_reader else 0) | \
			(S.FEATURE_PAGE_GENS if self.page_gens else 0) | (S.FEATURE_PAGE_VIEWS if self.page_views else 0)
		w[12], w[13] = len(secs), tab
		w[S.W_STATUS] = S.STATUS_RUNTIME_ALIVE
		self.secs = {}
		for i, (sid, index, cap, o0, o1) in enumerate(secs):
			e = tab + i * 32
			struct.pack_into("<HHIIIIIII", mm, e, sid, index, 0, 0, cap, o0, o1, 0, 0)
			self.secs[(sid, index)] = _Sec(sid, index, e, cap, o0, o1)
		self.fd, self.mm, self.w = fd, mm, w
		self.length = length
		self._publish(self.secs[(S.SEC_WIDGETS, 0)], self._dir_content([]), True)     # (empty)
		if self.page_gens:
			s = self.secs[(S.SEC_PAGE_GENS, 0)]
			w[s.off[0] // 4] = S.PV_PAGES                    # n (the rest: zeros)
			self._set_len(s, 0, S.PAGE_GENS_HEADER + 4 * S.PV_PAGES)
		if self.page_views:
			self.pv_slots = []
			o = self.pv_pool_off
			for cls, n in (("large", sz["pv_nlarge"]), ("small", sz["pv_nsmall"])):
				cap = sz[f"pv_{cls}"]
				for _ in range(n):
					self.pv_slots.append(_Slot(cls, cap, o))
					o += 2 * cap
			self.pv_entry = {}                               # page id -> its _Slot
			self._publish(self.secs[(S.SEC_PAGE_VIEWS, 0)], self._pv_dir_content(), True)
		mm[0:4] = S.STATE_MAGIC
		os.rename(tmp, self.path)
		return self

	def close(self):
		for mv in ("w", "cw"):
			if getattr(self, mv, None) is not None:
				getattr(self, mv).release()
				setattr(self, mv, None)
		for x in ("mm", "cmm"):
			if getattr(self, x, None) is not None:
				getattr(self, x).close()
				setattr(self, x, None)
		for fd in ("fd", "cfd"):
			if getattr(self, fd, None) is not None:
				os.close(getattr(self, fd))
				setattr(self, fd, None)

	def cleanup(self, unlink=True):
		"""§1.4: ALIVE off, magic 0, the own two files unlinked"""
		self.w[S.W_FLAGS] = self.w[S.W_FLAGS] & ~S.FLAG_ALIVE
		self.mm[0:4] = b"\0\0\0\0"
		if unlink:
			for p in (self.path, self.cmd_path):
				try:
					os.unlink(p)
				except FileNotFoundError:
					pass
		self.close()

	@staticmethod
	def sweep(shm_dir=S.SHM_DIR):
		"""§1.4: unlink anton_* files (.cmd and .tmp too) of pids that are gone, owned by us"""
		gone = []
		uid = os.getuid()
		for n in os.listdir(shm_dir):
			if not n.startswith("anton_"):
				continue
			parts = n[6:].split("_", 1)
			if not parts[0].isdigit():
				continue
			p = os.path.join(shm_dir, n)
			try:
				if os.stat(p).st_uid != uid or S.pid_alive(int(parts[0])):
					continue
				os.unlink(p)
				gone.append(n)
			except OSError:
				pass
		return gone

	# ---- double buffers (§2.3) ------------------------------------------------------------------

	def _set_len(self, s, b, n):
		self.w[(s.entry + 24) // 4 + b] = n

	def _publish(self, s, content, force=False):
		now = self.clock()
		if not force and now - s.last < self.min_gap:
			return False
		if len(content) > s.cap:
			return False
		b = s.active ^ 1                                  # never the active buffer
		self.mm[s.off[b]:s.off[b] + len(content)] = content
		self._set_len(s, b, len(content))
		ew = s.entry // 4
		self.w[ew + 2] = b                                # active (release)
		self.w[ew + 1] = (self.w[ew + 1] + 1) & S.M          # gen (release)
		self._gen_any()
		s.active, s.last = b, now
		return True

	def _gen_any(self):
		with self._gen_lock:                                  # (__atomic_fetch_add, §2.3)
			self.w[S.W_GEN_ANY] = (self.w[S.W_GEN_ANY] + 1) & S.M

	def section_gen(self, sid, index=0):
		return self.w[self.secs[(sid, index)].entry // 4 + 1]

	def publish_pages(self, pages, force=False):
		data = pages if isinstance(pages, (bytes, bytearray)) else json.dumps(pages).encode()
		return self._publish(self.secs[(S.SEC_PAGES, 0)], data, force)

	def publish_view(self, view, page=1, block=S.NONE_BLOCK, layout=False, index=0, detail=False,
					 values_at=None, force=False):
		"""VIEW (or DETAIL_VIEW): the prefix (values_at: VALUES' gen now, unless given; layout_gen,
		incremented with layout=True or a new page; page; block), then the JSON. view None with
		detail=True: no detail (length 0)."""
		sid = S.SEC_DETAIL_VIEW if detail else S.SEC_VIEW
		s = self.secs[(sid, index)]
		if view is None:
			return self._publish(s, b"", force)
		key = (sid, index)
		lg, last_page = self.layout_gen.get(key, (0, None))
		if layout or page != last_page:
			lg = (lg + 1) & S.M
		data = view if isinstance(view, (bytes, bytearray)) else json.dumps(view).encode()
		va = self.values_gen() if values_at is None else values_at
		ok = self._publish(s, struct.pack("<IIII", va, lg, page, block) + data, force)
		if ok:
			self.layout_gen[key] = (lg, page)
		return ok

	# ---- VALUES (§4.2) --------------------------------------------------------------------------

	def values_gen(self):
		return self.section_gen(S.SEC_VALUES)

	def push_values(self, records):
		"""records: (control, value id, display, midi, text[, origin]); gen_any once after"""
		s = self.secs[(S.SEC_VALUES, 0)]
		ring = s.cap // S.VALUE_RECORD
		gw = s.entry // 4 + 1
		for r in records:
			control, vid, disp, midi, text = r[:5]
			origin = r[5] if len(r) > 5 else 0
			i = self.w[gw]
			off = s.off[0] + (i % ring) * S.VALUE_RECORD
			self.w[off // 4] = 0                          # seq 0 before the fields
			rec = S.VALUE_FMT.pack(0, control, midi, origin, float(disp), vid.encode()[:32], text.encode()[:47])
			self.mm[off + 4:off + S.VALUE_FMT.size] = rec[4:]
			self.w[off // 4] = (i + 1) & S.M                # seq (release)
			self.w[gw] = (i + 1) & S.M                      # gen (release)
		if records:
			self._gen_any()

	# ---- WIDGETS (§3.4) -------------------------------------------------------------------------

	def _dir_content(self, entries):
		out = struct.pack("<IIII", len(entries), self.states_off, 0, 0)
		for e in entries:
			out += S.DIR_ENTRY.pack(*e)
		return out

	def _state_w(self, k):
		return (self.states_off + k * S.ENTRY_STATE) // 4

	def set_widgets(self, widgets, force=True):
		"""The watched set changed: lay the entries out in the pool (capacity 65536 + 4 w h),
		reset the changed entries' states, publish the new directory (before any frame)"""
		old = self.entries
		new = []
		off = self.pool_off
		end = self.pool_off + self.sizes["pool"]
		for control, cw, ch in widgets[:64]:
			cap = 65536 + 4 * int(cw) * int(ch)
			if off + 2 * cap > end:
				new.append((control, 0, 0, 0))
				continue
			new.append((control, cap, off, off + cap))
			off += 2 * cap
		for k, e in enumerate(new):
			if k >= len(old) or old[k] != e:
				sw = self._state_w(k)
				self.w[sw] = e[0] & S.M
				self.w[sw + 3] = self.w[sw + 4] = 0
				self.w[sw + 2] = 0
				self.w[sw + 1] = (self.w[sw + 1] + 1) & S.M
		self.entries = new
		self._active_frame = {}
		return self._publish(self.secs[(S.SEC_WIDGETS, 0)], self._dir_content(new), force)

	def publish_frame(self, control, data, frame_gen=0):
		"""A frame for a directory entry: the §2.3 steps on its entry state"""
		k = next((k for k, e in enumerate(self.entries) if e[0] == control), None)
		if k is None or self.entries[k][1] < len(data):
			return False
		_c, cap, o0, o1 = self.entries[k]
		sw = self._state_w(k)
		b = self.w[sw + 2] ^ 1
		off = o1 if b else o0
		self.mm[off:off + len(data)] = data
		self.w[sw + 3 + b] = len(data)
		self.w[sw + 5] = frame_gen & S.M
		self.w[sw + 2] = b
		self.w[sw + 1] = (self.w[sw + 1] + 1) & S.M
		self._gen_any()
		return True

	# ---- 1.1: PAGE_GENS (§11) -------------------------------------------------------------------

	def _pg_w(self):
		return self.secs[(S.SEC_PAGE_GENS, 0)].off[0] // 4

	def page_gen(self, p):
		b = self._pg_w()
		return self.w[b + 4 + (p if 0 < p < S.PV_PAGES else 0)]

	def all_gen(self):
		return self.w[self._pg_w() + 2]

	def pages_gen(self):
		return self.w[self._pg_w() + 1]

	def bump_pages(self, pages=(), all_pages=False, pages_list=False, torn_hook=None):
		"""One pass's increments (§11.2): page_gen of each page (ids beyond the table: entry 0), at
		most once each; all_pages: every entry, then all_gen; pages_list: pages_gen. Then the
		section's gen once, then gen_any. torn_hook: called between the entries' stores (tests)"""
		b = self._pg_w()
		w = self.w
		idx = set(range(S.PV_PAGES)) if all_pages else {p if 0 < p < S.PV_PAGES else 0 for p in pages}
		if not idx and not pages_list:
			return False
		for k, i in enumerate(sorted(idx)):
			w[b + 4 + i] = (w[b + 4 + i] + 1) & S.M
			if torn_hook is not None and k == 0:
				torn_hook()
		if all_pages:
			w[b + 2] = (w[b + 2] + 1) & S.M
		if pages_list:
			w[b + 1] = (w[b + 1] + 1) & S.M
		e = self.secs[(S.SEC_PAGE_GENS, 0)].entry // 4
		w[e + 1] = (w[e + 1] + 1) & S.M
		self._gen_any()
		return True

	# ---- 1.1: PAGE_VIEWS (§13) ------------------------------------------------------------------

	def _pv_state_w(self, p):
		return (self.pv_states_off + p * S.PV_STATE) // 4

	def _pv_dir_content(self):
		out = struct.pack("<IIII", S.PV_PAGES, self.pv_states_off, self.pv_pool_off, self.pv_pool_size)
		for p in range(S.PV_PAGES):
			sl = self.pv_entry.get(p) if p else None
			out += S.PV_DIR_ENTRY.pack(p, sl.cap, *sl.off) if sl is not None else S.PV_DIR_ENTRY.pack(0, 0, 0, 0)
		return out

	def burst_done(self):
		return self.w[self.pv_states_off // 4]

	def set_burst_done(self, all_gen):
		"""State 0's burst_done (release), then gen_any (§13.5)"""
		self.w[self.pv_states_off // 4] = all_gen & S.M
		self._gen_any()

	def serve(self, pages, now=None):
		"""The served set now: pages leaving it keep their entries RELEASE_S (§12.2), then are released"""
		now = self.clock() if now is None else now
		for p in self.pv_entry:
			if p in pages:
				self.pv_unserved.pop(p, None)
			else:
				self.pv_unserved.setdefault(p, now)
		if any(now - t >= RELEASE_S for t in self.pv_unserved.values()):
			self.relayout(None, now)        # (released at once; a writer may also wait for a re-layout)

	def _usable(self, sl, now):
		"""A free slot whose region may be written now: never assigned, or 20 ms after the directory
		publish that took it from its page (§13.4)"""
		return sl.page is None and (not sl.used or now - sl.freed_at >= self.min_gap)

	def relayout(self, assign=None, now=None, force=False):
		"""A re-layout (§13.4): release the entries unserved for RELEASE_S, give assign = (page,
		class) a slot, reset the changed entries' states, publish the directory. Returns the
		assigned slot (None: none free or usable; False: the directory's 20 ms rule)"""
		now = self.clock() if now is None else now
		if not force and now - self.pv_dir_t < self.min_gap:
			return False
		changed, freed = [], []
		for p, t in list(self.pv_unserved.items()):
			if now - t >= RELEASE_S and p in self.pv_entry:
				sl = self.pv_entry.pop(p)
				sl.page = None
				freed.append(sl)
				changed.append((p, None))
				del self.pv_unserved[p]
		got = None
		if assign is not None:
			p, cls = assign
			order = [s for s in self.pv_slots if s.cls == cls] + \
				([s for s in self.pv_slots if s.cls == "large"] if cls == "small" else [])
			got = next((s for s in order if self._usable(s, now)), None)
			if got is not None:
				old = self.pv_entry.get(p)
				if old is not None:
					old.page = None
					freed.append(old)
					self.moves += 1
				got.page, got.used = p, True
				self.pv_entry[p] = got
				self.pv_unserved.pop(p, None)
				changed.append((p, got))
		if not changed:
			return got
		for p, sl in changed:
			sw = self._pv_state_w(p)
			self.w[sw] = p if sl is not None else 0       # page id, lengths 0, active 0, gen + 1
			self.w[sw + 3] = self.w[sw + 4] = 0
			self.w[sw + 2] = 0
			self.w[sw + 1] = (self.w[sw + 1] + 1) & S.M
		self._publish(self.secs[(S.SEC_PAGE_VIEWS, 0)], self._pv_dir_content(), True)
		self.pv_dir_t = now
		for sl in freed:
			sl.freed_at = now                               # (writable 20 ms after this directory)
		self.relayouts += 1
		return got

	def pv_class(self, n):
		"""The size class for a first content of n bytes: small up to half a small buffer"""
		return "small" if n <= self.sizes["pv_small"] // 2 else "large"

	def publish_page(self, p, view, values_at=None, stamp=None, layout=False, now=None):
		"""A PAGE_VIEWS entry's content (§13.2, §13.4): the prefix (values_at: VALUES' gen now
		unless given; the page's layout_gen, incremented with layout=True; p; stamp: page_gen[p]
		now unless given), then the JSON. A page without an entry gets a slot of its class; one
		outgrowing its small slot moves to a large one (a re-layout). True: published; False:
		deferred (a 20 ms rule); None: no room (logged)"""
		now = self.clock() if now is None else now
		data = view if isinstance(view, (bytes, bytearray)) else json.dumps(view).encode()
		n = S.VIEW_PREFIX + len(data)
		if n > self.sizes["pv_large"]:
			log.warning(f"page {p}: {n} bytes, larger than a large slot: not published")
			return None
		sl = self.pv_entry.get(p)
		if sl is None or n > sl.cap:
			cls = self.pv_class(n) if sl is None else "large"
			got = self.relayout((p, cls), now)
			if got is False:
				return False
			if got is None:
				if any(s.page is None for s in self.pv_slots if s.cap >= n):
					return False            # (a free slot not writable yet: 20 ms after its release)
				log.warning(f"page {p}: no free slot for {n} bytes")
				return None
			sl = got
		elif now - self.pv_last.get(p, -1e9) < self.min_gap:
			return False
		lg = self.pv_layout_gen.get(p, 0)
		if layout:
			lg = (lg + 1) & S.M
			self.pv_layout_gen[p] = lg
		va = self.values_gen() if values_at is None else values_at
		st = (self.page_gen(p) if self.page_gens else 0) if stamp is None else stamp
		content = struct.pack("<IIII", va, lg, p, st) + data
		sw = self._pv_state_w(p)
		b = self.w[sw + 2] ^ 1                              # never the active buffer
		off = sl.off[b]
		self.mm[off:off + n] = content
		self.w[sw + 3 + b] = n
		self.w[sw + 2] = b                                  # active (release)
		self.w[sw + 1] = (self.w[sw + 1] + 1) & S.M          # gen (release)
		self._gen_any()
		self.pv_last[p] = now
		return True

	def pv_offsets(self, p):
		sl = self.pv_entry.get(p)
		return None if sl is None else (sl.cls, sl.cap, sl.off)

	# ---- header words -----------------------------------------------------------------------------

	def beat(self):
		"""writer_beat (does not move gen_any)"""
		self.w[S.W_WRITER_BEAT] = (self.w[S.W_WRITER_BEAT] + 1) & S.M

	def set_status(self, status):
		self.w[S.W_STATUS] = status
		self._gen_any()

	def set_flags(self, flags):
		self.w[S.W_FLAGS] = flags
		self._gen_any()

	def set_error(self, code, cmd=0, pid=0, text="", torn_hook=None):
		"""The error fields under their seqlock (odd while written); torn_hook: called while odd"""
		g = self.w[S.W_ERROR_GEN]
		self.w[S.W_ERROR_GEN] = (g + 1) & S.M if not g & 1 else g
		struct.pack_into("<iII64s", self.mm, S.H_ERROR, code, cmd, pid, text.encode()[:63])
		if torn_hook is not None:
			torn_hook()
		self.w[S.W_ERROR_GEN] = (self.w[S.W_ERROR_GEN] + 1) & S.M
		self._gen_any()

	# ---- reader blocks (§5.3) -------------------------------------------------------------------

	def readers(self, now=None):
		"""The blocks: [ReaderBlock] (present: its beat changed within 1 s; widgets: the list, or
		None while the block's widgets_gen seqlock is odd or moved: take it at the next pass).
		Also mirrors presence in readers_present."""
		now = self.clock() if now is None else now
		out = []
		mask = 0
		cw = self.cw
		for i in range(CMD_BLOCKS):
			b = (CMD_BLOCKS_OFF + i * S.BLOCK_SIZE) // 4
			owner, beat, page, g1, mode, n = (cw[b + k] for k in range(6))
			# (presence: the beat seen moving within 1 s; a block seen first, or with a new
			# owner, counts from its first beat, as the plugin's writer)
			seen = self._seen_beats.get(i)
			if seen is None or seen[0][0] != owner:
				self._seen_beats[i] = ((owner, beat), -1e9)
			elif seen[0][1] != beat:
				self._seen_beats[i] = ((owner, beat), now)
			present = owner != 0 and now - self._seen_beats[i][1] < 1.0
			if present:
				mask |= 1 << i
			lst = None
			if not g1 & 1:
				lw = (CMD_LISTS_OFF + i * 256) // 4
				lst = [cw[lw + k] - (1 << 32) if cw[lw + k] & 0x80000000 else cw[lw + k]
					   for k in range(min(n, 64))]
				if cw[b + 3] != g1:
					lst = None
			out.append(ReaderBlock(i, owner, beat, page, mode, lst, cw[b + 8], cw[b + 9], cw[b + 6], cw[b + 7],
								   present, cw[b + S.B_WATCH] & ~1))
		if mask != self.w[S.W_READERS_PRESENT]:
			self.w[S.W_READERS_PRESENT] = mask
			self._gen_any()
		return out

	def view_block(self, blocks):
		"""§3.2 v1: the lowest present block (its page, 0 = current), else (None, 0)"""
		for b in blocks:
			if b.present:
				return b.index, b.page
		return None, 0

	# ---- the command ring (§6.2) ----------------------------------------------------------------

	def consume(self):
		"""One pass: LOCK_NB (busy: [] and the next pass), copy the records out, advance
		read_index, unlock, return them"""
		try:
			fcntl.flock(self.cfd, fcntl.LOCK_EX | fcntl.LOCK_NB)
		except BlockingIOError:
			return None
		try:
			w, r = self.cw[4], self.cw[5]
			out = []
			while r != w:
				f = S.RECORD.unpack_from(self.cmm, CMD_RECORDS_OFF + (r % CMD_CAP) * CMD_RS)
				if f[0] in NO_VALUE_ID:
					out.append(Command(r, *f[:7], "", *S.cmd_args(f[7])))
				else:
					out.append(Command(r, *f[:7], f[7].split(b"\0", 1)[0].decode("utf-8", "replace"), 0, 0))
				r = (r + 1) & S.M
			self.cw[5] = r
		finally:
			fcntl.flock(self.cfd, fcntl.LOCK_UN)
		return out
