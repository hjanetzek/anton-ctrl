#!/usr/bin/env python3
"""shm11_harness_test.py - the 1.1 reader (zynlibs/anton/anton_shm.py) and the widget
(plugins/lv2/widget/zynthian_widget_anton.py) against anton.lv2's own protocol 1.1 writer in
build/lv2_harness --serve (no JACK): Step Seq in its Mini layout (ANTON_LV2_LAYOUT=mini, nine
pages; pad 471 toggles step 1 and recolours pages 1, 3 and 5; 303/302 Next/Prev; 471 held 0.8 s
opens the detail page 9).

- attach: the features, the current page's entry, the load's burst complete (settled);
- watch_all: the fill, every page fresh and settled (its time printed);
- a hidden recolour: pages 3 and 5 taken, no layout change, fresh again;
- Next: followed moves by VIEW's prefix page, the new page's entry already fresh;
- the detail: its entry without its bit while the overlay is open, DETAIL_VIEW length 0 after;
- a hidden spell longer than the release delay: the last content kept, watched again: fresh,
  the same layout_gens, settled;
- the widget: the tabs watched, a tab switch from the cache (no wait), the source's page followed.

    tests/shm11_harness_test.py [--build build] [-v]
"""
import argparse
import os
import shutil
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import lv2shm_test as L  # noqa: E402  (Host, poll_until)
import anton_shm as A  # noqa: E402

poll_until = L.poll_until
PRESET = "Sequencer/Step_Seq.eproj"
PAD1, NEXT, PREV = 471, 303, 302
RELEASE_MS = 1500


def push(r, control, hold=0.05):
    r.set_value(control, 1)
    poll_until([r], lambda: False, timeout=hold, dt=0.01)
    r.set_value(control, 0)


class Base(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not (L.BUILD / "lv2_harness").exists():
            raise unittest.SkipTest(f"no {L.BUILD / 'lv2_harness'}")
        cls.dir = tempfile.mkdtemp(prefix="anton-shm11-harness-", dir=L.shm_base())
        cls.host = L.Host(cls.dir, env={"ANTON_LV2_LAYOUT": "mini", "ANTON_SHM_RELEASE_MS": str(RELEASE_MS)})
        cls.host.cmd("new")
        cls.host.cmd(f"preset 0 {PRESET}")
        cls.host.cmd("activate 0")

    @classmethod
    def tearDownClass(cls):
        cls.host.quit()
        shutil.rmtree(cls.dir, ignore_errors=True)


class Reader(Base):
    """One reader, the tests in order"""

    def test_01_attach(self):
        r = A.AntonShm(self.host.pid, shm_dir=self.dir)
        Reader.r = r
        self.assertTrue(poll_until([r], lambda: r.attached and r.page_view(1) is not None and r.followed == 1,
                                   timeout=10))
        self.assertTrue(r.has_page_gens and r.has_page_views)
        self.assertEqual(r.pages["device"], "mini")
        self.assertEqual(len(r.pages["pages"]), 9)
        self.assertTrue(poll_until([r], lambda: r.burst_done == r.page_gens.all_gen and r.settled, timeout=3))
        self.assertTrue(r.page_fresh(1))

    def test_02_watch_all(self):
        r = self.r
        r.show(0)
        r.watch_all()
        self.assertFalse(r.settled)
        t = time.monotonic()
        self.assertTrue(poll_until([r], lambda: r.settled, timeout=5, dt=0.002))
        print(f"\n  watch-all fill until settled: {(time.monotonic() - t) * 1000:.1f} ms (2 ms polls)", file=sys.stderr)
        self.assertTrue(all(r.page_fresh(p) for p in range(1, 10)))
        self.assertEqual(r.page_view(7)["page"]["id"], 7)

    def test_03_hidden_recolour(self):
        r = self.r
        poll_until([r], lambda: False, timeout=0.3)
        lg = {p: r.page_meta(p).layout_gen for p in range(1, 10)}
        stamps = {p: r.page_meta(p).stamp for p in (3, 5)}
        push(r, PAD1)
        self.assertTrue(poll_until([r], lambda: all(r.page_meta(p).stamp != stamps[p] for p in (3, 5))
                                   and all(r.page_fresh(p) for p in (1, 3, 5)), timeout=3))
        self.assertEqual({p: r.page_meta(p).layout_gen for p in range(1, 10)}, lg, "a recolour: no layout change")
        push(r, PAD1)
        poll_until([r], lambda: False, timeout=0.3)

    def test_04_next_followed(self):
        r = self.r
        at = []

        def moved():
            if r.followed == 2 and not at:
                at.append(r.page_fresh(2))
            return r.followed == 2
        push(r, NEXT)
        self.assertTrue(poll_until([r], moved, timeout=3, dt=0.002))
        self.assertEqual(at, [True], "followed by VIEW's prefix: the entry already fresh")
        push(r, PREV)
        self.assertTrue(poll_until([r], lambda: r.followed == 1, timeout=3))

    def test_05_detail(self):
        r = self.r
        r.watch(range(1, 9))                            # (not page 9: served while the overlay is open)
        push(r, PAD1, hold=0.8)
        self.assertTrue(poll_until([r], lambda: r.view_of(9) is not None and r.detail_meta is not None
                                   and r.page_fresh(9), timeout=3))
        self.assertEqual(r.page_view(1)["overlay"]["page"], 9)
        self.assertTrue(r.detail_close())
        self.assertTrue(poll_until([r], lambda: r.detail_meta is None and not (r.page_view(1) or {}).get("overlay"),
                                   timeout=3))
        push(r, PAD1)                                   # (the step back as it was)
        r.watch_all()
        self.assertTrue(poll_until([r], lambda: r.settled, timeout=3))

    def test_06_hidden_and_back(self):
        r = self.r
        lg = {p: r.page_meta(p).layout_gen for p in range(1, 10)}
        time.sleep(1.2 + RELEASE_MS / 1000)             # (no polls, no beats: absent, entries released)
        r.poll()
        self.assertLess(len(r._pv_dir), 9, "released while hidden")
        self.assertTrue(all(r.page_view(p) is not None for p in range(1, 10)), "the last content kept")
        # (a released page that didn't change is fresh by its stamp: shown as it is, a fill completes at once)
        push(r, PAD1)
        self.assertTrue(poll_until([r], lambda: r.settled and len(r._pv_dir) == 9
                                   and all(r.page_fresh(p) for p in range(1, 10)), timeout=5))
        self.assertEqual({p: r.page_meta(p).layout_gen for p in range(1, 10)}, lg, "the same layout_gens")
        push(r, PAD1)

    def test_99_close(self):
        self.r.close()


class Widget(Base):
    def test_tabs_from_the_cache(self):
        try:
            import uniwidgets  # noqa: F401
            from uniwidgets import testing as T
        except ImportError:
            self.skipTest("no uniwidgets")
        import importlib.util
        os.environ["ANTON_SHM_DIR"] = self.dir
        spec = importlib.util.spec_from_file_location("zynthian_widget_anton",
                                                      REPO / "plugins" / "lv2" / "widget" / "zynthian_widget_anton.py")
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        p = T.processor_from_ports("Anton", [], uri="urn:anton:lv2")
        p.engine.proc.pid = self.host.pid
        rt, host = T.instance(mod.Anton, p, size=(800, 440))
        w = rt.w

        def run(seconds, cond=lambda: False):
            end = time.monotonic() + seconds
            while time.monotonic() < end:
                time.sleep(0.02)
                host.clock.advance(0.02)
                rt.tick()
                if cond():
                    return True
            return cond()
        try:
            v = None
            self.assertTrue(run(10, lambda: w.viewer is not None and w.viewer.attached and w.page is not None
                                and w.viewer.settled and len(w.tabs) > 1))
            v = w.viewer
            self.assertEqual(v.watching, frozenset(t[0] for t in w.tabs))
            self.assertTrue(run(3, lambda: all(v.page_fresh(t[0]) for t in w.tabs)))
            for i in (2, 4, 1, 0):
                w.tab = i
                self.assertEqual(w.page.page_id, w.tabs[i][0], "shown at once, from the cache")
                run(0.1)
            run(0.3)
            v.set_value(NEXT, 1)
            run(0.05)
            v.set_value(NEXT, 0)
            self.assertTrue(run(3, lambda: w.page is not None and w.page.page_id == 2 and w.want == 0))
        finally:
            w._release()
            os.environ.pop("ANTON_SHM_DIR", None)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--build", default=str(L.BUILD))
    ap.add_argument("-v", "--verbose", action="store_true")
    args, rest = ap.parse_known_args()
    L.BUILD = Path(args.build).resolve()
    unittest.main(argv=[sys.argv[0]] + rest, verbosity=2 if args.verbose else 1)


if __name__ == "__main__":
    main()
