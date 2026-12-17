#!/usr/bin/env python3
"""anton_widget_test.py - Anton's LV2 widget (plugins/lv2/widget/zynthian_widget_anton.py, a
uniwidgets 0.8 declaration) against the fake plugin (zynlibs/anton/anton_shm_fake.py: the shm
protocol's writer and a model of recorded page views, tests/fixtures/presets-pages, and Lua widget
frames, tests/fixtures/shm-widget). No JACK, no libanton.

- the core runtime headless (a fake clock shared with the plugin): attach, the page tabs and
  grid, a page switch (the reader block's page, VIEW following it), value updates, commands
  (a pad's set_value, a knob's turn_pot on the current page's knobs and step_value elsewhere, a
  switch callback's push, a Lua widget's touches), display list frames and the widget rate, the
  detail panel (opened by a held pad, closed by BACK), re-attaching after the plugin restarted,
  showing again after a hidden spell, display-only (the .cmd file not writable);
- the Tk backend on uniwidgets' tkinter stand-in and the Qt backend offscreen: the tree drawn,
  the display list's items;
- every core runtime test again against a protocol 1.1 plugin (the *11 classes), and 1.1's live
  hidden pages (Hidden11): the tabs watched, a tab switch shown from the cache at once (no
  round trip), a hidden page's change taken without a rebuild and shown on switching, values
  and recolours without a rebuild (layout_gen), watched again after a hidden spell, the
  source's page switch followed.

ANTON_WIDGET_REAL=harness (or a plugin host's pid) adds RealPlugin: the widget on anton.lv2
itself (build/lv2_harness --serve, no JACK; or jalv in a VM), Step Seq in real time.

uniwidgets 0.8 must be importable (PYTHONPATH=~/bastel/github/zynwidgets); without it the tests
are skipped. Qt tests need PySide6.

    tests/anton_widget_test.py [-v]
"""
import importlib.util
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton_shm as A  # noqa: E402
import anton_shm_fake as F  # noqa: E402

try:
	import uniwidgets as zw
	from uniwidgets import testing as T
	HAVE_ZW = tuple(zw.API) >= (0, 8)
except ImportError:
	HAVE_ZW = False
try:
	import PySide6  # noqa: F401
	HAVE_QT = True
except ImportError:
	HAVE_QT = False

PAGES = HERE / "fixtures" / "presets-pages"
FRAMES = HERE / "fixtures" / "shm-widget"
DECL = REPO / "plugins" / "lv2" / "widget" / "zynthian_widget_anton.py"


def load_decl():
	spec = importlib.util.spec_from_file_location("zynthian_widget_anton", DECL)
	mod = importlib.util.module_from_spec(spec)
	spec.loader.exec_module(mod)
	return mod


def frames(name):
	out = {}
	for f in sorted(FRAMES.glob(f"{name}-*.ed")):
		out.setdefault(int(f.stem[len(name) + 1:].split("-")[0]), []).append(f.read_bytes())
	return out


def shm_base():
	return "/dev/shm" if os.path.isdir("/dev/shm") and os.access("/dev/shm", os.W_OK) else None


@unittest.skipUnless(HAVE_ZW, "uniwidgets 0.8 not importable")
class Base(unittest.TestCase):
	name = "step-seq-mk2"
	v11 = False                 # the fake plugin speaks protocol 1.1 (PAGE_GENS, PAGE_VIEWS, its view worker)

	def setUp(self):
		self.dir = tempfile.mkdtemp(prefix="anton-widget-test-", dir=shm_base())
		self.env = os.environ.get("ANTON_SHM_DIR")
		os.environ["ANTON_SHM_DIR"] = self.dir
		self.mod = load_decl()
		self.p = T.processor_from_ports("Anton", [], uri="urn:anton:lv2")
		self.p.engine.proc.pid = os.getpid()
		self.rt, self.host = T.instance(self.mod.Anton, self.p, size=(800, 440))
		self.clock = self.host.clock
		self.pub = None
		self.start()

	def start(self):
		views = F.load_views(PAGES / f"{self.name}-pages-native.json")
		dpath = PAGES / f"{self.name}-detail-native.json"
		detail = F.load_views(dpath) if dpath.exists() else None
		self.model = F.FixtureModel(views, detail=detail, frames=frames(self.name), clock=self.now)
		self.pub = F.Publisher(self.model, pid=os.getpid(), slot=0, shm_dir=self.dir, clock=self.now,
							   sizes={"pool": 4 << 20}, v11=self.v11).start()

	def now(self):
		return self.clock.t

	def tearDown(self):
		w = self.rt.w
		w._release()
		if self.pub is not None:
			self.pub.close()
		shutil.rmtree(self.dir, ignore_errors=True)
		if self.env is None:
			os.environ.pop("ANTON_SHM_DIR", None)
		else:
			os.environ["ANTON_SHM_DIR"] = self.env

	def run_for(self, seconds, dt=0.05, plugin=True):
		n = max(1, int(round(seconds / dt)))
		for _ in range(n):
			self.clock.advance(dt)
			if plugin and self.pub is not None:
				self.pub.step()
			self.rt.tick()

	@property
	def w(self):
		return self.rt.w

	def cmds(self, cmd=None):
		return [c for c in self.pub.commands if cmd is None or c.cmd == cmd]


class Attach(Base):
	def test_pages_grid_and_nodes(self):
		self.run_for(1.0)
		w = self.w
		self.assertTrue(w.viewer.attached and w.viewer.full)
		self.assertEqual(w.tabs, [(1, "Steps"), (2, "Notes"), (3, "Velocity"), (4, "Chance")])
		self.assertEqual(w.page.name, "Steps")
		self.assertEqual(w.status, ("", None))
		kinds = [n.kind for n in self.rt.nodes]
		self.assertEqual(kinds.count("momentary"), 16)
		self.assertEqual(kinds.count("knob"), 2)
		self.assertEqual(kinds.count("displaylist"), 1)
		self.assertEqual(self.rt.groups, [["c188", "c189"]])   # (columns 4-5 of row 3: one window)
		self.assertEqual(w.virtual("c189").labels[:2], ["1/4", "1/8"])
		self.assertEqual(w.virtual("c189").get_value2label(), "1/16")

	def test_no_plugin(self):
		self.pub.close()
		self.pub = None
		self.run_for(0.3)
		self.assertIn("waiting for the plugin", self.w.status[0])
		self.assertIsNone(self.w.page)


class Pages(Base):
	def test_tab_switch_follows_the_block(self):
		self.run_for(0.5)
		self.w.tab = 2
		self.run_for(0.5)
		self.assertEqual(self.w.want, 3)
		blocks = [b for b in self.pub.w.readers() if b.present]
		self.assertEqual(blocks[0].page, 3)
		self.assertEqual(self.w.page.name, "Velocity")
		self.assertIn("c17", self.w.virtuals)           # Vel 1
		self.assertEqual(self.w.tab, 2)

	def test_source_page_switch_is_followed(self):
		self.run_for(0.5)
		self.w.tab = 1
		self.run_for(0.4)
		self.model.list = dict(self.model.list, current=4)
		self.pub._dirty.add("pages")
		self.run_for(0.5)
		self.assertEqual(self.w.want, 0)
		self.assertEqual(self.w.page.name, "Chance")
		self.assertEqual(self.w.tab, 3)


class Values(Base):
	def test_value_events_update_the_virtuals(self):
		self.run_for(0.5)
		cv = self.w.virtual("c188")                     # Length
		self.assertEqual(cv.value, 16)
		self.model._set((188, "value"), 9)
		self.run_for(0.2)
		self.assertEqual(cv.value, 9)
		self.assertEqual(cv.get_value2label(), "9")

	def test_virtuals_again_keep_their_gen(self):
		"""_virtuals on an unchanged page passes the same text functions: no Virtual's gen moves, so the
		runtime doesn't rebuild the tree on every pass (each rebuild costs a Pi real CPU in Tk)"""
		self.run_for(0.5)
		gens = {k: v.gen for k, v in self.w.cv.items()}
		self.assertTrue(gens)
		v = self.w.viewer
		self.w._virtuals(v.view, v.detail)
		self.w._virtuals(v.view, v.detail)
		self.assertEqual({k: v.gen for k, v in self.w.cv.items() if k in gens}, gens)

	def test_note_text_follows_a_knob_turn(self):
		"""A note's formatted text (VALUES text "D#2", not the number): zynthian's controller
		column (get_value2label, get_engine_text: Qt valueText / tk_plot, Tk's controllers) shows
		the cell's text after a knob turn. (The fake formats numbers; the preset's note
		formatter stands in here.)"""
		names = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
		set_ = self.model._set

		def set_note(key, display, origin=1):
			err = set_(key, display, origin)
			if err is None and key == (1, "value"):
				cur = self.model.values[key]
				cur[2] = f"{names[cur[0] % 12]}{cur[0] // 12 - 1}"
				rec = self.model.pending[-1]
				self.model.pending[-1] = rec[:4] + (cur[2],) + rec[5:]
			return err
		self.model._set = set_note
		self.run_for(0.5)
		self.w.tab = 1                                  # Notes
		self.run_for(0.5)
		cv = self.w.virtual("c1")                       # note 1
		self.assertEqual(cv.get_value2label(), "C2")
		cv.nudge(3)                                     # zynthian's knob 0, 3 detents
		self.run_for(0.3)
		self.assertEqual(cv.value, 39)
		node = next(n for n in self.rt.nodes if n.kind == "knob" and n.props.get("sym") == "c1")
		cell = self.rt._state(node)["text"]
		self.assertEqual(cell, "D#2")
		self.assertEqual(cv.get_value2label(), cell)
		self.assertEqual(cv.get_engine_text(), cell)

	def test_pad_round_trip(self):
		self.run_for(0.5)
		pad = self.w.virtual("c171")
		pad.set_value(pad.value_max)                    # (a Momentary's press, as the runtime writes it)
		self.run_for(0.1)
		pad.set_value(pad.value_min)
		self.run_for(0.2)
		sets = [(c.control, c.value) for c in self.cmds(A.CMD_SET_VALUE)]
		self.assertEqual(sets, [(171, 1.0), (171, 0.0)])
		self.assertEqual(self.model.values[(171, "value")][0], 0)

	def test_list_set_sends_the_items_value(self):
		self.run_for(0.5)
		cv = self.w.virtual("c189")                     # Division
		cv.set_value(0)                                 # its first entry
		self.run_for(0.2)
		c = self.cmds(A.CMD_SET_VALUE)[-1]
		self.assertEqual(c.control, 189)
		item0 = self.model.values[(189, "value")][3]["items"][0]["value"]
		self.assertEqual(c.value, item0)
		self.assertEqual(cv.value, 0)

	def test_knob_on_a_current_knob_turns_its_pot(self):
		self.run_for(0.5)
		self.w.tab = 2                                  # Velocity: not the current page: values step
		self.run_for(0.5)
		self.w.virtual("c17").nudge(2)
		self.run_for(0.1)
		c = self.cmds(A.CMD_STEP_VALUE)[-1]
		self.assertEqual((c.control, c.arg), (17, 2))
		# the current page's knobs (Steps: pots 1-12 on the pads): turn_pot with knob steps
		w = self.w
		self.w.tab = 0
		self.run_for(0.5)
		w.knobs[(188, "value")] = 5     # (Length isn't on a knob in the recording: on pot 5 for the test)
		w.virtual("c188").nudge(-1)
		self.run_for(0.1)
		turns = self.cmds(A.CMD_TURN_POT)
		self.assertEqual([(c.control, c.arg, c.flags) for c in turns], [(5, -3, 4)])
		self.assertEqual(self.cmds(A.CMD_TOUCH_POT)[-1].arg, 1)
		self.run_for(1.0)                               # the touch ends POT_TOUCH_S after the turn
		self.assertEqual(self.cmds(A.CMD_TOUCH_POT)[-1].arg, 0)


class Widgets(Base):
	def test_frames_reach_the_display_list(self):
		self.run_for(1.0)
		dl = next(n for n in self.rt.nodes if n.kind == "displaylist")
		self.assertIn(dl.id, self.rt.lists)
		gen, lst = self.rt.lists[dl.id]
		self.assertGreater(gen, 0)
		self.assertEqual((lst.width, lst.height), (981, 236))
		self.assertEqual(self.w.rate, 20)               # (85 ops: the second rate)
		self.assertEqual([b.widget_rate for b in self.pub.w.readers() if b.present], [20])
		self.assertEqual(self.pub._watched, (91,))

	def test_touch_goes_to_touch_control(self):
		self.run_for(0.5)
		dl = next(n for n in self.rt.nodes if n.kind == "displaylist")
		on_touch = dl.props["on_touch"]
		on_touch("down", 100.0, 50.0, 0)
		on_touch("up", 100.0, 50.0, 0)
		on_touch("click", 100.0, 50.0, 0)
		self.run_for(0.1)
		ev = [e for e in self.model.events if e[0] == "touch_control"]
		self.assertEqual(ev, [("touch_control", 91, 1, 0, 100.0, 50.0), ("touch_control", 91, 3, 0, 100.0, 50.0),
							  ("touch_control", 91, 5, 0, 100.0, 50.0)])
		on_touch("down", 10.0, 5.0, 1)                  # a second finger: touch id 1 (arg2)
		self.run_for(0.1)
		self.assertEqual([e for e in self.model.events if e[0] == "touch_control"][-1],
						 ("touch_control", 91, 1, 1, 10.0, 5.0))

	def test_hidden_then_shown_again(self):
		self.run_for(0.5)
		self.clock.advance(3.0)                         # no ticks: hidden
		for _ in range(5):
			self.pub.step()
		self.assertFalse(any(b.present for b in self.pub.w.readers()))
		self.run_for(0.5)
		self.assertTrue(any(b.present for b in self.pub.w.readers()))
		self.assertIn(("request_paint", 0), self.model.events)


class Detail(Base):
	def test_held_pad_opens_the_detail_back_closes_it(self):
		self.run_for(0.5)
		pad = self.w.virtual("c173")
		pad.set_value(1)
		self.run_for(0.7)
		pad.set_value(0)
		self.run_for(0.5)
		w = self.w
		self.assertIsNotNone(w.detail)
		self.assertEqual(w.detail.name, "Step")
		self.assertEqual(w.panel, (3, 0, 6, 3))
		self.assertIn("c190", w.virtuals)               # Note
		self.assertNotIn(91, [c.control for c, _ in w.cells])   # (the page's widget is under the panel)
		self.assertIn(99, [c.control for c, d in w.cells if d])
		# a tap on Tie (a switch callback): its push
		tie = next(n for n in self.rt.nodes if n.props.get("sym") == "c196")
		tie.on_tap()
		self.run_for(0.1)
		self.assertEqual([e[:4] for e in self.model.events if e[0] == "switch_control"],
						 [("switch_control", 196, 1, 7), ("switch_control", 196, 0, 7)])
		self.assertTrue(self.rt.cuia("back"))
		self.run_for(0.3)
		self.assertIsNone(w.detail)
		self.assertIn(("detail_close",), self.model.events)


class Palette(Base):
	"""Colours as zynthian's Qt Grid colours Anton pages: the editor's six -> the theme's palette roles
	(uniwidgets API 0.9; an older uniwidgets: the hexes), others raw, empty white; Lua widgets: 0..5
	the palette roles, 16 the cell's background"""

	def roles(self):
		return self.mod.PALETTE_ROLES

	def resolved(self, c):
		"""A role or zw.Color as the Tk theme draws it"""
		from types import SimpleNamespace
		from uniwidgets.core import theme as TH
		from uniwidgets.tk import role_table
		return TH.resolve(c() if callable(c) else c, role_table(SimpleNamespace()))

	def test_selected_step_is_green(self):
		"""Step Seq's selected step (PAD_SELECTED 03A598 while the detail shows) is paletteGreen
		(the Tk theme's hl; 03A598 in themes that keep the editor's colours), not the select / active red"""
		self.run_for(0.5)
		pad = self.w.virtual("c173")
		pad.set_value(1)
		self.run_for(0.7)
		pad.set_value(0)
		self.run_for(0.5)
		w = self.w
		self.assertIsNotNone(w.detail)
		# the preset recolours the held step (the fake keeps its recorded view: as the unit's
		# step-seq-mk2-detail-native.json shows it)
		pad3 = next(c for c in self.model.views[1]["controls"] if c["id"] == 173)
		pad3["color"] = "03A598"
		self.pub._dirty.add("view")
		self.run_for(0.3)
		self.assertEqual(w.colors[173], "03A598")
		node = next(n for n in self.rt.nodes if n.kind == "momentary" and n.props.get("sym") == "c173")
		col = node.props["color"]
		col = col() if callable(col) else col
		if self.roles():
			self.assertEqual(w.color_of(173), "palette_green")
			self.assertEqual(col, "palette_green")
			self.assertEqual(self.resolved(col), "#00c000")         # (the Tk theme's palette_green)
		else:
			self.assertEqual(w.color_of(173), "#03a598")
			self.assertEqual(col, "#03a598")
		self.assertNotIn(self.resolved(col), ("#ff0000", self.resolved("select"), self.resolved("active")))
		# the others: F49500 the orange role (or raw), 5A5A5A (an off step) raw
		self.assertEqual(w.color_of(171), "palette_orange" if self.roles() else "#f49500")
		off = next(c for c, h in w.colors.items() if h == "5A5A5A")
		self.assertEqual(w.color_of(off), "#5a5a5a")
		self.assertIsInstance(w.color_of(off), zw.Color)

	def test_mapping(self):
		self.run_for(0.5)
		w = self.w
		six = {"FFFFFF": "white", "F45C51": "red", "F49500": "orange", "529DEC": "blue", "03A598": "green",
			   "C44795": "purple"}
		for h, name in six.items():
			w.colors[1] = h
			self.assertEqual(w.color_of(1), f"palette_{name}" if self.roles() else "#" + h.lower())
			kw = w._colour_kw(h)
			self.assertEqual(kw, {"role": f"palette_{name}"} if self.roles() else {"color": "#" + h.lower()})
		for raw in ("5A5A5A", "262626"):
			w.colors[1] = raw
			self.assertEqual(w.color_of(1), "#" + raw.lower())
			self.assertEqual(w._colour_kw(raw), {"color": "#" + raw.lower()})
		self.assertEqual(w._colour_kw(""), {"role": "palette_white"} if self.roles() else {"color": "#ffffff"})
		# ANTON_WIDGET_PALETTE=raw: always the hexes
		w.palette = False
		w.colors[1] = "03A598"
		self.assertEqual(w.color_of(1), "#03a598")
		self.assertIs(w.list_palette(), False)

	def test_display_list_palette(self):
		import struct
		from uniwidgets.core import displaylist as D
		from uniwidgets.core.draw import Graphics
		self.run_for(1.0)
		dl = next(n for n in self.rt.nodes if n.kind == "displaylist")
		bg = "palette_background" if self.roles() else "panel"
		self.assertEqual(dl.props["bg"], bg)
		m = D.colour_map(dl.props["palette"], dl.props["bg"])
		names = ("white", "red", "orange", "blue", "green", "purple")
		hexes = ("#ffffff", "#f45c51", "#f49500", "#529dec", "#03a598", "#c44795")
		self.assertEqual([m[i] for i in range(6)],
						 [f"palette_{n}" for n in names] if self.roles() else list(hexes))
		self.assertEqual(m[16], bg)
		# drawn: GREEN, BACKGROUND, a raw ARGB
		ops = [(0x04, struct.pack("<IB3x", 0xFF000000, 4)), (0x13, struct.pack("<4f", 0, 0, 1, 1)),
			   (0x04, struct.pack("<IB3x", 0xFF000000, 16)), (0x13, struct.pack("<4f", 1, 0, 1, 1)),
			   (0x04, struct.pack("<IB3x", 0xFF5A5A5A, 255)), (0x13, struct.pack("<4f", 2, 0, 1, 1))]
		data = b"ED" + bytes([1, 16]) + struct.pack("<HHIHH", 3, 1, len(ops), 0, 0)
		for op, payload in ops:
			data += struct.pack("<HHI", op, 0, len(payload)) + payload
		g = Graphics(3, 1)
		D.render(D.decode(data), g, 3, 1, m)
		self.assertEqual([dict(i[2])["color"] for i in g.items if i[0] == "rect"],
						 ["palette_green" if self.roles() else "#03a598", bg, "#5a5a5a"])
		# the cells' backdrop on the same background
		g = Graphics(800, 400)
		self.w.draw_backdrop(g, None)
		self.assertEqual(dict(g.items[0][2]).get("color"), bg)


class Restart(Base):
	def test_reattach_after_the_plugin_restarted(self):
		self.run_for(0.5)
		self.assertEqual(self.w.page.name, "Steps")
		self.pub.close()
		self.pub = None
		self.run_for(1.5, plugin=False)
		self.assertFalse(self.w.viewer.attached)
		self.assertIsNone(self.w.page)
		self.start()                                    # (a new nonce and inode)
		self.run_for(1.5)
		self.assertTrue(self.w.viewer.attached)
		self.assertEqual(self.w.page.name, "Steps")
		pad = self.w.virtual("c172")
		pad.set_value(1)
		self.run_for(0.2)
		self.assertEqual(self.cmds(A.CMD_SET_VALUE)[-1].control, 172)


class DisplayOnly(Base):
	def start(self):
		super().start()
		os.chmod(self.pub.w.path + ".cmd", 0o400)

	@unittest.skipIf(os.geteuid() == 0, "root opens any file")
	def test_display_only(self):
		self.run_for(1.0)
		w = self.w
		self.assertTrue(w.viewer.attached)
		self.assertFalse(w.viewer.full)
		self.assertEqual(w.status, ("display only", "warning"))
		self.assertEqual(w.page.name, "Steps")
		w.virtual("c171").set_value(1)
		self.run_for(0.2)
		self.assertEqual(self.pub.commands, [])


class Mini(Base):
	name = "euclid-drums-mini"

	def test_mini_page_and_buttons(self):
		self.run_for(1.0)
		w = self.w
		self.assertEqual(w.page.grid["device"], "mini")
		btns = [b for b in w._buttons() if b is not None]
		self.assertEqual([b.name for b in btns], ["Mute", "Prev", "Next"])
		nxt = w.virtual("c%d" % btns[2].control)        # Next: a momentary pad
		nxt.set_value(1)
		nxt.set_value(0)
		self.run_for(0.1)
		self.assertEqual([(c.control, c.value) for c in self.cmds(A.CMD_SET_VALUE)],
						 [(btns[2].control, 1.0), (btns[2].control, 0.0)])
		self.assertEqual(len([n for n in self.rt.nodes if n.kind == "displaylist"]), 1)


@unittest.skipUnless(HAVE_ZW, "uniwidgets 0.8 not importable")
class Backends(unittest.TestCase):
	"""The Tk backend on the stand-in and Qt offscreen, in real time against a publisher thread"""
	v11 = False

	def setUp(self):
		self.dir = tempfile.mkdtemp(prefix="anton-widget-test-", dir=shm_base())
		os.environ["ANTON_SHM_DIR"] = self.dir
		views = F.load_views(PAGES / "basic-lfo-mk2-pages-native.json")
		self.model = F.FixtureModel(views, frames=frames("basic-lfo-mk2"))
		self.pub = F.Publisher(self.model, pid=os.getpid(), slot=0, shm_dir=self.dir, v11=self.v11).start().run(0.005)

	def tearDown(self):
		self.pub.close()
		shutil.rmtree(self.dir, ignore_errors=True)
		os.environ.pop("ANTON_SHM_DIR", None)

	def test_tk(self):
		import time
		with T.tk_standin():
			p = T.processor_from_ports("Anton", [])
			p.engine.proc.pid = os.getpid()
			h, backend = T.make_host(p, (800, 440))
			self.assertTrue(h.show_widget(p, str(DECL)), h.error)
			w = h.current
			t = time.monotonic() + 1.0
			while time.monotonic() < t:
				w.refresh_gui()
				h.update()
				time.sleep(0.02)
			rt, view = w.rt, w.view
			self.assertEqual(rt.w.page.name, "LFO")
			dl = next(n for n in rt.nodes if n.kind == "displaylist")
			self.assertTrue(view.diffs[dl.id].ids)
			texts = [view.cv.itemcget(i, "text") for i in view.diffs[dl.id].ids if view.cv.type(i) == "text"]
			self.assertEqual("".join(texts[:3]), "LFO")     # (family 1: per glyph)
			self.assertIs(backend.knobs[0], rt.w.virtual("c1"))      # Shape: the first group's first knob
			rt.zynpot(0, 1)
			t = time.monotonic() + 0.3
			while time.monotonic() < t:
				w.refresh_gui()
				time.sleep(0.02)
			self.assertTrue(any(c.cmd in (A.CMD_STEP_VALUE, A.CMD_TURN_POT) for c in self.pub.commands))
			rt.hide()
			rt.w._release()

	@unittest.skipUnless(HAVE_QT, "no PySide6")
	def test_qt(self):
		import time
		os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
		from uniwidgets.qt import render
		from uniwidgets.qt.model import DeclModel
		from uniwidgets.shim import adapter
		render.app()
		p = T.processor_from_ports("Anton", [])
		p.engine.proc.pid = os.getpid()
		m = DeclModel(load_decl().Anton, adapter.ControlAdapter(T.Backend(p)))
		v = render.view(m, size=(800, 440))
		m.set_processor(p)
		try:
			t = time.monotonic() + 1.0
			while time.monotonic() < t:
				m.refresh()
				render.settle(1)
				time.sleep(0.02)
			rt = m.rt
			self.assertEqual(rt.w.page.name, "LFO")
			dl = next(n for n in rt.nodes if n.kind == "displaylist")
			self.assertIn(dl.id, rt.lists)
			knob = next(n for n in rt.nodes if n.kind == "knob")
			geom = m.nodes.rows[knob.id]["props"].get("geom")     # (uniwidgets with the wide knob)
			self.assertTrue(geom is None or geom["wide"])
			g = render.grab(v, None)
			self.assertEqual(g.width(), 800)
		finally:
			m.hide()
			m.rt.w._release()


class Backends11(Backends):
	"""The backends against a 1.1 plugin (its view worker a thread of its own)"""
	v11 = True


# ---- protocol 1.1: every test above against a 1.1 plugin, and live hidden pages -------------------------

class Attach11(Attach):
	v11 = True


class Pages11(Pages):
	v11 = True


class Values11(Values):
	v11 = True


class Widgets11(Widgets):
	v11 = True


class Detail11(Detail):
	v11 = True


class Palette11(Palette):
	v11 = True


class Restart11(Restart):
	v11 = True


class DisplayOnly11(DisplayOnly):
	v11 = True


class Mini11(Mini):
	v11 = True


class Hidden11(Base):
	"""Live hidden pages (§12-§14): the widget watches its tabs"""
	v11 = True

	def test_tabs_watched(self):
		self.run_for(1.0)
		v = self.w.viewer
		self.assertTrue(v.has_page_views)
		self.assertEqual(v.watching, frozenset({1, 2, 3, 4}))
		self.assertEqual([b.watch for b in self.pub.w.readers() if b.present], [0b11110])
		self.assertTrue(all(v.page_fresh(p) for p in (1, 2, 3, 4)))
		self.assertTrue(v.settled)

	def test_tab_switch_from_the_cache(self):
		self.run_for(1.0)
		w = self.w
		made = self.pub.page_views_made
		w.tab = 2                                       # no plugin pass, no tick: the cached view
		self.assertEqual(w.page.name, "Velocity")
		self.assertIn("c17", w.virtuals)
		self.assertEqual(self.pub.page_views_made, made, "no round trip")
		self.run_for(0.3)
		self.assertEqual(w.page.name, "Velocity")
		self.assertEqual(w.want, 3)
		self.assertEqual([b.page for b in self.pub.w.readers() if b.present], [3])
		w.tab = 0
		self.assertEqual(w.page.name, "Steps")

	def test_hidden_page_change(self):
		"""A pad recoloured on a page not shown: taken live (no rebuild of the shown page), shown at
		the switch"""
		self.run_for(1.0)
		w = self.w
		rebuilds, rev = w.rebuilds, w.rev
		pad = next(c for c in self.model.views[3]["controls"] if c.get("type") == "pad" or c["id"] == 17)
		self.model.recolor(3, pad["id"], "C44795")
		self.run_for(0.2)
		v = w.viewer
		self.assertEqual(v.page_meta(3).stamp, v.page_gen(3), "the hidden page's entry is fresh")
		self.assertEqual(next(c for c in v.page_view(3)["controls"] if c["id"] == pad["id"])["color"], "C44795")
		self.assertEqual((w.rebuilds, w.rev), (rebuilds, rev), "the shown page untouched")
		w.tab = 2
		self.assertEqual(w.colors[pad["id"]], "C44795")

	def test_values_and_colours_without_rebuild(self):
		self.run_for(1.0)
		w = self.w
		rebuilds, rev = w.rebuilds, w.rev
		self.model._set((188, "value"), 9)
		self.model.recolor(1, 171, "03A598")
		self.run_for(0.3)
		self.assertEqual(w.virtual("c188").value, 9)
		self.assertEqual(w.colors[171], "03A598")
		self.assertEqual(w.rebuilds, rebuilds, "no grid recompute: layout_gen unchanged")
		self.assertGreater(w.retakes, 0)
		if self.mod.DYNAMIC_COLOURS:
			self.assertEqual(w.rev, rev, "no Tk tree rebuild")
		self.model.reload()                             # (an all-pages bump with layout events)
		self.run_for(0.3)
		self.assertGreater(w.rebuilds, rebuilds, "layout_gen moved: the grid recomputed")

	def test_watched_again_after_hidden(self):
		self.run_for(1.0)
		for _ in range(24):                             # hidden 12 s: no ticks, the plugin passes on
			self.clock.advance(0.5)
			self.pub.step()
		self.model.recolor(2, next(c["id"] for c in self.model.views[2]["controls"]), "F45C51")
		for _ in range(30):
			self.clock.advance(0.05)
			self.pub.step()
		self.assertFalse(any(b.present for b in self.pub.w.readers()))
		self.assertEqual(sorted(self.pub.w.pv_entry), [1], "unwatched entries released after 10 s")
		w = self.w
		self.run_for(0.05)
		self.assertEqual(w.page.name, "Steps", "shown again from the cache at once")
		self.run_for(0.5)
		v = w.viewer
		self.assertEqual([b.watch for b in self.pub.w.readers() if b.present], [0b11110])
		self.assertTrue(v.settled)
		self.assertTrue(all(v.page_fresh(p) for p in (1, 2, 3, 4)), "served and refreshed again")
		self.assertIn(("request_paint", 0), self.model.events)

	def test_prefetch_neighbours(self):
		self.w.prefetch = "neighbours"
		self.run_for(1.0)
		v = self.w.viewer
		self.assertEqual(v.watching, frozenset({1, 2}))
		self.w.tab = 2
		self.run_for(0.3)
		self.assertEqual(v.watching, frozenset({2, 3, 4}))
		self.model.switch(4)                            # (the source's switch: followed, the tab dropped)
		self.run_for(0.3)
		self.assertEqual((self.w.want, v.followed), (0, 4))
		self.assertEqual(v.watching, frozenset({3, 4}))

	def test_source_switch_followed(self):
		self.run_for(1.0)
		w = self.w
		self.model.switch(4)
		self.run_for(0.2)
		self.assertEqual(w.page.name, "Chance")
		self.assertEqual(w.tab, 3)
		self.assertEqual(w.viewer.followed, 4)


# ---- the real plugin --------------------------------------------------------------------------------

REAL = os.environ.get("ANTON_WIDGET_REAL", "")
REAL_DIR = os.environ.get("ANTON_SHM_DIR")      # (a host's files: other tests change the variable)


@unittest.skipUnless(HAVE_ZW and REAL, "ANTON_WIDGET_REAL not set (harness, or a plugin host's pid)")
class RealPlugin(unittest.TestCase):
	"""The widget (the core runtime, headless) on anton.lv2 itself, in real time, with Step Seq:
	ANTON_WIDGET_REAL=harness runs build/lv2_harness --serve (ANTON_WIDGET_BUILD: another build
	directory; no JACK); ANTON_WIDGET_REAL=PID attaches to a running host (jalv in a VM: its
	files in $ANTON_SHM_DIR, else /dev/shm) whose instance has Step Seq loaded and on its first
	page"""

	def setUp(self):
		self.host_proc = None
		self.env = os.environ.get("ANTON_SHM_DIR")
		if REAL == "harness":
			sys.path.insert(0, str(HERE))
			import lv2shm_test as L
			L.BUILD = Path(os.environ.get("ANTON_WIDGET_BUILD", REPO / "build")).resolve()
			self.dir = tempfile.mkdtemp(prefix="anton-widget-real-", dir=shm_base())
			os.environ["ANTON_SHM_DIR"] = self.dir
			self.host_proc = L.Host(self.dir)
			self.host_proc.cmd("new")
			self.host_proc.cmd("preset 0 Sequencer/Step_Seq.eproj")
			self.host_proc.cmd("activate 0")
			pid = self.host_proc.pid
		else:
			self.dir = None
			pid = int(REAL)
			if REAL_DIR:
				os.environ["ANTON_SHM_DIR"] = REAL_DIR
			else:
				os.environ.pop("ANTON_SHM_DIR", None)
		self.mod = load_decl()
		self.p = T.processor_from_ports("Anton", [], uri="urn:anton:lv2")
		self.p.engine.proc.pid = pid
		self.rt, self.host = T.instance(self.mod.Anton, self.p, size=(800, 440))
		self.clock = self.host.clock

	def tearDown(self):
		self.rt.w._release()
		if self.host_proc is not None:
			self.host_proc.quit()
		if self.dir:
			shutil.rmtree(self.dir, ignore_errors=True)
		if self.env is None:
			os.environ.pop("ANTON_SHM_DIR", None)
		else:
			os.environ["ANTON_SHM_DIR"] = self.env

	def run_for(self, seconds, dt=0.02):
		import time
		for _ in range(max(1, int(round(seconds / dt)))):
			time.sleep(dt)
			self.clock.advance(dt)
			self.rt.tick()

	def until(self, cond, seconds=5.0):
		import time
		end = time.monotonic() + seconds
		while time.monotonic() < end:
			self.run_for(0.05)
			if cond():
				return True
		return cond()

	def test_step_seq(self):
		w = self.rt.w
		self.assertTrue(self.until(lambda: w.page is not None and w.viewer.attached, 10), w.status)
		self.assertTrue(w.viewer.full)
		self.assertEqual(w.tabs, [(1, "Steps"), (2, "Notes"), (3, "Velocity"), (4, "Chance")])
		self.assertEqual(w.page.name, "Steps")
		kinds = [n.kind for n in self.rt.nodes]
		self.assertEqual((kinds.count("momentary"), kinds.count("knob"), kinds.count("displaylist")), (16, 2, 1))
		# the Lua widget's frames reach the display list node
		dl = next(n for n in self.rt.nodes if n.kind == "displaylist")
		self.assertTrue(self.until(lambda: dl.id in self.rt.lists and self.rt.lists[dl.id][0] > 0))
		self.assertEqual((self.rt.lists[dl.id][1].width, self.rt.lists[dl.id][1].height), (981, 236))
		# a value set in the widget comes back from the plugin
		cv = w.virtual("c188")                          # Length
		want = 9 if cv.value != 9 else 10
		cv.set_value(want)
		self.assertTrue(self.until(lambda: cv.value == want and cv.get_value2label() == str(want), 3))
		# a tab: the reader block's page, VIEW follows
		w.tab = 2
		self.assertTrue(self.until(lambda: w.page is not None and w.page.name == "Velocity", 3))
		self.assertEqual(w.want, 3)
		self.assertIn("c17", w.virtuals)
		w.tab = 0
		self.assertTrue(self.until(lambda: w.page is not None and w.page.name == "Steps", 3))
		# a step pad held: the detail; BACK closes it
		pad = w.virtual("c173")
		pad.set_value(1)
		self.run_for(0.7)
		pad.set_value(0)
		self.assertTrue(self.until(lambda: w.detail is not None, 3), "a held pad opens the detail")
		self.assertEqual(w.detail.name, "Step")
		self.assertTrue(self.until(lambda: 99 in [c.control for c, d in w.cells if d], 3))
		self.assertTrue(self.rt.cuia("back"))
		self.assertTrue(self.until(lambda: w.detail is None, 3), "BACK closes it")
		self.assertEqual(w.status, ("", None))


if __name__ == "__main__":
	unittest.main(verbosity=2 if "-v" in sys.argv else 1, argv=[a for a in sys.argv if a != "-v"])
