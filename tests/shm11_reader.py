"""shm11_reader.py - a test reader for protocol 1.1's additions (docs/lv2-shm-protocol.md
§11-§13): PAGE_GENS, the watch set (watch_pages in the reader block) and the PAGE_VIEWS
entries, on top of the 1.0 reader (zynlibs/anton/anton_shm.py: attach, the reader block,
VALUES, VIEW, commands). Written for tests/lv2shm11_test.py, after the spec's §13.7 sketch;
plugin-widgets builds the real 1.1 reader.

    r = Shm11(pid, shm_dir=d)
    r.watch(1 << 2 | 1 << 3)          # watch_pages (§12.1); written at each tick
    r.poll()
    r.page_gens.all_gen, r.page_gens.page_gen[3], r.burst_done
    r.entries[3].stamp, r.entries[3].view, r.entries[3].fresh(r.page_gens)

Every take follows the spec's reader rules (§2.3, §11.3, §13.3) and is recorded in r.takes
(time, page, stamp, layout_gen, length, capacity) for the tests' checks.
"""
import json
import logging
import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "zynlibs" / "anton"))
import anton_shm as A  # noqa: E402

log = logging.getLogger("shm11")
M = 0xFFFFFFFF
SEC_PAGE_GENS, SEC_PAGE_VIEWS = 6, 7
FEATURE_PAGE_GENS, FEATURE_PAGE_VIEWS = 4, 8
B_WATCH = 10                    # the reader block's word 10 (offset 40): watch_pages


class PageGens:
	def __init__(self, n, pages_gen, all_gen, page_gen):
		self.n, self.pages_gen, self.all_gen, self.page_gen = n, pages_gen, all_gen, page_gen

	def of(self, page):
		return self.page_gen[page if 0 < page < self.n else 0]


class Entry:
	"""A taken PAGE_VIEWS entry: the prefix (§13.2) and the JSON, parsed lazily"""

	def __init__(self, page, data, state_gen, cap, off):
		self.values_at, self.layout_gen, self.id, self.stamp = struct.unpack_from("<IIII", data, 0)
		self.page, self.raw, self.state_gen, self.cap, self.off = page, bytes(data[16:]), state_gen, cap, off
		self.taken = time.monotonic()
		self._view = None

	@property
	def view(self):
		if self._view is None:
			self._view = json.loads(self.raw)
		return self._view

	def fresh(self, gens):
		return gens is not None and self.stamp == gens.of(self.page)


class Shm11(A.AntonShm):
	def __init__(self, *args, **kw):
		self.watch_pages = 0
		super().__init__(*args, **kw)

	def _reset(self):
		super()._reset()
		self.page_gens = None           # PageGens
		self.burst_done = None
		self.entries = {}               # page -> Entry (the last content taken)
		self.dir = {}                   # page -> (capacity, off0, off1) of the directory held
		self.dir_gen = None             # d.seen: the gen of that directory
		self.takes = []                 # (time, page, stamp, layout_gen, length, capacity)
		self.dir_takes = 0
		self._pg_sec = self._pv_sec = None
		self._pg_seen = None
		self._pv_seen = {}
		self._pv_states = self._pv_pool = self._pv_pool_len = 0
		self.watch_written = None

	# ---- the table: sections 6 and 7 skipped by the 1.0 reader, taken here ----

	def _read_table(self, hlen, flen):
		n, tab = self._w[A.W_NSEC], self._w[A.W_SECTAB]
		rest = []
		for i in range(n):
			base = tab + i * A.SECTION_ENTRY
			sid, index = struct.unpack_from("<HH", self._mm, base)
			cap, off0, off1 = struct.unpack_from("<III", self._mm, base + 12)
			if sid in (SEC_PAGE_GENS, SEC_PAGE_VIEWS):
				end = tab + n * A.SECTION_ENTRY
				offs = (off0,) if sid == SEC_PAGE_GENS else (off0, off1)
				if cap == 0 or any(o < end or o + cap > flen for o in offs):
					raise ValueError(f"section {sid}: buffers outside the file")
				rest.append(A._Section(sid, index, base, cap, off0, off1 if sid == SEC_PAGE_VIEWS else 0))
		# (the 1.0 reader's table without 6 and 7: it would warn about 6's buffer 1)
		super()._read_table(hlen, flen) if not rest else self._read_table10(hlen, flen)
		for s in rest:
			if s.sid == SEC_PAGE_GENS:
				self._pg_sec = s
			else:
				self._pv_sec = s

	def _read_table10(self, hlen, flen):
		saved = A.log.level
		A.log.setLevel(logging.ERROR)   # section 6/0's warning (§15's reader note), known here
		try:
			A.AntonShm._read_table(self, hlen, flen)
		finally:
			A.log.setLevel(saved)

	# ---- the watch set (§12.1) ----

	def watch(self, mask):
		"""watch_pages: bit p for page id p (bit 0 never set)"""
		self.watch_pages = mask & ~1 & M

	def _tend_block(self, now):
		super()._tend_block(now)
		if self.block is not None and self._cw is not None and self.features & FEATURE_PAGE_VIEWS:
			if self.watch_written != self.watch_pages:
				self._cw[self._bw(self.block, B_WATCH)] = self.watch_pages
				self.watch_written = self.watch_pages

	def _claim(self, now):
		self.watch_written = None
		return super()._claim(now)

	# ---- polling ----

	def _scan(self):
		super()._scan()
		if self._pg_sec is not None:
			self._read_page_gens()
		if self._pv_sec is not None:
			self._read_page_views()

	def _read_page_gens(self):
		"""§11.3: the table copied when gen moved; g remembered is the one loaded before the copy"""
		s, w = self._pg_sec, self._w
		g = w[s.gen_w]
		if g == self._pg_seen:
			return
		base = s.off[0]
		n = min(w[base // 4], (s.cap - 16) // 4)
		words = struct.unpack_from(f"<{4 + n}I", self._mm, base)
		self.page_gens = PageGens(n, words[1], words[2], list(words[4:4 + n]))
		self._pg_seen = g
		self._pending.kinds.add("page_gens")

	def _read_page_views(self):
		s, w = self._pv_sec, self._w
		data = self._take(s)
		if data is not None:
			self._take_pv_dir(data)
		if not self._pv_states:
			return
		self.burst_done = w[self._pv_states // 4]
		for p, (cap, o0, o1) in list(self.dir.items()):
			self._take_entry(p, cap, (o0, o1))

	def _take_pv_dir(self, data):
		n, states, pool, plen = struct.unpack_from("<IIII", data, 0)
		if n > 32 or len(data) < 16 + 16 * n:
			raise ValueError("PAGE_VIEWS directory")
		d = {}
		spans = []
		for p in range(1, n):
			pid, cap, o0, o1 = struct.unpack_from("<IIII", data, 16 + 16 * p)
			if not pid or not cap:
				continue
			if pid != p:
				raise ValueError(f"PAGE_VIEWS entry {p}: page id {pid}")
			# untrusted (§13.3): inside the pool, not overlapping
			if o0 < pool or o1 < pool or o0 + cap > pool + plen or o1 + cap > pool + plen \
					or abs(o0 - o1) < cap:
				log.warning(f"PAGE_VIEWS entry {p}: buffers outside the pool, ignored")
				continue
			spans += [(o0, o0 + cap, p), (o1, o1 + cap, p)]
			d[p] = (cap, o0, o1)
		spans.sort()
		for a, b in zip(spans, spans[1:]):
			if a[1] > b[0]:
				raise ValueError(f"PAGE_VIEWS entries {a[2]} and {b[2]} overlap")
		self.dir = d
		self.dir_gen = self._pv_sec.seen
		self._pv_states, self._pv_pool, self._pv_pool_len = states, pool, plen
		self.dir_takes += 1
		self._pending.kinds.add("pv_dir")

	def _take_entry(self, p, cap, off):
		"""§13.3 steps 1-5"""
		w = self._w
		st = (self._pv_states + 32 * p) // 4
		g = w[st + 1]
		if g == self._pv_seen.get(p):
			return
		if w[st] != p:
			return
		a = w[st + 2] & 1
		n = min(w[st + 3 + a], cap)
		data = self._mm[off[a]:off[a] + n]
		if self._after_copy is not None:
			self._after_copy(SEC_PAGE_VIEWS)
		if w[st + 1] != g or w[self._pv_sec.gen_w] != self.dir_gen:
			return                      # republished, or not the directory whose offsets we used
		self._pv_seen[p] = g
		if n < 16:
			return                      # no content yet: keep the last
		e = Entry(p, data, g, cap, off)
		self.entries[p] = e
		self.takes.append((e.taken, p, e.stamp, e.layout_gen, n, cap))
		self._values_from_view(e.view)
		self._rewind(e.values_at)
		self._pending.kinds.add("entries")

	# ---- helpers for tests ----

	def stale(self, p):
		e = self.entries.get(p)
		return e is None or not e.fresh(self.page_gens)

	def burst_in_progress(self):
		if self.page_gens is None or self.burst_done is None:
			return False
		return (self.burst_done - self.page_gens.all_gen) & M >= 0x80000000
