#!/usr/bin/python3
# -*- coding: utf-8 -*-
# ******************************************************************************
# ZYNTHIAN PROJECT: Anton page views as grid pages (the reader's grid model)
#
# docs/lv2-shm-protocol.md §8.4: the reader computes the grid from the page
# view JSON (anton_page_view, byte for byte what the shm VIEW carries): cells
# with their spans, the groups, an Electra One Mini preset's 4 x 2 grid and
# context buttons, the detail panel, Lua widget spans and knobs. Lifted from
# zynthian-ui's in-process engine and Grid model (zyngine/zynthian_engine_anton.py:
# native_pages, page_groups, group_place, page_grid, detail_place, native_shape,
# native_colors; zyngui/zynthian_grid_model.py: build_native_pages' placement,
# widget_span, widget_pot) without zctrls: a cell names its values by
# (control id, value id), so the shm reader (anton_shm.py) and the in-process
# engine can both feed it. Pure Python, standard library only, no Qt.
#
#   page = native_page(view)            one page view -> its native page (dict)
#   grid = grid_page(page)              -> cells placed on the page's grid (GridPage)
#   panel = detail_place(view["overlay"], page_grid(view))
# ******************************************************************************

import logging
import math

log = logging.getLogger("anton_grid")

# The mk2 editor's grid (tools/eproj_convert.py mk2_place): control row r at y 28 + 90 r, its group
# label band at y 6 + 90 r; column c at x 20 + 167 c (labels 14 + 167 c)
MK2_ROW_PITCH = 90
MK2_COLUMN_PITCH = 167
MK2_LABEL_X = 14
MK2_LABEL_Y = 6
MK2_GRID = (6, 6)
MK2_PITCH = (167.0, 90.0)       # a widget's bounds per cell (widget_span)
POT_COLUMNS = 6                 # the mk2's knobs a row (pots 1-6 upper, 7-12 lower)
GRID_MK2 = {"columns": 6, "rows": 6, "device": "mk2"}
MINI_GRID = (4, 2)
MINI_BUTTONS = 4                # an Electra One Mini preset's context buttons (pots 9-12)
GROUP_VARIANTS = ("default", "highlighted", "buttonlike")
ENVELOPE_TYPES = {"adsr": "adsr", "adr": "adr"}     # control types drawn as envelope cells
SKIP_TYPES = ("textBox", "text", "group")           # controls without values a cell shows

KIND_CONTROL = "control"
KIND_ENVELOPE = "envelope"
KIND_WIDGET = "widget"


def _int(x, default=0):
	try:
		return int(x)
	except (TypeError, ValueError):
		return default


def is_widget(control):
	"""A Lua widget (L3): a Custom control whose script gave it a paint callback"""
	return bool(control.get("custom")) and bool(control.get("hasPaint"))


def page_order(view):
	"""A page view's controls in the page's order (control set, row, column)"""
	return sorted(view.get("controls", []),
				  key=lambda c: (c.get("controlSetId", 1), (c.get("cell") or {}).get("row", 0),
								 (c.get("cell") or {}).get("column", 0), c.get("id", 0)))


def page_grid(view):
	"""A page view's grid (API 11 "grid"): {columns, rows, device}; the mk2's 6 x 6 without one"""
	grid = view.get("grid")
	if not isinstance(grid, dict):
		return dict(GRID_MK2)
	device = grid.get("device") if grid.get("device") in ("mk2", "mini") else "mk2"
	return {"columns": max(1, _int(grid.get("columns"), 6)), "rows": max(1, _int(grid.get("rows"), 6)),
			"device": device}


def group_place(bounds):
	"""A group label's place on the mk2 grid from its bounds [x, y, w, h]: (row, column, columns,
	rows) from 0; rows > 1: a frame over that many control rows, else a label over its columns"""
	try:
		x, y, w, h = (float(v) for v in bounds[:4])
	except (TypeError, ValueError):
		return None
	cols, rows = MK2_GRID
	row = max(0, min(rows - 1, int(round((y - MK2_LABEL_Y) / MK2_ROW_PITCH))))
	column = max(0, min(cols - 1, int(round((x - MK2_LABEL_X) / MK2_COLUMN_PITCH))))
	columns = max(1, min(cols - column, int(round((w + 9) / MK2_COLUMN_PITCH))))
	nrows = max(1, min(rows - row, int(round((h + 9) / MK2_ROW_PITCH))))
	return row, column, columns, nrows


def page_groups(view):
	"""A page view's shown, named groups: [{name, color, variant, row, column, columns, rows}] from
	0; their cell and span are the firmware's, else from the bounds (group_place)"""
	out = []
	for g in view.get("groups") or ():
		if not isinstance(g, dict) or not g.get("visible", True) or not str(g.get("name") or "").strip():
			continue
		cell, span = g.get("cell"), g.get("span")
		if isinstance(cell, dict) and isinstance(span, dict):
			row, column = max(0, _int(cell.get("row"), 1) - 1), max(0, _int(cell.get("column"), 1) - 1)
			columns, rows = max(1, _int(span.get("columns"), 1)), max(1, _int(span.get("rows"), 1))
		else:
			place = group_place(g.get("bounds"))
			if place is None:
				continue
			row, column, columns, rows = place
		variant = g.get("variant") if g.get("variant") in GROUP_VARIANTS else "default"
		out.append({"name": str(g["name"]).strip(), "color": str(g.get("color") or "FFFFFF").upper(),
					"variant": variant, "row": row, "column": column, "columns": columns, "rows": rows})
	return out


def control_values(c):
	"""The value ids a control's cell shows (none for text boxes and groups)"""
	if c.get("type") in SKIP_TYPES:
		return []
	out = []
	for v in c.get("values") or ():
		vid = v.get("id", "value") or "value"
		if vid not in out:
			out.append(vid)
	return out


def native_page(view):
	"""A page view as the unit shows it: {page_id, name, controls, groups, grid, buttons}. A
	control: {control, name, type, mode, color, row, column, columns, rows (its cell and span in
	the page's grid, from 0), values (its value ids), knob (the value its knob turns: its first
	input's, else the active one, else the first), pot (its first input's potId), switch (a
	script switch callback), widget (a Lua widget), bounds, span_px, inputs (a widget's)};
	invisible controls and controls without values (text boxes) are left out, unless a widget or
	a switch callback. grid: page_grid; buttons: a Mini preset's four context buttons (each a
	control as above with its slot 1-4 and pot 9-12, None for an empty slot), None for an mk2
	preset; their controls are not in controls, nor their label bands in groups."""
	page = view.get("page") or {}
	page_id = page.get("id")
	page_name = (page.get("name") or "").strip() or f"Page {page_id}"
	grid = page_grid(view)
	mini = grid["device"] == "mini"
	controls = []
	by_control = {}
	for c in page_order(view):
		cid = c.get("id")
		if not c.get("visible", True):
			continue
		values = control_values(c)
		widget = is_widget(c)
		switch = bool(c.get("hasSwitchCallback"))
		if not values and not widget and not switch:
			continue
		knob = None
		for vid in [i.get("valueId") for i in c.get("inputs") or []] + [c.get("activeValueId")]:
			if (vid or "value") in values:
				knob = vid or "value"
				break
		pot = next((i.get("potId") for i in c.get("inputs") or [] if isinstance(i.get("potId"), int)), None)
		cell = c.get("cell") or {}
		span = c.get("span") or {}
		row, column = max(0, _int(cell.get("row"), 1) - 1), max(0, _int(cell.get("column"), 1) - 1)
		entry = {"control": cid, "name": (c.get("name") or "").strip(), "type": c.get("type"),
				 "mode": c.get("mode"), "color": str(c.get("color") or "FFFFFF").upper(),
				 "row": row, "column": column,
				 "columns": max(1, _int(span.get("columns"), 1)), "rows": max(1, _int(span.get("rows"), 1)),
				 "values": values, "knob": knob or (values[0] if values else None),
				 "pot": pot, "switch": switch, "widget": widget}
		if widget:
			entry.update(bounds=list(c.get("bounds") or [0, 0, 146, 56]),
						 inputs=[dict(i) for i in c.get("inputs") or []],
						 pot_callback=bool(c.get("hasPotCallback")),
						 touch_callback=bool(c.get("hasTouchCallback")))
		by_control[cid] = entry
		if mini and (_int(c.get("button"), 0) > 0 or row >= grid["rows"]):
			continue    # a context button (below)
		if not values and not widget:
			continue    # (a switch callback only: reachable on a context button)
		controls.append(entry)
	buttons = None
	if mini:
		buttons = [None] * MINI_BUTTONS
		for b in view.get("buttons") or ():
			if not isinstance(b, dict):
				continue
			n = _int(b.get("slot"), 0)
			entry = by_control.get(b.get("controlId"))
			if 1 <= n <= MINI_BUTTONS and entry is not None:
				buttons[n - 1] = dict(entry, slot=n, pot=_int(b.get("potId"), 8 + n))
	groups = [g for g in page_groups(view) if not mini or g["row"] < grid["rows"]]
	return {"page_id": page_id, "name": page_name, "controls": controls, "groups": groups,
			"grid": grid, "buttons": buttons}


def native_shape(np):
	"""A native page without its controls' colours: what the cells are made of (a colour alone
	changes in place: native_colors)"""
	def bare(c):
		return {k: v for k, v in c.items() if k != "color"} if isinstance(c, dict) else c
	return dict(np, controls=[bare(c) for c in np.get("controls") or ()],
				buttons=None if np.get("buttons") is None else [bare(b) for b in np["buttons"]])


def native_colors(np):
	"""{control id: colour} of a native page's controls and context buttons"""
	out = {c["control"]: c.get("color") for c in np.get("controls") or ()}
	for b in np.get("buttons") or ():
		if b is not None:
			out.setdefault(b["control"], b.get("color"))
	return out


def detail_place(overlay, grid):
	"""The panel of a page view's "overlay" ({page, name, bounds, cell, span, controlSetId}) on its
	page's grid (page_grid): (row, column, columns, rows) from 0, clipped; the whole grid without
	cells"""
	cell, span = overlay.get("cell"), overlay.get("span")
	if not isinstance(cell, dict) or not isinstance(span, dict) or _int(cell.get("row"), 0) < 1:
		return 0, 0, grid["columns"], grid["rows"]
	row = max(0, min(grid["rows"] - 1, _int(cell.get("row"), 1) - 1))
	column = max(0, min(grid["columns"] - 1, _int(cell.get("column"), 1) - 1))
	columns = max(1, min(grid["columns"] - column, _int(span.get("columns"), 1)))
	rows = max(1, min(grid["rows"] - row, _int(span.get("rows"), 1)))
	return row, column, columns, rows


# ---- widgets: spans and knobs (zyngui/zynthian_grid_model.py) -------------------------------------

def widget_span(bounds, columns=6, rows=6, span=None):
	"""(columns, rows) a widget spans in a grid of columns x rows: the page view's span (the
	firmware's own, on the mk2's 6 x 6; authoritative) or, without one, its bounds [x, y, w, h] at
	the mk2's pitch; scaled from 6 x 6 to the grid, rounded, at least 1 x 1, at most the grid"""
	c = r = None
	if isinstance(span, dict):
		try:
			c, r = float(span.get("columns", 1)), float(span.get("rows", 1))
		except (TypeError, ValueError):
			c = r = None
	if c is None:
		try:
			c, r = float(bounds[2]) / MK2_PITCH[0], float(bounds[3]) / MK2_PITCH[1]
		except (TypeError, ValueError, IndexError):
			return 1, 1
		c, r = math.floor(c + 0.5), math.floor(r + 0.5)
	return (max(1, min(columns, int(math.floor(c * columns / MK2_GRID[0] + 0.5)))),
			max(1, min(rows, int(math.floor(r * rows / MK2_GRID[1] + 0.5)))))


def widget_pot(widget, span, rows, row_offset, column_offset, pot_columns=POT_COLUMNS):
	"""The knob (potId) of a widget cell's place (row_offset, column_offset within the cell of span
	columns x rows), None: the control's input whose knob sits in that column of the control on the
	unit and in that row of its control set (pots 1-6 the upper row, 7-12 the lower). widget:
	a native_page control (inputs, and cell/span from its row/column/columns/rows) or a page view
	control. pot_columns: knobs a row (6; a Mini preset's 4). A 1 x 1 cell with one input: it."""
	pots = [i.get("potId") for i in widget.get("inputs") or [] if isinstance(i.get("potId"), int)]
	if not pots or not (0 <= row_offset < rows and 0 <= column_offset < span):
		return None
	if "cell" in widget:
		cell, espan = widget.get("cell") or {}, (widget.get("span") or {}).get("columns", 1)
		erow, ecol0 = max(0, _int(cell.get("row"), 1) - 1), max(0, _int(cell.get("column"), 1) - 1)
	else:
		erow, ecol0, espan = widget.get("row", 0), widget.get("column", 0), widget.get("columns", 1)
	espan = max(1, _int(espan, 1) or 1)
	offset = column_offset if span <= espan else column_offset * espan // span
	ecol = ecol0 + min(espan - 1, offset)
	pot_row = erow % 2 + row_offset
	if pot_row < 2 and ecol < pot_columns:
		pot = pot_row * pot_columns + ecol + 1
		if pot in pots:
			return pot
	if span == 1 and rows == 1 and len(pots) == 1:
		return pots[0]
	return None


# ---- the placed page (zyngui/zynthian_grid_model.py build_native_pages) ----------------------------

class GridCell:
	"""A cell: kind (KIND_CONTROL, KIND_ENVELOPE: a column per stage, KIND_WIDGET), row, column,
	columns, rows (from 0), control (id), name, values ((control, value id) keys it shows: one, its
	knob's; an envelope's one per column), color, pot, switch, entry (the native_page control)"""

	__slots__ = ("kind", "row", "column", "columns", "rows", "control", "name", "values", "color", "pot",
				 "switch", "entry")

	def __init__(self, kind, entry, row, column, columns, rows, values):
		self.kind, self.entry = kind, entry
		self.row, self.column, self.columns, self.rows = row, column, columns, rows
		self.control, self.name, self.values = entry["control"], entry["name"], values
		self.color, self.pot, self.switch = entry.get("color"), entry.get("pot"), entry.get("switch")

	@property
	def is_widget(self):
		return self.kind == KIND_WIDGET

	def covers(self, row, column):
		return self.row <= row < self.row + self.rows and self.column <= column < self.column + self.columns

	def value_at(self, column):
		"""The (control, value id) a column of the cell drives (an envelope: its stage), None"""
		if not self.values:
			return None
		if self.kind == KIND_ENVELOPE:
			k = column - self.column
			return self.values[k] if 0 <= k < len(self.values) else None
		return self.values[0]

	def __repr__(self):
		return f"GridCell({self.kind} {self.name!r} {self.row},{self.column}+{self.columns}x{self.rows})"


class GridPage:
	"""A page placed on its grid: name, page_id, grid ({columns, rows, device}), cells (by row,
	column), groups and labels ((row, first column, last column, name)), rows (the rows shown:
	down to the last used one; a Mini page its whole grid), buttons (a Mini page's four
	context-button cells or None; None for an mk2 page)"""

	def __init__(self, np):
		self.name, self.page_id, self.grid = np.get("name") or "", np.get("page_id"), np.get("grid") or dict(GRID_MK2)
		self.cells, self.groups, self.labels, self.rows, self.buttons = [], [], [], 0, None

	@property
	def mini(self):
		return self.grid.get("device") == "mini"

	def cell_at(self, row, column):
		return next((c for c in self.cells if c.covers(row, column)), None)

	def __repr__(self):
		return f"GridPage({self.name!r} {len(self.cells)} cells, {self.rows} rows)"


def _cell(entry, row, column, columns, rows):
	cid = entry["control"]
	if entry.get("widget"):
		return GridCell(KIND_WIDGET, entry, row, column, columns, rows, [])
	values = entry.get("values") or []
	if ENVELOPE_TYPES.get(entry.get("type")) and len(values) == columns:
		return GridCell(KIND_ENVELOPE, entry, row, column, columns, rows, [(cid, v) for v in values])
	knob = entry.get("knob") if entry.get("knob") in values else (values[0] if values else None)
	return GridCell(KIND_CONTROL, entry, row, column, columns, rows, [(cid, knob)] if knob else [])


def grid_page(np):
	"""A native page (native_page) placed: each control at its cell with its span, clipped to the
	grid, empty places left empty; a cell that would overlap an earlier one is left out (logged);
	the groups as labels; a Mini page with its context buttons and its whole grid's rows"""
	page = GridPage(np)
	columns, rows = page.grid["columns"], page.grid["rows"]
	taken = set()
	bottom = 0
	for c in np.get("controls") or ():
		row, column = c.get("row", 0), c.get("column", 0)
		if not (0 <= row < rows and 0 <= column < columns):
			continue
		span = max(1, min(columns - column, c.get("columns", 1)))
		nrows = max(1, min(rows - row, c.get("rows", 1)))
		places = {(r, k) for r in range(row, row + nrows) for k in range(column, column + span)}
		if places & taken:
			log.warning(f"grid page {page.name}: {c.get('name')} overlaps an earlier control, left out")
			continue
		if not c.get("widget") and not c.get("values"):
			continue
		taken |= places
		bottom = max(bottom, row + nrows)
		page.cells.append(_cell(c, row, column, span, nrows))
	for g in np.get("groups") or ():
		row, column = g.get("row", 0), g.get("column", 0)
		if not (0 <= row < rows and 0 <= column < columns):
			continue
		page.groups.append(dict(g, columns=max(1, min(columns - column, g.get("columns", 1))),
								rows=max(1, min(rows - row, g.get("rows", 1)))))
		bottom = max(bottom, row + 1)
	if np.get("buttons") is not None:
		page.buttons = [None if b is None else _cell(b, rows, i, 1, 1) for i, b in enumerate(np["buttons"])]
		# (a Mini page shows its whole grid: its rows are the grid's, empty ones too)
		bottom = rows if page.cells or any(page.buttons) else bottom
	page.cells.sort(key=lambda c: (c.row, c.column))
	page.rows = bottom
	page.labels = [(g["row"], g["column"], g["column"] + g["columns"] - 1, g["name"]) for g in page.groups]
	return page


def view_grid(view):
	"""A page view straight to its GridPage (native_page, then grid_page)"""
	return grid_page(native_page(view))
