#!/usr/bin/env python3
"""anton_shm_demo.py - Anton's LV2 widget (plugins/lv2/widget/zynthian_widget_anton.py) without
the plugin: a fake anton.lv2 (zynlibs/anton/anton_shm_fake.py: the publisher pass, the shm
protocol's writer side) in a thread of this process, and the widget in uniwidgets' standalone
runner (Qt), or a screenshot of it in the Qt or the Tk backend (on uniwidgets' tkinter stand-in,
painted offscreen).

The fake plugin's source:
  - recorded page views (default): tests/fixtures/presets-pages/NAME-pages-native.json, the
    detail recording NAME-detail-native.json when there is one (a step pad held 0.5 s opens it,
    its Close pad or BACK closes it), Lua widget frames recorded in
    tests/fixtures/shm-widget/<name>-<control>-*.ed, else made-up frames;
  - --lib PRESET: the preset running in libanton (no JACK, the internal transport), its page
    views, value events, view events, Lua widget frames and commands the real ones (the library:
    --libanton, else $ANTON_LIB, else build/libanton.so).

    tools/anton_shm_demo.py [NAME] [--lib PRESET] [--theme tk] [--size 800x480]
    tools/anton_shm_demo.py step-seq-mk2 --shot out.png [--backend qt|tk] [--tab 2] [--hold 173]
    tools/anton_shm_demo.py euclid-drums-mini --writer        # only the plugin: attach from elsewhere
    tools/anton_shm_demo.py step-seq-mk2 --protocol 1.0       # the fake plugin as a 1.0 writer

NAME: a recording's name (step-seq-mk2, euclid-drums-mini, basic-lfo-mk2, ...; --list). The
widget finds the files through ANTON_SHM_DIR (a private directory under /dev/shm) and the pid
of this process. uniwidgets 0.8: on PYTHONPATH (e.g. ~/bastel/github/zynwidgets).
"""
import argparse
import glob
import logging
import os
import shutil
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton_shm as S  # noqa: E402
import anton_shm_fake as F  # noqa: E402

PAGES = REPO / "tests" / "fixtures" / "presets-pages"
FRAMES = REPO / "tests" / "fixtures" / "shm-widget"
DECL = REPO / "plugins" / "lv2" / "widget" / "zynthian_widget_anton.py"


def recordings():
	return sorted(p.name[:-len("-pages-native.json")] for p in PAGES.glob("*-pages-native.json"))


def recorded_frames(name):
	"""{control: [display lists]} of tests/fixtures/shm-widget/<preset>-<layout>-<control>-<n>.ed"""
	out = {}
	for f in sorted(glob.glob(str(FRAMES / f"{name}-*.ed"))):
		parts = Path(f).stem[len(name) + 1:].split("-")
		try:
			control = int(parts[0])
		except ValueError:
			continue
		out.setdefault(control, []).append(Path(f).read_bytes())
	return out


def fixture_model(name, clock=time.monotonic):
	views = F.load_views(PAGES / f"{name}-pages-native.json")
	dpath = PAGES / f"{name}-detail-native.json"
	detail = F.load_views(dpath) if dpath.exists() else None
	return F.FixtureModel(views, detail=detail, frames=recorded_frames(name), clock=clock)


class LibModel:
	"""A preset in libanton (one runtime, slot 0, no JACK) as the publisher's model"""

	def __init__(self, preset, lib=None, layout="auto"):
		import anton as z
		self.z = z
		self.an = z.anton(lib or os.environ.get("ANTON_LIB") or str(REPO / "build" / "libanton.so"))
		self.dir = tempfile.mkdtemp(prefix="anton-shm-demo-")
		self.an.create(os.path.join(self.dir, "instance"), transport=z.ANTON_TRANSPORT_INTERNAL, timeout_ms=120000)
		self.an.source_layout(0, layout)
		self.an.source_load(0, str(preset), timeout_ms=120000)
		self.watched = set()
		self._pages = self.an.pages(0)
		self._views = {}
		self._page_events = []

	def close(self):
		self.an.destroy()
		shutil.rmtree(self.dir, ignore_errors=True)

	def status(self):
		return 0

	def pages(self):
		return self._pages

	def page_view(self, page):
		v = self._views.get(page)
		if v is None:
			try:
				v = self.an.page_view(0, page or 0)
			except self.z.AntonError:
				return None
			self._views[page] = v
		return v

	def drain_page_events(self):
		"""1.1: the view events as the publisher's page bumps (§11.2)"""
		ev, self._page_events = self._page_events, []
		return ev

	def poll(self):
		z = self.z
		recs = []
		values, _ = self.an.read_values()
		for slot, control, vid, value, midi, origin, text in values:
			if slot == 0:
				recs.append((control, vid or "value", float(value), -1 if midi is None else midi, text, origin))
		kinds = set()
		events, over = self.an.read_view()
		for slot, kind, page, arg in events:
			if slot != 0:
				continue
			if kind == z.ANTON_VIEW_FRAME_READY:
				continue
			kinds.add("view")
			if kind in (z.ANTON_VIEW_PAGE_SWITCHED, z.ANTON_VIEW_CONTROLS_CHANGED, z.ANTON_VIEW_OVERLAY,
						z.ANTON_VIEW_ROW_CHANGED):
				kinds.add("layout")
			pg = {page} if isinstance(page, int) and page > 0 else None
			if kind == z.ANTON_VIEW_CONTROLS_CHANGED:
				self._page_events.append(("all", None))
			elif kind in (z.ANTON_VIEW_OVERLAY, z.ANTON_VIEW_ROW_CHANGED):
				self._page_events.append(("layout", None))         # (the current page; the publisher adds the detail)
			elif kind != z.ANTON_VIEW_PAGE_SWITCHED:
				self._page_events.append(("changed", pg))          # CHANGED (its page), SELECTION (the current)
			if kind in (z.ANTON_VIEW_PAGE_SWITCHED, z.ANTON_VIEW_CONTROLS_CHANGED):
				kinds.add("pages")
		if over:
			kinds |= {"view", "layout", "pages"}
			self._page_events.append(("all", None))
		if kinds:
			self._views = {}
			if "pages" in kinds:
				self._pages = self.an.pages(0)
		elif recs:
			self._views = {}        # (the views carry the values)
		return recs, kinds

	def sizes(self, controls):
		out = {}
		for v in self._views.values():
			for c in (v or {}).get("controls") or ():
				if c["id"] in controls:
					b = c.get("bounds") or [0, 0, 146, 56]
					out[c["id"]] = (int(b[2]), int(b[3]))
		return out

	def watch(self, controls):
		want = set(controls)
		for c in self.watched - want:
			self.an.widget_watch(0, c, False, timeout_ms=0)
		for c in want - self.watched:
			self.an.widget_watch(0, c, True, timeout_ms=0)
		self.watched = want

	def frame(self, control):
		data, gen = self.an.widget_frame(0, control)
		return data, gen

	def command(self, c):
		an, z = self.an, self.z
		vid = c.value_id or None
		try:
			if c.cmd == S.CMD_SET_VALUE:
				an.set_value(0, c.control, c.value, vid, timeout_ms=0)
			elif c.cmd == S.CMD_STEP_VALUE:
				an.step_value(0, c.control, c.arg, vid, timeout_ms=0)
			elif c.cmd == S.CMD_RESET_VALUE:
				an.reset_value(0, c.control, vid, timeout_ms=0)
			elif c.cmd == S.CMD_TURN_POT:
				an.turn_pot(0, c.control, c.arg, c.flags, timeout_ms=0)
			elif c.cmd == S.CMD_TOUCH_POT:
				an.touch_pot(0, c.control, c.arg, timeout_ms=0)
			elif c.cmd == S.CMD_SWITCH_POT:
				an.switch_pot(0, c.control, c.arg, timeout_ms=0)
			elif c.cmd == S.CMD_SET_ACTIVE_VALUE:
				an.set_active_value(0, c.control, vid, timeout_ms=0)
			elif c.cmd == S.CMD_STEP_ACTIVE_VALUE:
				an.step_active_value(0, c.control, c.arg, timeout_ms=0)
			elif c.cmd == S.CMD_TOUCH_CONTROL:
				an.touch_control(0, c.control, c.arg, c.value, c.y, touch_id=c.arg2, timeout_ms=0)
			elif c.cmd == S.CMD_POT_CONTROL:
				an.pot_control(0, c.control, c.arg2, c.arg3, c.arg, timeout_ms=0)
			elif c.cmd == S.CMD_SWITCH_CONTROL:
				an.switch_control(0, c.control, c.flags, c.arg, timeout_ms=0)
			elif c.cmd == S.CMD_DETAIL_CLOSE:
				an.detail_close(0, timeout_ms=0)
			elif c.cmd == S.CMD_REQUEST_PAINT:
				for k in ([c.control] if c.control else self.watched):
					an.request_paint(0, k, timeout_ms=0)
			else:
				return (F.ANTON_ENOTIMPL, f"unknown command {c.cmd}")
		except z.AntonError as e:
			return (getattr(e, "code", -1), str(e)[:63])
		return None


def processor(pid):
	"""A zynthian-like processor whose engine's process is this one (plugin_pid())"""
	from uniwidgets import testing as T
	p = T.processor_from_ports("Anton", [], uri="urn:anton:lv2")
	p.engine.proc.pid = pid
	return p


def run_standalone(decl_path, theme, size, shot=None, quit_after=None):
	from uniwidgets import standalone as zs
	from uniwidgets.standalone.__main__ import run
	from uniwidgets.standalone.params import BaseParamModel

	class Model(BaseParamModel):
		def pid(self):
			return os.getpid()

	model = Model("urn:anton:lv2", name="Anton", ports=[])
	decl = zs.load_declaration(str(decl_path))
	return run(zs, model, decl, theme, size, shot, quit_after)


def settle_qt(m, render, seconds):
	t = time.monotonic() + seconds
	while time.monotonic() < t:
		m.refresh()
		render.settle(1)
		time.sleep(0.02)


def shot_qt(path, size, steps):
	from uniwidgets import testing as T
	from uniwidgets.qt import render
	from uniwidgets.qt.model import DeclModel
	from uniwidgets.shim import adapter
	from uniwidgets import standalone as zs
	render.app()
	cls = zs.load_declaration(str(DECL))
	p = processor(os.getpid())
	m = DeclModel(cls, adapter.ControlAdapter(T.Backend(p)))
	v = render.view(m, size=size)
	m.set_processor(p)
	try:
		settle_qt(m, render, 0.6)
		for step in steps:
			step(m.rt.w, lambda s: settle_qt(m, render, s))
		settle_qt(m, render, 0.4)
		render.grab(v, path)
	finally:
		m.hide()


def shot_tk(path, size, steps):
	from uniwidgets import testing as T
	with T.tk_standin():
		p = processor(os.getpid())
		h, backend = T.make_host(p, size)
		if not h.show_widget(p, str(DECL)):
			raise SystemExit(f"Tk: {h.error}")
		w = h.current

		def settle(seconds):
			t = time.monotonic() + seconds
			while time.monotonic() < t:
				w.refresh_gui()
				h.update()
				time.sleep(0.02)
		settle(0.6)
		for step in steps:
			step(w.rt.w, settle)
		settle(0.4)
		T.paint_shim(h, path)


def hold(control, seconds=0.7):
	"""A step: the momentary pad control held (the detail opens)"""
	def step(widget, settle):
		cv = next((v for k, v in widget.by_value.items() if k[0] == control), None)
		if cv is None:
			raise SystemExit(f"no control {control} on the page")
		cv.set_value(cv.value_max)
		settle(seconds)
		cv.set_value(cv.value_min)
		settle(0.3)
	return step


def tab(i):
	def step(widget, settle):
		widget.tab = i
		settle(0.4)
	return step


def main(argv=None):
	ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
	ap.add_argument("name", nargs="?", default="step-seq-mk2", help="a recording (--list), default step-seq-mk2")
	ap.add_argument("--list", action="store_true", help="the recordings")
	ap.add_argument("--lib", metavar="PRESET", help="run this preset (.eproj / .epr) in libanton instead")
	ap.add_argument("--libanton", help="the library for --lib (default $ANTON_LIB, else build/libanton.so)")
	ap.add_argument("--layout", default="auto", choices=("auto", "mk2", "mini"), help="--lib: the project's layout")
	ap.add_argument("--theme", default="tk", choices=("tk", "classic", "enterprise"))
	ap.add_argument("--size", default="800x480")
	ap.add_argument("--shot", help="a PNG of the widget, then quit")
	ap.add_argument("--backend", default="qt", choices=("qt", "tk"), help="--shot: Qt, or Tk on the stand-in")
	ap.add_argument("--tab", type=int, help="--shot: show this page tab first")
	ap.add_argument("--hold", type=int, metavar="CONTROL", help="--shot: hold this momentary pad (a detail)")
	ap.add_argument("--raw", action="store_true", help="the preset's own colours (ANTON_WIDGET_PALETTE=raw)")
	ap.add_argument("--writer", action="store_true", help="only the fake plugin (until Ctrl-C)")
	ap.add_argument("--protocol", default="1.1", choices=("1.0", "1.1"),
					help="the fake plugin's protocol (1.1: PAGE_GENS, PAGE_VIEWS and its view worker)")
	ap.add_argument("--quit", type=float, help="quit the runner after this many seconds")
	ap.add_argument("-v", "--verbose", action="store_true")
	a = ap.parse_args(argv)
	logging.basicConfig(level=logging.INFO if a.verbose else logging.WARNING, format="%(name)s: %(message)s")
	if a.list:
		print("\n".join(recordings()))
		return 0
	os.environ.setdefault("QT_QUICK_CONTROLS_STYLE", "Basic")
	if a.raw:
		os.environ["ANTON_WIDGET_PALETTE"] = "raw"
	w, h = (int(x) for x in a.size.lower().split("x"))
	shm = tempfile.mkdtemp(prefix="anton-demo-", dir="/dev/shm" if os.access("/dev/shm", os.W_OK) else None)
	os.environ["ANTON_SHM_DIR"] = shm
	lib = None
	try:
		if a.lib:
			lib = LibModel(a.lib, a.libanton, a.layout)
			model = lib
		else:
			if a.name not in recordings():
				ap.error(f"no recording {a.name!r} (--list)")
			model = fixture_model(a.name)
		pub = F.Publisher(model, pid=os.getpid(), slot=0, shm_dir=shm, v11=a.protocol == "1.1").start().run()
		try:
			if a.writer:
				print(f"anton fake plugin: ANTON_SHM_DIR={shm} pid {os.getpid()} slot 0 (Ctrl-C ends)")
				while True:
					time.sleep(1)
			if a.shot:
				steps = ([tab(a.tab)] if a.tab is not None else []) + ([hold(a.hold)] if a.hold else [])
				if a.backend == "qt":
					os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
					shot_qt(a.shot, (w, h), steps)
				else:
					shot_tk(a.shot, (w, h), steps)
				return 0
			return run_standalone(DECL, a.theme, (w, h), quit_after=a.quit)
		except KeyboardInterrupt:
			return 0
		finally:
			pub.close()
	finally:
		if lib is not None:
			lib.close()
		shutil.rmtree(shm, ignore_errors=True)


if __name__ == "__main__":
	sys.exit(main())
