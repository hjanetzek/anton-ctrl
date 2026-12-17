#!/usr/bin/python3
# -*- coding: utf-8 -*-
# ******************************************************************************
# ZYNTHIAN PROJECT: Anton's LV2 plugin widget (a uniwidgets declaration, API 0.8)
#
# docs/lv2-plugin-plan.md P2, docs/lv2-shm-protocol.md (protocol 1.1). anton.lv2
# publishes its slot's UI state in /dev/shm/anton_<pid>_<slot>; this widget
# shows it in zynthian's Tk and Qt UIs and in uniwidgets' standalone runner,
# laid out as zynthian's Grid shows an in-process Anton source:
#
#   - the page tabs (the source's pages; detail pages are panels, not tabs),
#     the status at the right of them (waiting, loading, not responding,
#     display only, another UI choosing the page, the plugin's last error);
#   - the page's grid (anton_grid.view_grid: the cells with their spans, the
#     group label bands, a Mini preset's 4 x 2 grid and context buttons):
#     numbers and lists as knobs, two-entry lists and toggle pads as toggles,
#     momentary pads as momentary keys in the pad's own colour, envelopes a
#     knob per stage, Lua widgets as zw.DisplayList (touches to
#     anton_touch_control, a switch callback's widget to anton_switch_control);
#   - the detail page (the view's "overlay") framed over the page, as the unit
#     and zynthian's Grid show it; BACK closes it (anton_detail_close).
#
# Pages: with a protocol 1.1 plugin (PAGE_VIEWS) the widget watches its page
# tabs (prefetch), so every tab's view is live in the shared memory: a tab
# switch shows the cached page at once (its entry, fresh by its stamp; a stale
# one is shown until the plugin republishes it), the source's current page is
# followed as anton_shm.followed says (§12.3), and the grid is rebuilt only when
# the shown page's layout_gen moves or another page shows (a recolour or a name
# only relabels). A 1.0 plugin: VIEW and DETAIL_VIEW, the block's page.
#
# Values come from the views and the VALUES ring (anton_shm.Viewer); a control is
# a zw.Virtual whose user changes go back as commands: a touch or a drag
# anton_set_value; zynthian's knobs anton_turn_pot (3 knob steps a detent,
# ANTON_POT_KNOB_STEPS, touched while turning) on the controls the view's
# "knobs" name, else anton_step_value; a knob push on a control with a switch
# callback anton_switch_control. The encoder groups are the Grid's: four
# columns of a row, then the rest. No MIDI learn (Anton has its own mapping).
#
# Colours: as zynthian's Qt Grid colours Anton pages (zynthian-ui ThemeBase.qml
# Theme.paletteColor, GridWidgetCell.qml): a control's, group's or pad's colour
# that is one of the editor's six (FFFFFF, F45C51, F49500, 529DEC, 03A598,
# C44795) is the theme's palette role (palette_white .. palette_purple), an
# empty one palette_white, any other as it is (Step Seq's 5A5A5A); the cells on
# palette_background (the theme's panel). Lua widgets: palette indices 0..5 the
# palette roles, 16 (BACKGROUND) the cell's background, ARGB as it is
# (zw.DisplayList's default palette). The roles are uniwidgets API 0.9; an older
# uniwidgets (0.3.0, API 0.8) gets the preset's own colours instead (the hexes,
# the cells on panel). ANTON_WIDGET_PALETTE=raw (or a subclass with palette =
# False): always the preset's own colours.
#
# Shown only while zynthian ticks it: its reader block's heartbeat stops when
# the widget is hidden (the plugin then stops publishing frames), and when the
# ticks come back it shows its page again and asks for fresh frames.
#
# Environment (development, tests): ANTON_SHM_DIR (default /dev/shm),
# ANTON_SHM_SLOT (the slot; default: the only file of the plugin's pid).
# ******************************************************************************

import importlib
import importlib.util
import os
import struct
import sys
import weakref

import uniwidgets as zw

API = (0, 8)


def _load(name):
	"""A pure-Python module of zynlibs/anton: the bundle's own copy (beside this file, the protocol
	the plugin speaks), else the source tree's (plugins/lv2/widget -> zynlibs/anton), else an
	installed one"""
	if name in sys.modules:
		return sys.modules[name]
	here = os.path.dirname(os.path.abspath(__file__))
	for d in (here, os.path.join(here, os.pardir, os.pardir, os.pardir, "zynlibs", "anton")):
		path = os.path.join(d, name + ".py")
		if os.path.isfile(path):
			spec = importlib.util.spec_from_file_location(name, path)
			mod = importlib.util.module_from_spec(spec)
			sys.modules[name] = mod
			try:
				spec.loader.exec_module(mod)
			except Exception:
				sys.modules.pop(name, None)
				raise
			return mod
	for qual in (name, "zynlibs.anton." + name):
		try:
			return importlib.import_module(qual)
		except ImportError:
			pass
	raise ImportError(f"anton widget: no {name}.py")


try:        # (a uniwidgets whose Momentary takes colour sources: pads recolour without a rebuild)
	zw.Momentary("_", color=lambda: "active")
	DYNAMIC_COLOURS = True
except (TypeError, ValueError):
	DYNAMIC_COLOURS = False

A = _load("anton_shm")
G = _load("anton_grid")

# ANTON_TOUCH_* and ANTON_POT_* (include/anton.h)
TOUCH = {"down": 1, "move": 2, "up": 3, "long": 4, "click": 5, "double": 6}
POT_TOUCH_DOWN, POT_CHANGE, POT_TOUCH_UP, POT_TURN, POT_TURN_FINE = 1, 2, 3, 4, 5
POT_FINE, POT_WITH_TOUCH, POT_KNOB_STEPS = 1, 2, 4
STEPS_PER_DETENT = 3            # knob steps (1/64 turn) a detent of zynthian's encoders (anton.h's advice)
POT_TOUCH_S = 0.6               # a pot turned by an encoder is touched until this long after its last turn
RESHOW_GAP = 0.5                # ticks missing this long: the widget was hidden (show the page again)
ERROR_SHOWN_S = 6.0

# the named colours (docs/display-list.md "Colours and the palette"; the editor's six, in palette
# order 0..5) -> the theme's palette roles (uniwidgets API 0.9), as zynthian-ui's Theme.paletteColors
PALETTE = {"FFFFFF": "palette_white", "F45C51": "palette_red", "F49500": "palette_orange", "529DEC": "palette_blue",
           "03A598": "palette_green", "C44795": "palette_purple"}
# the uniwidgets has the palette roles (API 0.9): else the preset's own colours (the hexes)
PALETTE_ROLES = all(r in getattr(zw, "ROLES", ()) for r in PALETTE.values()) and \
	"palette_background" in getattr(zw, "ROLES", ())
# a Lua widget's palette without the roles: the named colours as they are (16: the cell's bg)
RAW_LIST_PALETTE = {i: zw.Color("#" + h.lower()) for i, h in enumerate(PALETTE)}

# widget rates by the frame's size (the ED header's op count, its BITMAP flag): what a Pi 4 class
# CPU decodes and draws in Python per frame (uniwidgets api.md "Display lists": 0.3-1.5 ms for
# tens of ops, ~8 ms at 150, ~75 ms at the 4096 op cap)
RATES = ((64, 30), (400, 20), (1500, 10))
RATE_BITMAP, RATE_HUGE = 10, 5

# the reference layout (zw.Free units): the grid's width; a row's height follows from the area's
# aspect, a band over each row for the group labels
REF_W = 1000.0
BODY_ASPECT = 2.05              # zynthian's widget area at 800 x 480 without the controller column, below the tabs
BAND = 0.2                      # of a row: the group label band
GAP = 6.0


def _hex(c):
	c = str(c or "FFFFFF").lstrip("#").upper()
	return c if len(c) == 6 else "FFFFFF"


def widget_rate(data):
	"""The frames a second a display list of this size deserves (its header: op count at 8,
	flags at 12, bit 0 BITMAP)"""
	if len(data) < 16:
		return RATES[0][1]
	ops = struct.unpack_from("<I", data, 8)[0]
	flags = struct.unpack_from("<H", data, 12)[0]
	if flags & 1:
		return RATE_BITMAP
	for limit, rate in RATES:
		if ops <= limit:
			return rate
	return RATE_HUGE


class Cv(zw.Virtual):
	"""A control value of the page as a virtual controller: (control, value id), its kind
	("number", "list", "toggle", "trigger", "switch"), a list's item values. A knob's detents go
	to the widget (pots, steps) instead of being nudged here"""

	def __init__(self, owner, key, cid, vid, kind, items=None, pot=None, **kw):
		self.owner, self.cid, self.vid, self.kind, self.items, self.pot = owner, cid, vid, kind, items, pot
		super().__init__(key, **kw)

	def nudge(self, val, send=True, fine=False):
		if not val:
			return False
		if not send:
			return super().nudge(val, send, fine)
		owner = self.owner()
		if owner is None:
			return False
		owner.knob_turn(self, int(val) if abs(val) >= 1 else (1 if val > 0 else -1), fine)
		return True

	def to_anton(self, v):
		"""A virtual value as anton_set_value's display value"""
		if self.kind == "list":
			i = min(len(self.items) - 1, max(0, int(round(v))))
			return self.items[i]
		return v

	def from_anton(self, display):
		if self.kind == "list":
			best = min(range(len(self.items)), key=lambda i: abs(float(self.items[i]) - display)) if self.items else 0
			return float(best)
		return display


def _value_kind(c, v):
	"""(kind, Virtual arguments) of a page view control's value"""
	vmin, vmax = v.get("min", 0), v.get("max", 127)
	try:
		vmin, vmax = float(vmin), float(vmax)
	except (TypeError, ValueError):
		vmin, vmax = 0.0, 127.0
	items = v.get("items") or None
	if items:
		vals = [it.get("value") for it in items]
		labels = [str(it.get("label", it.get("value"))) for it in items]
		if len(labels) == 1:
			labels, vals = labels + [labels[0] + " "], vals + vals
		return "list", dict(labels=labels, ticks=list(range(len(labels))), integer=True), vals
	ctype, mode = c.get("type"), c.get("mode")
	if ctype == "pad" and mode == "momentary":
		return "trigger", dict(lo=vmin, hi=vmax, integer=True), None
	if ctype == "pad" or ((vmin, vmax) == (0, 1) and mode == "toggle"):
		return "toggle", dict(lo=vmin, hi=vmax, toggle=True), None
	integer = all(float(x).is_integer() for x in (vmin, vmax)) and isinstance(v.get("value", 0), int)
	return "number", dict(lo=vmin, hi=vmax, integer=integer), None


class Anton(zw.Widget):
	title = "ANTON"
	sidebar = False                 # the grid takes the width (zynthian hides its controller column)
	margin = 2
	nav = zw.Nav(updown="tab", leftright="group")
	tab = zw.state(0)               # the page tab shown (index into self.tabs)
	rev = zw.state(0)               # moves when the grid's shape changed (a rebuild)
	palette = None                  # None: the named colours mapped to the theme; False: the preset's own colours
	shm_dir = None                  # None: $ANTON_SHM_DIR, else /dev/shm
	slot = None                     # None: $ANTON_SHM_SLOT, else found (the only file of the pid)
	prefetch = "tabs"               # 1.1: the pages watched besides the shown one: "tabs", "neighbours", "none"

	def __init__(self):
		self.viewer = None
		self.pid = None
		self.tabs = []              # [(page id, name)] of the navigation (no detail pages)
		self.want = 0               # the page asked for (0: the source's current one)
		self.current = None         # PAGES' current page, as last seen
		self.page = None            # the GridPage shown
		self.detail = None          # the detail page's GridPage, None
		self.panel = None           # its panel on the grid (row, column, columns, rows)
		self.cells = []             # [(GridCell, detail?)] placed
		self.knobs = {}             # (control, value id) -> pot: the view's "knobs" (the source's current page)
		self.cv = {}                # key -> Cv (kept across pages: the same objects again)
		self.by_value = {}          # (control, value id) -> Cv
		self.texts = {}             # (control, value id) -> (display, text) the library gave
		self.texters = {}           # (control, value id) -> its text function (one per key: Cv.update sees no change)
		self.colors = {}            # control id -> "RRGGBB" (the view's, moves without a rebuild)
		self.fgen = {}              # control id -> frame counter (zw.DisplayList's gen)
		self.rates = {}             # control id -> wanted widget rate
		self.rate = 0
		self.status = ("", None)
		self.error_until = 0.0
		self.pot_touch = {}         # pot -> time its touch ends
		self.t_tick = None
		self._tabbing = False
		self._shape = None
		self._ids = None            # (page id, detail page id) shown
		self.rebuilds = 0           # the grid recomputed (a new page or layout_gen)
		self.retakes = 0            # views taken without a recompute (values, colours, names)
		self._finalizer = None
		env = os.environ.get("ANTON_WIDGET_PALETTE", "")
		if env == "raw":
			self.palette = False

	# ---- the attachment ----------------------------------------------------------------------------

	def _dir(self):
		return self.shm_dir or os.environ.get("ANTON_SHM_DIR") or A.SHM_DIR

	def _slot(self):
		if self.slot is not None:
			return self.slot
		s = os.environ.get("ANTON_SHM_SLOT")
		return int(s) if s not in (None, "") else None

	def _attach(self, pid):
		self._release()
		self.pid = pid
		if pid is None:
			return
		self.viewer = A.acquire(pid, self._slot(), shm_dir=self._dir(), clock=self.now)
		self._finalizer = weakref.finalize(self, self.viewer.release)
		self._show()

	def _release(self):
		if self._finalizer is not None:
			self._finalizer()
			self._finalizer = None
		self.viewer = None

	def _show(self):
		if self.viewer is not None:
			self.viewer.watch(self._prefetch())
			self.viewer.show(page=self.want, widgets=A.WIDGETS_PAGE, widget_rate=self.rate)

	def _prefetch(self):
		"""The pages watched (1.1): the tabs, or the shown page's neighbours, or none"""
		ids = [t[0] for t in self.tabs]
		if self.prefetch == "tabs":
			return ids
		if self.prefetch == "neighbours" and ids:
			cur = self._shown_page()
			i = ids.index(cur) if cur in ids else 0
			return ids[max(0, i - 1):i + 2]
		return ()

	def _v11(self):
		return self.viewer is not None and self.viewer.has_page_views

	def _shown_page(self):
		"""The page id shown: the tab asked for, else the source's current page (as followed)"""
		v = self.viewer
		if self.want:
			return self.want
		if v is None:
			return None
		if self._v11():
			return v.followed
		return v.view_meta.page if v.view_meta is not None else self.current

	# ---- the tick: poll the shared memory ----------------------------------------------------------

	def tick(self, now):
		pid = self.plugin_pid()
		if pid != self.pid or self.viewer is None and pid is not None:
			self._attach(pid)
			self._reset_page()
		if self.viewer is None:
			self._set_status("no plugin process", "warning")
			self.t_tick = now
			return
		if self.t_tick is not None and now - self.t_tick > RESHOW_GAP:
			# (hidden meanwhile: the heartbeat stopped, the plugin stopped publishing frames and,
			# 1.1, serving the watched pages: watched again, shown from the cache until refreshed)
			self._show()
			self.viewer.request_paint(0)
		self.t_tick = now
		ch = self.viewer.poll(now)
		if ch:
			self._take(ch, now)
		self._pot_touches(now)
		self._update_status(now)

	def _take(self, ch, now):
		v = self.viewer
		k = ch.kinds
		if "detach" in k or "attach" in k:
			self._reset_page()
			if "attach" in k:
				self._show()
		if "pages" in k or "attach" in k:
			self._take_pages()
		if self._v11():
			if "follow" in k and self.prefetch == "neighbours":
				v.watch(self._prefetch())
			s = self._shown_page()
			d = self._ids[1] if self._ids else None
			if ch.page_views:
				sv = v.view_of(s)                      # (the detail page its overlay shows)
				ov = sv.get("overlay") if sv else None
				d = ov.get("page") if isinstance(ov, dict) else d
			if ch.page_views & {s, d} or k & {"follow", "attach", "block", "pages"} or \
					k & {"view", "detail"} and v.page_meta(s) is None:
				self._take_view(bool(ch.page_layouts & {s, d}) or "attach" in k)
		elif k & {"view", "layout", "detail", "detail_layout", "attach", "block"}:
			self._take_view(bool(k & {"layout", "detail_layout", "attach"}))
		if ch.values:
			for key in ch.values:
				self._value(key)
		if ch.frames:
			self._take_frames(ch.frames)
		if "error" in k and v.error is not None:
			self.error_until = now + ERROR_SHOWN_S

	def _reset_page(self):
		self.tabs, self.page, self.detail, self.panel, self.cells = [], None, None, None, []
		self.knobs, self.by_value, self.current = {}, {}, None
		self.rates, self.rate = {}, 0
		self._shape = None
		self._ids = None
		self.set_virtuals([])
		self.rev += 1

	def _take_pages(self):
		pages = self.viewer.pages or {}
		tabs = [(p.get("id"), (p.get("name") or "").strip() or f"Page {p.get('id')}")
				for p in pages.get("pages") or () if not p.get("detail") and not p.get("hidden")]
		cur = pages.get("current")
		if cur != self.current:
			if self.current is not None and self.want not in (0, cur):
				self.want = 0       # (the source switched pages: follow it, as the unit does)
				self._show()
			self.current = cur
		if tabs != self.tabs:
			self.tabs = tabs
			self.rev += 1
			if self._v11():
				self.viewer.watch(self._prefetch())
		self._sync_tab()

	def _sync_tab(self):
		"""The tab of the page shown"""
		page_id = self.page.page_id if self.page is not None else (self.want or self.current)
		ids = [t[0] for t in self.tabs]
		if page_id in ids and ids.index(page_id) != self.tab:
			self._tabbing = True
			try:
				self.tab = ids.index(page_id)
			finally:
				self._tabbing = False

	@zw.on_state("tab")
	def _tab_picked(self, name, value):
		if self._tabbing or not self.tabs:
			return
		i = max(0, min(len(self.tabs) - 1, int(value)))
		page_id = self.tabs[i][0]
		if page_id != self.want:
			self.want = page_id
			self._show()
			if self._v11() and self.viewer.view_of(page_id) is not None:
				self._take_view(True)       # (the cached page at once: no round trip, §12)

	def _views(self):
		"""(page view, detail view or None, (page id, detail page id)) to show"""
		v = self.viewer
		if self._v11():
			s = self._shown_page()
			view = v.view_of(s)
			ov = view.get("overlay") if view else None
			d = ov.get("page") if isinstance(ov, dict) else None
			dview = v.view_of(d) if d is not None else None
			return view, dview, (s, d if dview is not None else None)
		view = v.view
		ov = view.get("overlay") if view else None
		dview = v.detail if isinstance(ov, dict) else None
		if dview is not None and (dview.get("page") or {}).get("id") != ov.get("page"):
			dview = None                # (VIEW's overlay can come a few ms before its DETAIL_VIEW)
		return view, dview, ((view or {}).get("page", {}).get("id"),
							 (dview or {}).get("page", {}).get("id") if dview else None)

	def _take_view(self, layout):
		"""The shown page's view (and its detail's): the grid recomputed when another page shows
		or its layout moved, else only colours, names and knobs (no Tk rebuild)"""
		v = self.viewer
		view, dview, ids = self._views()
		if not layout and ids == self._ids and self.page is not None and view:
			self.retakes += 1
			self.knobs = self._knobs_of(view, dview)
			self._take_colors(view, dview)
			self._relabel(view, dview)
			return
		self._ids = ids if view else None
		self.rebuilds += 1
		page = G.view_grid(view) if view else None
		detail = None
		panel = None
		if view and view.get("overlay") and dview:
			detail = G.view_grid(dview)
			panel = G.detail_place(view["overlay"], page.grid)
		self.knobs = self._knobs_of(view, dview if detail is not None else None)
		self.page, self.detail, self.panel = page, detail, panel
		self._sync_tab()
		cells = self._placed(page, detail, panel)
		shape = self._shape_of(cells)
		self._take_colors(view, dview if detail is not None else None)
		if shape != self._shape:
			self._shape = shape
			self.cells = cells
			self._virtuals(view, dview if detail is not None else None)
			self.rev += 1
		else:
			self._relabel(view, dview if detail is not None else None)
		self._show_rate()

	def _knobs_of(self, view, dview):
		knobs = {}
		for src in (dview, view):
			for kn in (src or {}).get("knobs") or ():
				cid, pot = kn.get("controlId"), kn.get("potId")
				if isinstance(cid, int) and cid and isinstance(pot, int):
					knobs.setdefault((cid, kn.get("valueId") or "value"), pot)
		return knobs

	def _placed(self, page, detail, panel):
		"""[(cell, in the detail?)]: the page's cells not under the panel, then the detail's in it"""
		if page is None:
			return []
		out = []
		for c in page.cells:
			if panel is not None and _overlaps(c, panel):
				continue
			out.append((c, False))
		if detail is not None:
			for c in detail.cells:
				if _inside(c, panel):
					out.append((c, True))
		return out

	def _shape_of(self, cells):
		p = self.page
		if p is None:
			return None
		btns = self._buttons()
		return (p.page_id, p.rows, tuple(sorted((p.grid or {}).items())), self.panel,
				tuple((c.kind, c.control, c.row, c.column, c.columns, c.rows, tuple(c.values), d) for c, d in cells),
				tuple(None if b is None else (b.kind, b.control, tuple(b.values)) for b in btns or ()),
				tuple(p.labels), self.detail.name if self.detail is not None else None)

	def _buttons(self):
		"""A Mini page's context buttons (the detail's while one shows)"""
		if self.detail is not None and self.detail.buttons is not None:
			return self.detail.buttons
		return self.page.buttons if self.page is not None else None

	def _take_colors(self, *views):
		moved = False
		for view in views:
			for c in (view or {}).get("controls") or ():
				if isinstance(c.get("id"), int):
					h = _hex(c.get("color"))
					moved |= self.colors.get(c["id"], h) != h
					self.colors[c["id"]] = h
		if moved and not DYNAMIC_COLOURS:
			self.rev += 1           # (fixed colours in the tree: rebuilt)

	# ---- virtual controllers -------------------------------------------------------------------------

	def _controls(self, *views):
		out = {}
		for view in views:
			for c in (view or {}).get("controls") or ():
				if isinstance(c.get("id"), int):
					out[c["id"]] = c
		return out

	def _virtuals(self, view, detail_view):
		controls = self._controls(view, detail_view)
		want = []
		by_value = {}
		cells = [c for c, _ in self.cells] + [b for b in self._buttons() or () if b is not None]
		for cell in cells:
			c = controls.get(cell.control)
			if c is None:
				continue
			if cell.kind == G.KIND_WIDGET:
				continue
			if not cell.values and cell.switch:
				# (a context button with only a switch callback: a key whose press is the push)
				cv = self._cv(f"sw{cell.control}", cell.control, "", "switch", None,
							  dict(lo=0, hi=1, integer=True, label=cell.name or "?"), cell.pot)
				want.append(cv)
				continue
			for key in cell.values:
				vdesc = next((x for x in c.get("values") or () if (x.get("id") or "value") == key[1]), None)
				if vdesc is None:
					continue
				kind, kw, items = _value_kind(c, vdesc)
				name = (c.get("name") or "").strip()
				if len(c.get("values") or ()) > 1 and cell.kind != G.KIND_ENVELOPE:
					name = f"{name} {key[1]}".strip()
				elif cell.kind == G.KIND_ENVELOPE:
					name = str(key[1]).upper()[:6]
				kw.update(label=name or "-", text=self._texter(key), default=None)
				cv = self._cv(_vkey(key), key[0], key[1], kind, items, kw, cell.pot)
				by_value[key] = cv
				want.append(cv)
		self.by_value = by_value
		for key in by_value:
			self._value(key)
		self.set_virtuals(want)

	def _cv(self, vkey, cid, vid, kind, items, kw, pot):
		cv = self.cv.get(vkey)
		if cv is None or cv.kind != kind or cv.items != items:
			cv = Cv(weakref.ref(self), vkey, cid, vid, kind, items=items, pot=pot, on_set=None, **kw)
			cv.on_set = lambda value, cv=cv: self.user_set_value(cv, value)
			self.cv[vkey] = cv
		else:
			cv.pot = pot
			cv.update(**{k: v for k, v in kw.items() if k not in ("default",)})
		return cv

	def _relabel(self, view, detail_view):
		"""A view of the same shape: names may have changed (a virtual's label rebuilds itself)"""
		controls = self._controls(view, detail_view)
		for key, cv in self.by_value.items():
			c = controls.get(key[0])
			if c is None:
				continue
			name = (c.get("name") or "").strip()
			if len(c.get("values") or ()) > 1:
				name = f"{name} {key[1]}".strip()
			if cv.name != (name or "-") and cv.kind != "envelope":
				cv.update(label=name or "-")

	def _texter(self, key):
		"""The text function of a value: the same object for a key every time, so _virtuals' update(text=...) is no
		change (a new closure would bump the Virtual's gen and rebuild the tree on each pass)"""
		fn = self.texters.get(key)
		if fn is not None:
			return fn
		def text(value, key=key):
			cv = self.by_value.get(key)
			if cv is None or cv.kind == "list":
				return None
			t = self.texts.get(key)
			if t is not None and abs(t[0] - cv.to_anton(value)) < 1e-6 and t[1]:
				return t[1]
			return None
		self.texters[key] = text
		return text

	def _value(self, key):
		val = self.viewer.values.get(key) if self.viewer is not None else None
		if val is None:
			return
		self.texts[key] = (val.display, val.text)
		cv = self.by_value.get(key)
		if cv is not None:
			cv.update(value=cv.from_anton(val.display))
			cv.text_serial = getattr(cv, "text_serial", 0) + 1
			cv.is_dirty = True

	# ---- commands ------------------------------------------------------------------------------------

	def user_set_value(self, cv, value):
		"""A touch, a drag, a key (the virtual's on_set)"""
		v = self.viewer
		if v is None:
			return
		if cv.kind == "switch":
			v.switch_control(cv.cid, value >= 0.5, pot=cv.pot or 0)
			return
		v.set_value(cv.cid, float(cv.to_anton(value)), cv.vid)

	def knob_turn(self, cv, steps, fine=False):
		"""A detent of zynthian's knobs (Cv.nudge): the pot when the control is on one of the
		source's current knobs, else a step of the value"""
		v = self.viewer
		if v is None:
			return
		pot = self.knobs.get((cv.cid, cv.vid)) if cv.kind != "switch" else None
		if pot is not None:
			now = self.now()
			if pot not in self.pot_touch:
				v.touch_pot(pot, True)
			self.pot_touch[pot] = now + POT_TOUCH_S
			v.turn_pot(pot, steps * STEPS_PER_DETENT, POT_KNOB_STEPS | (POT_FINE if fine else 0))
		elif cv.kind == "switch":
			return
		else:
			v.step_value(cv.cid, steps, cv.vid)

	def _pot_touches(self, now):
		for pot, end in list(self.pot_touch.items()):
			if now >= end:
				del self.pot_touch[pot]
				if self.viewer is not None:
					self.viewer.touch_pot(pot, False)

	def switch(self, i, t):
		"""A knob push on a control with a switch callback: anton_switch_control (down and up:
		zynthian reports the push when it is let go); everything else stays zynthian's"""
		if i not in (0, 1, 2, 3) or self.viewer is None:
			return False
		cv = self._knob_cv(i)
		if cv is None or cv.kind == "switch" or not self._has_switch(cv.cid):
			return False
		pot = cv.pot or self.knobs.get((cv.cid, cv.vid)) or 0
		self.viewer.switch_control(cv.cid, True, pot=pot)
		self.viewer.switch_control(cv.cid, False, pot=pot)
		return True

	def _knob_cv(self, i):
		rt = self._rt
		if not rt.groups or rt.group >= len(rt.groups):
			return None
		syms = rt.groups[rt.group]
		return self.cv.get(syms[i]) if i < len(syms) else None

	def _has_switch(self, cid):
		return any(c.control == cid and c.switch for c, _ in self.cells) or \
			any(b is not None and b.control == cid and b.switch for b in self._buttons() or ())

	def cuia_back(self, params=None):
		if self.viewer is not None and self.detail is not None and self.viewer.full:
			self.viewer.detail_close()
			return True
		return False

	def tap_switch(self, cell):
		"""A tap on a control with a switch callback: its push (as the unit's knob push)"""
		if self.viewer is not None:
			pot = cell.pot or 0
			self.viewer.switch_control(cell.control, True, pot=pot)
			self.viewer.switch_control(cell.control, False, pot=pot)

	# ---- Lua widgets ---------------------------------------------------------------------------------

	def _take_frames(self, controls):
		for cid in controls:
			self.fgen[cid] = self.fgen.get(cid, 0) + 1
			fr = self.viewer.frames.get(cid)
			if fr is not None:
				self.rates[cid] = widget_rate(fr.data)
		self._show_rate()

	def _show_rate(self):
		shown = {c.control for c, _ in self.cells if c.kind == G.KIND_WIDGET}
		rates = [r for cid, r in self.rates.items() if cid in shown]
		rate = min(rates) if rates else 0
		if rate != self.rate:
			self.rate = rate
			self._show()

	def frame_source(self, cid):
		def source(cid=cid):
			v = self.viewer
			fr = v.frames.get(cid) if v is not None else None
			if fr is None or not fr.data:
				return None
			return self.fgen.get(cid, 0), fr.data
		return source

	def touch_source(self, cell):
		touch = bool(cell.entry.get("touch_callback"))
		switch = bool(cell.switch)

		def on_touch(event, x, y, tid, cid=cell.control, pot=cell.pot or 0):
			v = self.viewer
			if v is None or not v.full:
				return
			if touch:
				ev = TOUCH.get(event)
				if ev is not None:
					v.touch_control(cid, ev, x, y, touch_id=tid)
			elif switch and event in ("down", "up"):
				v.switch_control(cid, event == "down", pot=pot)
		return on_touch if (touch or switch) else None

	# ---- status ------------------------------------------------------------------------------------

	def _set_status(self, text, role):
		if (text, role) != self.status:
			self.status = (text, role)
			self.rev += 1

	def _update_status(self, now):
		v = self.viewer
		if v is None:
			return
		if not v.attached:
			return self._set_status(f"waiting for the plugin (pid {self.pid})", "warning")
		if not v.responding:
			return self._set_status("not responding", "alert")
		if v.status & A.STATUS_LOADING:
			return self._set_status("loading", "warning")
		if v.status & A.STATUS_NO_PRESET:
			return self._set_status("no preset", "warning")
		if v.error is not None and now < self.error_until:
			return self._set_status(f"error: {v.error.text or v.error.code}", "alert")
		if not v.full:
			return self._set_status("display only", "warning")
		if self.want and v.view_meta is not None and not v.view_served and v.view_of(self.want) is None:
			return self._set_status("page: other UI", "label")
		self._set_status("", None)

	# ---- the tree ------------------------------------------------------------------------------------

	def _mapped(self):
		"""The editor's colours as the theme's palette roles (else the preset's own)"""
		return self.palette is not False and PALETTE_ROLES

	def cell_bg(self):
		"""A cell's background (the Grid's paletteBackground: the theme's panel)"""
		return "palette_background" if PALETTE_ROLES else "panel"

	def list_palette(self):
		"""zw.DisplayList's palette: None (the default, the palette roles), else the named colours
		as they are; False (raw): the list's own"""
		if self.palette is False:
			return False
		return None if PALETTE_ROLES else dict(RAW_LIST_PALETTE)

	def color_of(self, cid):
		"""A control's colour as a role (the palette mapped) or a zw.Color"""
		h = _hex(self.colors.get(cid, "FFFFFF"))
		if self._mapped() and h in PALETTE:
			return PALETTE[h]
		return zw.Color("#" + h.lower())

	def build(self):
		_ = self.rev
		names = [n for _, n in self.tabs] or ["ANTON"]
		text, role = self.status
		head = [zw.TabBar(names, bind="tab", weight=8)]
		if text:
			head.append(zw.Label(text.upper(), role=role or "text", size=0.5, align="right", weight=3))
		head.append(zw.NativeButton("Z"))
		header = zw.Row(*head, weight=1)
		if self.page is None or not (self.cells or self._buttons()):
			msg = "ANTON: " + (text or ("empty page" if self.page is not None else "waiting for the page"))
			return zw.Column(header, zw.Label(msg, role=role or "label", size=0.4, align="center", weight=10))
		return zw.Column(header, self._body(), gap=4)

	def _body(self):
		p = self.page
		cols = max(1, p.grid.get("columns", 6))
		rows = max(1, p.rows if not p.mini else p.grid.get("rows", 2))
		if self.panel is not None:
			rows = max(rows, self.panel[0] + self.panel[3])
		btns = self._buttons()
		units = rows + (0.6 if btns else 0)
		H = REF_W / BODY_ASPECT
		rh = H / units
		cw = REF_W / cols
		self._geom = (cw, rh, rows, cols)
		kids = [zw.Place(zw.Canvas(self.draw_backdrop, fps=10, gen=lambda: (self.rev, self.status)), 0, 0, REF_W, H)]
		for cell, in_detail in self.cells:
			kids += self._cell(cell, in_detail, cw, rh)
		if btns:
			bh = rh * 0.6 - GAP
			for i, b in enumerate(btns):
				if b is None:
					continue
				x = i * cw + GAP / 2
				kids += self._control(b, x, rows * rh + GAP / 2, cw - GAP, bh, "btn")
		return zw.Free(REF_W, H, *kids, weight=10)

	def _cell_rect(self, cell, cw, rh):
		band = rh * BAND
		x = cell.column * cw + GAP / 2
		y = cell.row * rh + band
		return x, y, cell.columns * cw - GAP, cell.rows * rh - band - GAP / 2

	def _group(self, cell, in_detail):
		cols = self._geom[3]
		window = cell.column // 4 if cols > 4 else 0
		return f"{'d' if in_detail else 'p'}{cell.row}.{window}"

	def _cell(self, cell, in_detail, cw, rh):
		x, y, w, h = self._cell_rect(cell, cw, rh)
		if cell.kind == G.KIND_WIDGET:
			on_touch = self.touch_source(cell)
			return [zw.Place(zw.DisplayList(self.frame_source(cell.control), fps=30, palette=self.list_palette(),
											on_touch=on_touch, bg=self.cell_bg()), x, y, w, h)]
		if cell.kind == G.KIND_ENVELOPE:
			out = []
			sw = w / max(1, len(cell.values))
			for k, key in enumerate(cell.values):
				cv = self.by_value.get(key)
				if cv is None:
					continue
				g = f"{'d' if in_detail else 'p'}{cell.row}.{(cell.column + k) // 4 if self._geom[3] > 4 else 0}"
				out.append(zw.Place(zw.Knob(cv.symbol, label=cv.name, accent=self.color_of(cell.control), group=g),
									x + k * sw, y, sw, h))
			return out
		return self._control(cell, x, y, w, h, self._group(cell, in_detail))

	def _control(self, cell, x, y, w, h, group):
		if not cell.values and cell.switch:
			cv = self.cv.get(f"sw{cell.control}")
			if cv is None:
				return []
			return [zw.Place(zw.Momentary(cv.symbol, label=cell.name or "-", color=self._col(cell.control),
										  accent=self._col(cell.control), led=40, latch=False, group=group),
							 x, y, w, h)]
		cv = self.by_value.get(cell.values[0]) if cell.values else None
		if cv is None:
			return []
		tap = (lambda cell=cell: self.tap_switch(cell)) if cell.switch else None
		accent = self.color_of(cell.control)
		if cv.kind == "trigger":
			node = zw.Momentary(cv.symbol, label=cv.name, value=cv.value_max, color=self._col(cell.control),
								accent=self._col(cell.control), led=lambda cv=cv: 255 if cv.value > cv.value_min else 150,
								latch=False, face="panel", group=group)
		elif cv.kind == "toggle" or (cv.kind == "list" and len(cv.labels or ()) == 2):
			node = zw.Toggle(cv.symbol, label=cv.name, accent=accent, group=group, on_tap=tap)
		else:
			node = zw.Knob(cv.symbol, label=cv.name, accent=accent, group=group, on_tap=tap)
		return [zw.Place(node, x, y, w, h)]

	def _col(self, cid):
		"""A momentary's colour: a source (read every tick) where uniwidgets takes one"""
		if not DYNAMIC_COLOURS:
			return self.color_of(cid)

		def col(cid=cid):
			return str(self.color_of(cid))
		return col

	def draw_backdrop(self, g, node):
		"""The cells' panels, the group label bands, the detail panel's frame"""
		if self.page is None:
			return
		cw, rh, rows, cols = self._geom
		sx, sy = g.w / REF_W, g.h / (REF_W / BODY_ASPECT)
		band = rh * BAND
		dim = self.panel is not None
		for cell, in_detail in self.cells:
			x, y, w, h = self._cell_rect(cell, cw, rh)
			g.rect(x * sx, y * sy, w * sx, h * sy, role=self.cell_bg(), radius=int(4 * sx))
		for row, c0, c1, name in self.page.labels:
			if dim and self.panel[0] <= row < self.panel[0] + self.panel[3]:
				continue
			grp = next((gr for gr in self.page.groups if gr["row"] == row and gr["column"] == c0), None)
			kw = self._colour_kw(grp["color"] if grp else "FFFFFF")
			x0, x1 = c0 * cw + GAP, (c1 + 1) * cw - GAP
			yl = row * rh + band - 2
			g.line(x0 * sx, yl * sy, x1 * sx, yl * sy, width=1, **kw)
			g.text(x0 * sx, (row * rh + band * 0.45) * sy, name, size=0.8, anchor="w", bold=True, **kw)
		if self.panel is not None:
			r, c, ncol, nrow = self.panel
			x0, y0 = (c * cw + 1) * sx, (r * rh + 1) * sy
			x1, y1 = ((c + ncol) * cw - 1) * sx, ((r + nrow) * rh - 1) * sy
			kw = self._colour_kw("F45C51")
			for a, b, cc, d in ((x0, y0, x1, y0), (x1, y0, x1, y1), (x1, y1, x0, y1), (x0, y1, x0, y0)):
				g.line(a, b, cc, d, width=2, **kw)
			if self.detail is not None:
				g.text(x0 + 8 * sx, (r * rh + band * 0.45) * sy, self.detail.name, size=0.8, anchor="w", bold=True,
					   **kw)

	def _colour_kw(self, hexc):
		"""draw keyword arguments for a preset colour: its theme role, or the colour itself"""
		h = _hex(hexc)
		if self._mapped() and h in PALETTE:
			return {"role": PALETTE[h]}
		return {"color": zw.Color("#" + h.lower())}


def _vkey(key):
	cid, vid = key
	return f"c{cid}" if vid == "value" else f"c{cid}.{vid}"


def _overlaps(cell, panel):
	r, c, ncol, nrow = panel
	return not (cell.row + cell.rows <= r or cell.row >= r + nrow or cell.column + cell.columns <= c or
				cell.column >= c + ncol)


def _inside(cell, panel):
	r, c, ncol, nrow = panel
	return r <= cell.row and cell.row + cell.rows <= r + nrow and c <= cell.column and \
		cell.column + cell.columns <= c + ncol


zynthian_widget_anton = zw.export(Anton)
