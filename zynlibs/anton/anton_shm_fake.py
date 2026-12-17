#!/usr/bin/python3
# -*- coding: utf-8 -*-
# ******************************************************************************
# ZYNTHIAN PROJECT: a fake anton.lv2 for the widget (shm protocol 1.1)
#
# The plugin's publisher pass (docs/lv2-shm-protocol.md §7) in Python, over a
# model of a source: the fake writer (anton_shm_writer.ShmWriter) publishes what
# the model says, and the model executes the commands the readers send. Two
# models: FixtureModel (recorded page views, recorded or made-up Lua widget
# frames: tests and the demo, no libanton) and tools/anton_shm_demo.py's
# LibModel (a preset running in libanton, no JACK).
#
#   model = FixtureModel(views, detail=detail_views, frames={91: [ed, ...]})
#   pub = Publisher(model, pid=os.getpid(), slot=0, shm_dir=d, clock=clock)
#   pub.start()                     # the files
#   pub.step()                      # one pass: commands, readers, pages, views, values, frames
#   pub.close()                     # cleanup (unlink)
#
# Protocol 1.1 (Publisher(..., v11=True), or page_gens= / page_views= alone):
# the publisher bumps PAGE_GENS before PAGES and hands the page work to the
# view worker (§14): every page view (VIEW, DETAIL_VIEW, the PAGE_VIEWS
# entries) is the worker's, one model.page_view per page for all of them, by
# §14.3's priorities and 20 ms rules, with burst_done (§13.5). worker="inline"
# runs its rounds at the end of each step(), "manual" leaves them to the
# caller (worker_round()), run() starts it as a thread of its own.
#
# A model: pages() -> anton_pages' dict; page_view(page) (0: the current page);
# poll() -> (value records [(control, value id, display, midi, text)], view
# changes: a set of "view", "layout", "pages"); watch(controls) (the watched
# Lua widgets); frame(control) -> (data, generation); command(Command) ->
# None or (error code, text); status() -> the header's status bits. 1.1,
# optional: drain_page_events() -> [(kind, pages)]: "changed" (CHANGED,
# SELECTION), "layout" (OVERLAY, ROW_CHANGED: layout events), "all"
# (CONTROLS_CHANGED, a load's end: pages None); page switches the publisher
# sees in pages()' "current" itself.
# ******************************************************************************

import copy
import json
import struct
import threading
import time

try:        # as zynlibs.anton.anton_shm_fake, or with zynlibs/anton on sys.path
	from . import anton_shm as S
	from . import anton_shm_writer as W
except ImportError:
	import anton_shm as S
	import anton_shm_writer as W

ANTON_ENOTIMPL = -8              # (include/anton.h) an unknown command, as the plugin answers it
HOLD_S = 0.5                    # Step Seq's hold time: a step pad held this long opens the detail
REFRESH_S = 1.0                 # §14.3 5: a served page's value refresh at most this often
RETRY_S = 0.05                  # §12.2, §14.1: a failed or timed-out page view retried after this
WORKER_WAKE = 0.02              # the worker thread's wake-up while pages wait (§14.1)


class Publisher:
	"""The plugin's publisher thread's pass over a model (§7); 1.1: v11 (or page_gens, page_views)
	and the view worker (§14)"""

	def __init__(self, model, pid=None, slot=0, shm_dir=S.SHM_DIR, clock=time.monotonic, min_gap=0.0, sizes=None,
				 rate=30, v11=False, page_gens=None, page_views=None, worker="inline"):
		self.model = model
		self.clock = clock
		page_gens = v11 if page_gens is None else page_gens
		page_views = v11 if page_views is None else page_views
		self.w = W.ShmWriter(pid=pid, slot=slot, shm_dir=shm_dir, min_gap=min_gap, clock=clock, sizes=sizes,
							 page_gens=page_gens, page_views=page_views)
		self.page_gens, self.page_views = page_gens, page_views
		self.worker = worker
		self.rate = rate                    # the writer's widget rate (a block's widget_rate lowers it)
		# the publisher's hand-over to the worker (under _mu, §14.1)
		self._mu = threading.Lock()
		self._model_mu = threading.RLock()  # (the fixture model isn't thread-safe; libanton is)
		self._current = None                # the source's current page as the publisher last saw it
		self._served = set()
		self._view_target = (None, None)    # (page VIEW shows, the block it follows or NONE_BLOCK)
		self._layout_pending = set()        # pages with layout events since their last publish
		self._view_layout = False           # a layout event of VIEW's page since VIEW's last publish
		self._loading = False
		self._refresh = set()               # pages whose controls had value events since their snapshot
		# the worker's own (§14.1)
		self._open_detail = None            # the detail page over the current page (its last view)
		self._stamp = {}                    # page -> the page_gen of its last publish (or failure)
		self._seen_all = {}                 # page -> the all_gen of that
		self._t_pub = {}                    # page -> its last publish
		self._t_refresh = {}                # page -> its last value refresh
		self._retry_at = {}
		self._view_key = None
		self._detail_shown = None           # the page DETAIL_VIEW shows (None: length 0)
		self._ctl_pages = {}                # control id -> pages (from the views published)
		self.page_views_made = 0            # (§17: model.page_view calls by the worker)
		self.refreshes = 0
		self.burst_log = []                 # (all_gen, bump time, burst_done time)
		self._burst_t = None
		self._wake = threading.Event()
		self._wthread = None
		self.commands = []                  # every command consumed (tests)
		self._pages = None
		self._view_key = None
		self._dirty = {"view", "pages", "layout"}
		self._detail_on = False
		self._watched = ()
		self._frame_seen = {}
		self._frame_t = {}
		self._thread = None
		self._stop = threading.Event()

	def start(self):
		self.w.create()
		self.w.set_status(S.STATUS_RUNTIME_ALIVE | self.model.status())
		return self

	def close(self, unlink=True):
		self.stop()
		self.w.cleanup(unlink=unlink)

	# ---- one pass ----------------------------------------------------------------------------------

	def step(self, now=None):
		now = self.clock() if now is None else now
		w, m = self.w, self.model
		w.beat()
		cmds = w.consume()
		for c in cmds or ():
			self.commands.append(c)
			with self._model_mu:
				err = m.command(c)
			if err:
				w.set_error(err[0], c.index, c.producer, err[1])
		with self._model_mu:
			recs, kinds = m.poll()
			events = m.drain_page_events() if hasattr(m, "drain_page_events") else []
		self._dirty |= set(kinds)
		if recs:
			w.push_values(recs)
		st = S.STATUS_RUNTIME_ALIVE | m.status()
		if st != w.w[S.W_STATUS]:
			w.set_status(st)
		if self.page_gens or self.page_views:
			return self._step11(now, recs, kinds, events, st)
		pages = m.pages()
		if pages != self._pages or "pages" in self._dirty:
			if w.publish_pages(pages):
				self._pages = copy.deepcopy(pages)
				self._dirty.discard("pages")
		blocks = w.readers(now)
		block, page = w.view_block(blocks)
		self._view10(block, page)
		self._widgets(blocks, page, now)

	def _view10(self, block, page):
		"""VIEW and DETAIL_VIEW by the publisher (protocol 1.0, and a writer with PAGE_GENS alone)"""
		w, m = self.w, self.model
		key = (block, page)
		if key != self._view_key or self._dirty & {"view", "layout"}:
			view = m.page_view(page)
			shown = view.get("page", {}).get("id", page) if view else page
			layout = "layout" in self._dirty or key != self._view_key
			ok = w.publish_view(view, page=shown, block=S.NONE_BLOCK if block is None else block, layout=layout)
			if ok:
				self._view_key = key
				self._dirty -= {"view", "layout"}
				ov = (view or {}).get("overlay")
				if ov:
					w.publish_view(m.page_view(ov["page"]), page=ov["page"], block=S.NONE_BLOCK if block is None
								   else block, layout=layout or not self._detail_on, detail=True, force=True)
					self._detail_on = True
				elif self._detail_on:
					w.publish_view(None, detail=True, force=True)
					self._detail_on = False

	# ---- 1.1: the publisher's pass (§7 step 5, §11.2) -----------------------------------------------

	def _step11(self, now, recs, kinds, events, st):
		w, m = self.w, self.model
		with self._model_mu:
			pages = m.pages()
		cur = pages.get("current") if pages else None
		loading = bool(st & S.STATUS_LOADING)
		bump, layout, bulk, plist = set(), set(), False, False
		if not loading:
			if self._loading:
				bulk = plist = True             # (a load's end: one all-pages bump, §11.2)
			if cur != self._current and self._current is not None:
				bump |= {self._current, cur}    # PAGE_SWITCHED: the previous and the new current page
				layout |= {self._current, cur}
			for kind, pg in events:
				if kind == "all":
					bulk = plist = True
				else:
					pg = set(pg or ()) or {cur}
					if kind == "layout" and self._open_detail is not None and cur in pg:
						pg |= {self._open_detail}       # (OVERLAY: the detail opened or closed too)
					bump |= pg
					if kind == "layout":
						layout |= pg
			if not events and self._dirty & {"view", "layout"}:
				# (a model without page events: its view kinds are the current page's, and VIEW's page's)
				vp = self._view_target[0]
				pg = {p for p in (cur, vp) if p}
				bump |= pg
				if "layout" in self._dirty:
					layout |= pg
			if self.page_views:
				self._dirty -= {"view", "layout"}
			elif bump or bulk:
				self._dirty |= {"view", "layout"} if layout or bulk else {"view"}
			if bulk:
				with self._mu:
					self._layout_pending |= set(range(1, S.PV_PAGES))
					self._view_layout = True
				self._burst_t = now
			if self.page_gens and (bump or bulk or plist):
				w.bump_pages(bump, all_pages=bulk, pages_list=plist)    # (before PAGES, §11.2)
			self._current = cur
		self._loading = loading
		if not loading and (pages != self._pages or "pages" in self._dirty or plist):
			if w.publish_pages(pages):
				self._pages = copy.deepcopy(pages)
				self._dirty.discard("pages")
		blocks = w.readers(now)
		block, page = w.view_block(blocks)
		if not self.page_views:
			self._view10(block, page)
			self._widgets(blocks, page, now)
			return
		served = {cur} if cur else set()
		if self._open_detail:
			served.add(self._open_detail)
		for b in blocks:
			if b.present:
				if b.page:
					served.add(b.page)
				served |= {p for p in range(1, S.PV_PAGES) if b.watch >> p & 1}
		vt = (page or cur, S.NONE_BLOCK if block is None else block)
		refresh = set()
		for r in recs:
			refresh |= self._ctl_pages.get(r[0]) or served
		with self._mu:
			self._served = served
			self._layout_pending |= layout
			if vt[0] in layout:
				self._view_layout = True
			self._view_target = vt
			self._refresh |= refresh
		w.serve(served, now)
		self._widgets(blocks, page, now)
		if self.worker == "inline":
			for _ in range(4 * S.PV_PAGES):
				if not self.worker_round(now):
					break
		else:
			self._wake.set()

	# ---- 1.1: the view worker (§14) -------------------------------------------------------------------

	def _gap_ok(self, p, now, vt, dt):
		"""Every target of p's publish past the 20 ms rule: its entry, VIEW, DETAIL_VIEW (§14.1)"""
		w = self.w
		g = w.min_gap
		if now - w.pv_last.get(p, -1e9) < g:
			return False
		if p == vt[0] and now - w.secs[(S.SEC_VIEW, 0)].last < g:
			return False
		if p == dt and now - w.secs[(S.SEC_DETAIL_VIEW, 0)].last < g:
			return False
		return True

	def _pick(self, now, served, vt, dt, refresh):
		"""The dirty page with the highest priority (§14.3), or None"""
		w = self.w
		ag = w.all_gen() if self.page_gens else 0
		cur = self._current
		best = None
		for p in served:
			if now < self._retry_at.get(p, -1e9) or not self._gap_ok(p, now, vt, dt):
				continue
			stamp, seen = self._stamp.get(p), self._seen_all.get(p)
			pg = w.page_gen(p) if self.page_gens else 0
			new = stamp is None or p not in w.pv_entry          # newly served, released or reset
			bulk = not new and seen != ag                       # only through an all-pages bump
			own = not new and not bulk and stamp != pg          # its own events
			view_due = p == vt[0] and self._view_key != vt      # VIEW changed to p
			detail_due = p == dt and self._detail_shown != p    # DETAIL_VIEW changed to p
			value_due = p in refresh and now - self._t_refresh.get(p, -1e9) >= REFRESH_S
			if not (new or bulk or own or view_due or detail_due or value_due):
				continue
			if p == cur and not (value_due and not (new or bulk or own or view_due)):
				pr = 1
			elif p == vt[0] and (new or bulk or own or view_due):
				pr = 1.5
			elif p == dt and (new or bulk or own or detail_due):
				pr = 2
			elif own:
				pr = 3
			elif new or bulk:
				pr = 4
			else:
				pr = 5
			if best is None or (pr, p) < best:
				best = (pr, p)
		return None if best is None else best[1]

	def worker_round(self, now=None):
		"""One round (§14.5): one page view for the slot; False when nothing was due"""
		now = self.clock() if now is None else now
		w, m = self.w, self.model
		with self._mu:
			served, vt, loading = set(self._served), self._view_target, self._loading
			refresh = set(self._refresh)
			layout_pending = set(self._layout_pending)
		if loading:
			return False
		dt = self._open_detail if vt[0] == self._current else None
		if dt is None and self._detail_shown is not None:
			if now - w.secs[(S.SEC_DETAIL_VIEW, 0)].last >= w.min_gap:
				w.publish_view(None, detail=True, force=True)       # (the overlay closed: length 0)
				self._detail_shown = None
		p = self._pick(now, served, vt, dt, refresh)
		if p is None:
			self._maybe_burst_done(served)
			return False
		pg = w.page_gen(p) if self.page_gens else 0                 # the stamp, before the call
		ag = w.all_gen() if self.page_gens else 0
		va = w.values_gen()
		with self._model_mu:
			view = m.page_view(p)
		self.page_views_made += 1
		if view is None:
			self._stamp[p], self._seen_all[p] = pg, ag                  # (failed: done for the burst)
			self._retry_at[p] = now + RETRY_S
			return True
		layout = p in layout_pending
		ok = w.publish_page(p, view, values_at=va, stamp=pg, layout=layout, now=now)
		if ok is False:
			return False
		if ok is None:
			self._stamp[p], self._seen_all[p] = pg, ag
			self._retry_at[p] = now + RETRY_S
			return True
		with self._mu:
			self._layout_pending.discard(p)
			self._refresh.discard(p)
		if self._stamp.get(p) == pg and self._seen_all.get(p) == ag:
			self.refreshes += 1
		self._stamp[p], self._seen_all[p], self._t_pub[p], self._t_refresh[p] = pg, ag, now, now
		for c in view.get("controls") or ():
			if isinstance(c.get("id"), int):
				self._ctl_pages.setdefault(c["id"], set()).add(p)
		if p == self._current:
			ov = view.get("overlay")
			d = ov.get("page") if isinstance(ov, dict) else None
			if d != self._open_detail:
				with self._mu:
					if d is not None:
						self._served.add(d)     # (served at once, not from the next pass: §12.2)
				self._open_detail = d
		if p == vt[0]:
			with self._mu:
				vlayout = self._view_layout or self._view_key is None or self._view_key[0] != p
				self._view_layout = False
			w.publish_view(view, page=p, block=vt[1], layout=vlayout, values_at=va, force=True)
			self._view_key = vt
			ov = view.get("overlay") if p == self._current else None
			dt = ov.get("page") if isinstance(ov, dict) else None
		if p == dt:
			w.publish_view(view, page=p, block=vt[1], layout=self._detail_shown != p or layout, detail=True,
						   values_at=va, force=True)
			self._detail_shown = p
		return True

	def _maybe_burst_done(self, served):
		"""§13.5: every served page published (or failed) from a stamp after the last all-pages bump"""
		if not self.page_gens:
			return
		w = self.w
		ag = w.all_gen()
		if w.burst_done() == ag:
			return
		if all(self._seen_all.get(p) == ag for p in served):
			w.set_burst_done(ag)
			if self._burst_t is not None:
				self.burst_log.append((ag, self._burst_t, self.clock()))

	def _widgets(self, blocks, page, now):
		w, m = self.w, self.model
		want = []
		rate = self.rate
		for b in blocks:
			if not b.present:
				continue
			if b.widget_rate:
				rate = min(rate, b.widget_rate)
			if b.widgets_mode == S.WIDGETS_PAGE:
				view = m.page_view(b.page)
				for v in (view, m.page_view(view["overlay"]["page"]) if view and view.get("overlay") else None):
					for c in (v or {}).get("controls") or ():
						if c.get("custom") and c.get("hasPaint") and c.get("visible", True) and c["id"] not in want:
							want.append(c["id"])
			elif b.widgets_mode == S.WIDGETS_LIST and b.widgets:
				want += [c for c in b.widgets if c not in want]
		want = tuple(want[:64])
		if want != self._watched:
			sizes = m.sizes(want)
			w.set_widgets([(c, *sizes.get(c, (146, 56))) for c in want])
			m.watch(want)
			self._watched = want
			self._frame_seen = {}
		for c in want:
			data, gen = m.frame(c)
			if not data or self._frame_seen.get(c) == gen:
				continue
			if now - self._frame_t.get(c, -1e9) < 1.0 / max(1, rate):
				continue
			if w.publish_frame(c, data, gen):
				self._frame_seen[c] = gen
				self._frame_t[c] = now

	# ---- a thread (the demo) -------------------------------------------------------------------------

	def run(self, period=0.01):
		self._stop.clear()
		if self.page_views and self.worker != "manual":
			self.worker = "thread"

			def work():
				while not self._stop.is_set():
					try:
						while self.worker_round():
							pass
					except Exception as e:
						import logging
						logging.getLogger("anton_shm_fake").exception(f"worker: {e}")
					self._wake.wait(WORKER_WAKE)
					self._wake.clear()
			self._wthread = threading.Thread(target=work, name="anton-view-worker", daemon=True)
			self._wthread.start()

		def loop():
			while not self._stop.is_set():
				try:
					self.step()
				except Exception as e:      # (the demo keeps running; the log says why)
					import logging
					logging.getLogger("anton_shm_fake").exception(f"publisher: {e}")
				self._stop.wait(period)
		self._thread = threading.Thread(target=loop, name="anton-publisher", daemon=True)
		self._thread.start()
		return self

	def stop(self):
		self._stop.set()
		self._wake.set()
		if self._wthread is not None:             # (the worker before the publisher, §14.1)
			self._wthread.join(2)
			self._wthread = None
		if self._thread is not None:
			self._thread.join(2)
			self._thread = None


# ---- a model from recordings ------------------------------------------------------------------------

def ed_frame(w, h, t, color=0xFF529DEC, palette=3):
	"""A made-up display list (docs/display-list.md, format 1): the background, a frame, bars and a
	playhead moving with t (seconds)"""
	ops = []

	def op(code, payload):
		ops.append(struct.pack("<HHI", code, 0, len(payload)) + payload)
	op(0x06, struct.pack("<IB3x", 0xFF000000, 16))                     # CLEAR, BACKGROUND
	op(0x04, struct.pack("<IB3x", color, palette))                     # SET_COLOR
	op(0x12, struct.pack("<4f", 1, 1, w - 2, h - 2))                   # RECT
	n = 16
	bw = (w - 8) / n
	for i in range(n):
		bh = (h - 10) * (0.25 + 0.7 * abs(((i * 5 + 3) % 11) / 10.0 - 0.5) * 2)
		op(0x13, struct.pack("<4f", 4 + i * bw + 1, h - 4 - bh, bw - 2, bh))  # FILL_RECT
	op(0x04, struct.pack("<IB3x", 0xFFFFFFFF, 0))
	x = 4 + (t * 4 % n) * bw
	op(0x11, struct.pack("<4f", x, 2, x, h - 3))                       # LINE
	body = b"".join(ops)
	return b"ED" + bytes([1, 16]) + struct.pack("<HHIHH", int(w), int(h), len(ops), 0, 0) + body


class FixtureModel:
	"""A source made of recorded page views (tests/fixtures/presets-pages: every page's
	anton_page_view): values set, stepped and turned change the views and come back as value
	events; a momentary pad held HOLD_S opens the detail recording ([the current page's view with
	its overlay, the detail page's view], step-seq-*-detail-native.json), its "Close" pad or
	anton_detail_close closes it. frames: {control: [display lists]} played in turn at
	frame_rate, else made-up frames (ed_frame). events: what the other commands did (tests)."""

	def __init__(self, views, detail=None, frames=None, frame_rate=8.0, clock=time.monotonic):
		self.clock = clock
		self.views = {v["page"]["id"]: copy.deepcopy(v) for v in views}
		self.order = [v["page"]["id"] for v in views]
		first = views[0]
		self.list = {"current": first["page"]["id"], "device": (first.get("grid") or {}).get("device", "mk2"),
					 "pages": copy.deepcopy(first.get("pages") or [{"id": i, "name": self.views[i]["page"]["name"]}
																	for i in self.order])}
		self.detail_rec = copy.deepcopy(detail) if detail else None
		if self.detail_rec:
			d = self.detail_rec[1]
			self.views.setdefault(d["page"]["id"], d)
		self.overlay = None
		self.frames = frames or {}
		self.frame_rate = frame_rate
		self.values = {}            # (control, value id) -> [display, midi, text, value desc]
		for v in self.views.values():
			self._take_values(v)
		self.events = []            # (cmd name, args) of the commands without a value effect
		self.pending = []
		self.kinds = set()
		self.page_events = []       # 1.1: (kind, pages) since the last drain (drain_page_events)
		self.watched = ()
		self.paint = {}
		self.held = {}              # control -> press time
		self._status = 0
		self._t0 = clock()

	def _take_values(self, view):
		for c in view.get("controls") or ():
			for v in c.get("values") or ():
				key = (c["id"], v.get("id", "value"))
				self.values.setdefault(key, [v.get("value", 0), v.get("midiValue", -1), str(v.get("text", "")), v, c])

	# ---- what the publisher reads ----------------------------------------------------------------------

	def status(self):
		return self._status

	def pages(self):
		return self.list

	def page_view(self, page):
		pid = page or self.list["current"]
		v = self.views.get(pid)
		if v is None:
			return None
		out = copy.deepcopy(v)
		for c in out.get("controls") or ():
			for val in c.get("values") or ():
				cur = self.values.get((c["id"], val.get("id", "value")))
				if cur is not None:
					val["value"], val["midiValue"], val["text"] = cur[0], cur[1], cur[2]
		if pid == self.list["current"]:
			out["overlay"] = copy.deepcopy(self.overlay)
			if self.overlay:
				out["knobs"] = []
		else:
			out["overlay"] = None
		return out

	def poll(self):
		recs, self.pending = self.pending, []
		kinds, self.kinds = self.kinds, set()
		return recs, kinds

	def drain_page_events(self):
		ev, self.page_events = self.page_events, []
		return ev

	# ---- what tests and the demo change -----------------------------------------------------------------

	def changed(self, page, **control):
		"""Page's view changed (CHANGED: a recolour; control: {id: {field: value}} applied to
		the recorded view first)"""
		for cid, fields in control.items():
			c = next(c for c in self.views[page]["controls"] if str(c["id"]) == str(cid).lstrip("c"))
			c.update(fields)
		self.page_events.append(("changed", {page}))
		self.kinds.add("view")

	def recolor(self, page, cid, color):
		c = next(c for c in self.views[page]["controls"] if c["id"] == cid)
		c["color"] = color
		self.page_events.append(("changed", {page}))
		self.kinds.add("view")

	def switch(self, page):
		"""The source's current page (PAGE_SWITCHED: the publisher sees it in pages())"""
		self.list = dict(self.list, current=page)
		self.kinds |= {"view", "layout", "pages"}

	def reload(self):
		"""A load's end or CONTROLS_CHANGED: every page (an all-pages bump)"""
		self.page_events.append(("all", None))
		self.kinds |= {"view", "layout", "pages"}

	def sizes(self, controls):
		out = {}
		for v in self.views.values():
			for c in v.get("controls") or ():
				if c["id"] in controls:
					b = c.get("bounds") or [0, 0, 146, 56]
					out[c["id"]] = (int(b[2]), int(b[3]))
		return out

	def watch(self, controls):
		self.watched = tuple(controls)

	def frame(self, control):
		t = self.clock() - self._t0
		k = int(t * self.frame_rate)
		got = self.frames.get(control)
		if got:
			return got[k % len(got)], k + self.paint.get(control, 0)
		w, h = self.sizes([control]).get(control, (146, 56))
		return ed_frame(w, h, k / self.frame_rate), k + self.paint.get(control, 0)

	# ---- commands ----------------------------------------------------------------------------------

	def _set(self, key, display, origin=1):
		cur = self.values.get(key)
		if cur is None:
			return (-3, f"no value {key}")
		v, c = cur[3], cur[4]
		lo, hi = v.get("min", 0), v.get("max", 127)
		items = v.get("items")
		if items:
			vals = [it.get("value") for it in items]
			display = min(vals, key=lambda x: abs(x - display))
			text = str(next(it.get("label", it.get("value")) for it in items if it.get("value") == display))
		else:
			display = min(hi, max(lo, display))
			if isinstance(lo, int) and isinstance(hi, int):
				display = int(round(display))
			text = str(display) if not isinstance(display, float) else f"{display:.2f}"
		cur[0], cur[1], cur[2] = display, int(display) if isinstance(display, int) else -1, text
		self.pending.append((key[0], key[1], float(display), cur[1], text, origin))
		self._pad(key, c, v, display)
		return None

	def _pad(self, key, c, v, display):
		"""Step Seq's step pads: held HOLD_S opens the detail; the detail's Close pad closes it"""
		if c.get("type") != "pad" or c.get("mode") != "momentary":
			return
		if display >= v.get("max", 1):
			self.held[c["id"]] = self.clock()
			if (c.get("name") or "") == "Close" and self.overlay is not None:
				self.close_detail()
			return
		t = self.held.pop(c["id"], None)
		if t is not None and self.clock() - t >= HOLD_S and self.detail_rec and self.overlay is None \
				and (c.get("name") or "").isdigit():
			self.overlay = copy.deepcopy(self.detail_rec[0].get("overlay"))
			self.kinds |= {"view", "layout"}
			self.page_events.append(("layout", {self.list["current"], self.overlay.get("page")}))

	def close_detail(self):
		if self.overlay is not None:
			self.page_events.append(("layout", {self.list["current"], self.overlay.get("page")}))
			self.overlay = None
			self.kinds |= {"view", "layout"}

	def _step(self, key, steps):
		cur = self.values.get(key)
		if cur is None:
			return (-3, f"no value {key}")
		v = cur[3]
		items = v.get("items")
		if items:
			vals = [it.get("value") for it in items]
			i = min(range(len(vals)), key=lambda i: abs(vals[i] - cur[0]))
			return self._set(key, vals[max(0, min(len(vals) - 1, i + steps))])
		return self._set(key, cur[0] + steps)

	def _key(self, control, vid):
		if vid:
			return (control, vid)
		return next((k for k in self.values if k[0] == control), (control, "value"))

	def _knob(self, pot):
		view = self.page_view(0)
		src = self.page_view(self.overlay["page"]) if self.overlay else view
		if self.overlay and self.detail_rec:
			src = self.detail_rec[1]
		for k in (src or {}).get("knobs") or ():
			if k.get("potId") == pot and k.get("controlId"):
				return (k["controlId"], k.get("valueId") or "value")
		return None

	def command(self, c):
		cmd = c.cmd
		if cmd == S.CMD_SET_VALUE:
			return self._set(self._key(c.control, c.value_id), c.value)
		if cmd == S.CMD_STEP_VALUE:
			return self._step(self._key(c.control, c.value_id), c.arg)
		if cmd == S.CMD_RESET_VALUE:
			key = self._key(c.control, c.value_id)
			cur = self.values.get(key)
			return self._set(key, cur[3].get("default", 0)) if cur else (-3, "no value")
		if cmd == S.CMD_TURN_POT:
			key = self._knob(c.control)
			self.events.append(("turn_pot", c.control, c.arg, c.flags))
			if key is None:
				return (-6, f"pot {c.control}: no control")
			steps = c.arg // 3 if c.flags & 4 else c.arg
			return self._step(key, steps or (1 if c.arg > 0 else -1)) if c.arg else None
		if cmd == S.CMD_DETAIL_CLOSE:
			self.events.append(("detail_close",))
			self.close_detail()
			return None
		if cmd == S.CMD_REQUEST_PAINT:
			for k in ([c.control] if c.control else self.watched):
				self.paint[k] = self.paint.get(k, 0) + 1000
			self.events.append(("request_paint", c.control))
			return None
		names = {S.CMD_TOUCH_POT: "touch_pot", S.CMD_SWITCH_POT: "switch_pot", S.CMD_SET_ACTIVE_VALUE:
				 "set_active_value", S.CMD_STEP_ACTIVE_VALUE: "step_active_value", S.CMD_TOUCH_CONTROL:
				 "touch_control", S.CMD_POT_CONTROL: "pot_control", S.CMD_SWITCH_CONTROL: "switch_control"}
		if cmd in names:
			ev = (names[cmd], c.control, c.arg, c.flags)
			if cmd == S.CMD_TOUCH_CONTROL:
				ev = (names[cmd], c.control, c.arg, c.arg2, round(c.value, 1), round(c.y, 1))     # (arg2: touch id)
			elif cmd == S.CMD_POT_CONTROL:
				ev = (names[cmd], c.control, c.arg, c.arg2, c.arg3)                             # (delta, pot, event)
			self.events.append(ev)
			return None
		return (ANTON_ENOTIMPL, f"unknown command {cmd}")


def load_views(path):
	with open(path, encoding="utf-8") as f:
		return json.load(f)


def fixture_publisher(views, detail=None, frames=None, clock=time.monotonic, **kw):
	"""A Publisher over a FixtureModel (started)"""
	model = FixtureModel(views, detail=detail, frames=frames, clock=clock)
	return Publisher(model, clock=clock, **kw).start()
