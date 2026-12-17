#!/usr/bin/env python3
"""lv2shm_pages_test.py - the page views of anton.lv2's protocol 1 writer (docs/lv2-shm-protocol.md
§3.5 PAGE_GENS, §3.6 PAGE_VIEWS, §5.4 the watch set, §7 the view worker; plugins/lv2/shm_publisher.cpp,
shm_writer.cpp) read by a test reader (tests/shm_pages_reader.py) from this process, the plugin in build/lv2_harness --serve (no JACK). Step Seq in its Mini
layout (ANTON_LV2_LAYOUT=mini: nine pages, page buttons, a step's knobs on other pages
recoloured when it toggles):

- the header: protocol 1, minor 0, features 0 (reserved), the .cmd the same; after the load
  all_gen, pages_gen and burst_done; the current page's entry served with no watch;
- the watch set: every page watched, the entries stamped and fresh, the fill complete;
- PAGE_GENS' bumps: a step toggled recolours hidden pages (their page_gen, a republish, no
  layout_gen move); a page switch bumps the old and the new current page (layout_gen moves,
  VIEW follows by its prefix page with the entry already fresh); the detail opened and closed
  (the current and the detail page; the detail served without its bit, DETAIL_VIEW length 0
  when closed);
- an unwatched page: its kept entry stale by its stamp, released after the (shortened) delay,
  watched again: a new entry with the same layout_gen;
- a load: nothing bumped while LOADING, then one all-pages bump: all_gen, pages_gen, every
  entry republished current page first, burst_done;
- the publisher not blocked by page views: with every page view taking 100 ms
  (ANTON_SHM_VIEW_DELAY_MS) a load's burst takes a second, and meanwhile values set through
  the command ring come back through VALUES at the publisher's pace and the heartbeat moves;
- the size classes (Step Seq mk2, ANTON_SHM_PV_SMALL just above page 1's view): page 1
  outgrows its small entry when the detail opens and moves to a large one; another page's
  entry is not moved or given a new layout_gen;
- the measurements of §9 on the host (printed): the worker's queue depth and the time to
  burst_done after a load of the 9-page Mini preset, the page views while the transport rolls.

    tests/lv2shm_pages_test.py [--build build] [--harness-log FILE] [-v]
"""
import argparse
import os
import shutil
import struct
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import lv2shm_test as L  # noqa: E402  (Host, poll_until)
import shm_pages_reader as R  # noqa: E402

A = R.A
poll_until = L.poll_until
PRESET = "Sequencer/Step_Seq.eproj"
ALL = 0x3FE                        # pages 1-9 (the Mini's Step Seq)
PAD1, NEXT, PREV = 471, 303, 302   # step 1's pad (page 1), Next and Prev (page 1's buttons)
RELEASE_MS = 1500
STATS = []                         # the writer's stats notes (ANTON_SHM_STATS), for the report


def push(r, control, hold=0.05):
    """a pad or button pressed and let go through the command ring (its value function)"""
    r.set_value(control, 1)
    r.flush()
    time.sleep(hold)
    r.set_value(control, 0)
    r.flush()


def gens(r):
    return list(r.page_gens.page_gen)


def stats_lines(err):
    return [line for line in err.splitlines() if "shm stats" in line]


HARNESS_LOG = None
HOSTS = [0]


class Base(unittest.TestCase):
    ENV = {}
    LAYOUT = "mini"

    @classmethod
    def start(cls):
        if HARNESS_LOG:     # (one file a host)
            HOSTS[0] += 1
            L.HARNESS_LOG = f"{HARNESS_LOG}.{HOSTS[0]}-{cls.__name__}"
        cls.dir = tempfile.mkdtemp(prefix="anton-lv2shm-pages-test-", dir=L.shm_base())
        env = {"ANTON_SHM_STATS": "1", "ANTON_SHM_RELEASE_MS": str(RELEASE_MS)}
        if cls.LAYOUT:
            env["ANTON_LV2_LAYOUT"] = cls.LAYOUT
        env.update(cls.ENV)
        cls.host = L.Host(cls.dir, env=env)
        cls.readers = []
        h = cls.host
        h.cmd("new")
        h.cmd(f"preset 0 {PRESET}")
        h.cmd("activate 0")

    @classmethod
    def setUpClass(cls):
        cls.start()

    @classmethod
    def tearDownClass(cls):
        for r in cls.readers:
            r.close()
        code, err = cls.host.quit()
        STATS.extend(f"{cls.__name__}: {line}" for line in stats_lines(err))
        shutil.rmtree(cls.dir, ignore_errors=True)
        if code != 0:
            raise AssertionError(f"the harness ended with {code}: {err[-2000:]}")

    @classmethod
    def reader(cls, **kw):
        r = R.ShmPages(cls.host.pid, shm_dir=cls.dir, **kw)
        cls.readers.append(r)
        return r

    def fresh(self, r, pages):
        return all(p in r.entries and r.entries[p].fresh(r.page_gens) for p in pages)


class PluginPages(Base):
    """One host, the tests in order"""

    def test_01_header(self):
        r = self.reader()
        PluginPages.r = r
        self.assertTrue(poll_until([r], lambda: r.attached and r.page_gens is not None and r.view is not None
                                   and 1 in r.entries and r.burst_done is not None, timeout=10))
        self.assertEqual(struct.unpack_from("<HH", r._mm, 4), (1, 0), "header: protocol 1, minor 0")
        self.assertEqual(struct.unpack_from("<HH", r._cmm, 4), (1, 0), ".cmd: protocol 1, minor 0")
        self.assertEqual(struct.unpack_from("<I", r._mm, 44)[0], 0, "features: reserved, 0")
        self.assertEqual(r.page_gens.n, 32)
        self.assertEqual(r.pages["device"], "mini")
        self.assertEqual(len(r.pages["pages"]), 9)
        self.assertTrue(poll_until([r], lambda: r.burst_done == r.page_gens.all_gen, timeout=3))
        self.assertGreaterEqual(r.page_gens.all_gen, 1, "the load's end: an all-pages bump")
        self.assertGreaterEqual(r.page_gens.pages_gen, 1)
        # no reader present: the current page only (always served, §5.4.2)
        self.assertEqual(sorted(r.dir), [1])
        e = r.entries[1]
        self.assertEqual((e.id, e.page), (1, 1))
        self.assertTrue(e.fresh(r.page_gens), "stamped with page_gen[1]")
        self.assertEqual(e.view["page"]["id"], 1)
        self.assertEqual(e.cap, 64 * 1024, "a small entry")
        self.assertEqual(r.view_meta.page, 1)

    def test_02_watch_all(self):
        r = self.r
        r.show(page=0)
        self.assertTrue(poll_until([r], lambda: r.readers_present == 1, timeout=3), "present (a beat)")
        r.watch(ALL)
        t = time.monotonic()
        self.assertTrue(poll_until([r], lambda: self.fresh(r, range(1, 10)), timeout=5, dt=0.002),
                        f"every watched page's entry, fresh ({sorted(r.entries)})")
        fill = time.monotonic() - t
        print(f"\n  watch-all fill (8 pages besides the current one, the reader present): {fill * 1000:.1f} ms "
              f"(2 ms polls)", file=sys.stderr)
        self.assertEqual(sorted(r.dir), list(range(1, 10)))
        for p in range(1, 10):
            e = r.entries[p]
            self.assertEqual(e.view["page"]["id"], p)
            self.assertEqual(e.id, p)
            self.assertEqual(e.cap, 64 * 1024, f"page {p}: small (its view {len(e.raw)} bytes)")
        # the directory's buffers in the pool, not overlapping (the reader checks)
        self.assertEqual(r.readers_present, 1)

    def test_03_hidden_recolour(self):
        r = self.r
        poll_until([r], lambda: False, timeout=0.3)
        before = gens(r)
        lg = {p: r.entries[p].layout_gen for p in range(1, 10)}
        stamps = {p: r.entries[p].stamp for p in range(1, 10)}
        push(r, PAD1)   # step 1 toggled: its pad (page 1), its note knob (page 3), velocity (page 5)
        self.assertTrue(poll_until([r], lambda: gens(r)[3] != before[3] and gens(r)[5] != before[5]
                                   and self.fresh(r, (1, 3, 5)), timeout=3))
        after = gens(r)
        for p in (2, 4, 6, 7, 8, 9):
            self.assertEqual(after[p], before[p], f"page {p} not bumped")
        self.assertEqual(r.page_gens.all_gen, r.burst_done, "no bulk change")
        for p in (3, 5):
            self.assertNotEqual(r.entries[p].stamp, stamps[p], f"hidden page {p} republished")
            self.assertEqual(r.entries[p].layout_gen, lg[p], "a recolour is no layout event")
        self.assertEqual(r.pages["current"], 1, "pages 3 and 5 are hidden")
        push(r, PAD1)   # and back
        self.assertTrue(poll_until([r], lambda: gens(r)[3] != after[3] and self.fresh(r, (1, 3, 5)), timeout=3))

    def test_04_page_switch(self):
        r = self.r
        poll_until([r], lambda: False, timeout=0.3)
        before = gens(r)
        lg = {p: r.entries[p].layout_gen for p in range(1, 10)}
        seen = []

        def switched():
            if r.view_meta.page == 2 and not seen:
                # §5.4.3: when VIEW's page becomes 2, entry 2 is already fresh
                seen.append((r.entries[2].stamp, r.page_gens.of(2)))
            return r.view_meta.page == 2 and r.pages["current"] == 2 and self.fresh(r, (1, 2))
        push(r, NEXT)
        self.assertTrue(poll_until([r], switched, timeout=3))
        self.assertEqual(seen[0][0], seen[0][1], "VIEW followed by its prefix page with the entry fresh")
        after = gens(r)
        self.assertEqual([p for p in range(1, 10) if after[p] != before[p]], [1, 2], "the old and the new page")
        self.assertNotEqual(r.entries[1].layout_gen, lg[1])
        self.assertNotEqual(r.entries[2].layout_gen, lg[2])
        for p in range(3, 10):
            self.assertEqual(r.entries[p].layout_gen, lg[p])
        self.assertEqual(r.page_gens.all_gen, r.burst_done)
        push(r, PREV)
        self.assertTrue(poll_until([r], lambda: r.view_meta.page == 1 and self.fresh(r, (1, 2)), timeout=3))

    def test_05_overlay(self):
        r = self.r
        r.watch(ALL & ~(1 << 9))   # the detail page is served without its bit (§5.4.2)
        poll_until([r], lambda: False, timeout=0.3)
        before = gens(r)
        lg9 = r.entries[9].layout_gen
        push(r, PAD1, hold=0.8)    # held: the detail with step 1
        self.assertTrue(poll_until([r], lambda: r.detail is not None and r.view["overlay"] is not None
                                   and self.fresh(r, (1, 9)), timeout=3))
        self.assertEqual(r.view["overlay"]["page"], 9)
        self.assertEqual(r.detail_meta.page, 9)
        after = gens(r)
        self.assertEqual([p for p in range(1, 10) if after[p] != before[p]][:2], [1, 9],
                         "the current and the detail page")
        self.assertIn(9, r.dir)
        self.assertNotEqual(r.entries[9].layout_gen, lg9, "OVERLAY is a layout event of the detail page")
        before = gens(r)
        r.detail_close()
        self.assertTrue(poll_until([r], lambda: r.detail is None and r.view["overlay"] is None, timeout=3),
                        "DETAIL_VIEW length 0 when the overlay closes")
        self.assertTrue(poll_until([r], lambda: gens(r)[9] != before[9] and gens(r)[1] != before[1], timeout=3))
        r.watch(ALL)

    def test_06_stale_and_release(self):
        r = self.r
        poll_until([r], lambda: self.fresh(r, range(1, 10)), timeout=3)
        lg3 = r.entries[3].layout_gen
        r.watch(1 << 2)            # 3-9 unwatched: kept for the release delay
        poll_until([r], lambda: False, timeout=0.2)
        t0 = time.monotonic()
        g3 = gens(r)[3]
        push(r, PAD1)              # page 3 recoloured while it is not served
        self.assertTrue(poll_until([r], lambda: gens(r)[3] != g3, timeout=3))
        self.assertIn(3, r.dir, "kept")
        self.assertTrue(r.stale(3), "a kept entry of an unserved page: stale by its stamp (§3.6.3)")
        poll_until([r], lambda: False, timeout=0.2)
        self.assertTrue(r.stale(3), "and not republished")
        self.assertTrue(poll_until([r], lambda: sorted(r.dir) == [1, 2], timeout=RELEASE_MS / 1000 + 2),
                        f"released after {RELEASE_MS} ms ({sorted(r.dir)})")
        released = time.monotonic() - t0
        self.assertGreaterEqual(released, RELEASE_MS / 1000 * 0.8)
        st3 = (r._pv_states + 32 * 3) // 4
        self.assertEqual(r._w[st3], 0, "the released entry's state: page id 0")
        r.watch(ALL)
        self.assertTrue(poll_until([r], lambda: self.fresh(r, range(1, 10)), timeout=3))
        self.assertEqual(r.entries[3].layout_gen, lg3, "a release and a new entry never move layout_gen")
        push(r, PAD1)              # (step 1 back on)
        poll_until([r], lambda: False, timeout=0.3)

    def test_07_load(self):
        r = self.r
        poll_until([r], lambda: self.fresh(r, range(1, 10)), timeout=3)
        before = gens(r)
        all0, pages0 = r.page_gens.all_gen, r.page_gens.pages_gen
        lg = {p: r.entries[p].layout_gen for p in range(1, 10)}
        # a second reader on its own thread watches PAGE_GENS and the status during the load
        r2 = self.reader()
        samples = []
        stop = threading.Event()

        def watch():
            while not stop.is_set():
                r2.poll()
                if r2.page_gens is not None:
                    samples.append((time.monotonic(), r2.status, r2.page_gens.all_gen, tuple(r2.page_gens.page_gen),
                                    r2.burst_done))
                time.sleep(0.002)
        th = threading.Thread(target=watch)
        th.start()
        try:
            self.host.cmd(f"preset 0 {PRESET}")
            self.assertTrue(poll_until([r], lambda: r.page_gens.all_gen != all0 and not r.status & A.STATUS_LOADING
                                       and r.burst_done == r.page_gens.all_gen
                                       and all(r.entries[p].stamp == r.page_gens.of(p) for p in range(1, 10)),
                                       timeout=10))
            time.sleep(0.1)
        finally:
            stop.set()
            th.join()
        loading = [s for s in samples if s[1] & A.STATUS_LOADING]
        self.assertTrue(loading, "the load seen (LOADING)")
        # (a sample reads the status before PAGE_GENS, and the writer bumps the load's end and
        # clears LOADING in one pass: the samples at the window's edges may straddle it)
        inner = [s for k, s in enumerate(samples[1:-1], 1)
                 if all(x[1] & A.STATUS_LOADING for x in samples[k - 1:k + 2])]
        self.assertGreater(len(inner), 3, "the load seen (LOADING)")
        self.assertEqual(len({s[3] for s in inner}), 1, "nothing bumped while LOADING")
        self.assertGreater(r.page_gens.pages_gen, pages0, "pages_gen")
        self.assertTrue(all(g != b for g, b in zip(gens(r)[1:10], before[1:10])), "every page bumped")
        for p in range(1, 10):
            self.assertNotEqual(r.entries[p].layout_gen, lg[p], f"page {p}: a new layout after a load")
        load_end = next(s[0] for s in samples if s[0] > loading[-1][0])
        done = next((s[0] for s in samples if s[0] > loading[-1][0] and s[4] == s[2] and s[2] != all0), None)
        self.assertIsNotNone(done)
        print(f"\n  a load's burst (9 pages watched): burst_done {(done - load_end) * 1000:.1f} ms after "
              f"LOADING cleared (reader-side, 2 ms polls)", file=sys.stderr)

    def test_08_rolling(self):
        """§9.3 item 1: the page views while the sequencer runs and a value changes 20 times a second
        (printed): only its page refreshed, at most once a second (§7.4 priority 5)"""
        r = self.r
        poll_until([r], lambda: self.fresh(r, range(1, 10)), timeout=3)
        c = next(c for c in r.entries[8].view["controls"] if c.get("name") == "Swing")
        v = c["values"][0]
        self.host.cmd("roll 1")
        try:
            poll_until([r], lambda: False, timeout=0.5)
            n0, t0, vg0, g0 = len(r.takes), time.monotonic(), r._w[r._values.gen_w], gens(r)
            last = {p: r.entries[p].stamp for p in range(1, 10)}
            k = 0
            while time.monotonic() - t0 < 5.0:
                r.set_value(c["id"], v["min"] + 1 + k % 5)
                k += 1
                poll_until([r], lambda: False, timeout=0.05, dt=0.01)
            dt = time.monotonic() - t0
            refresh = {p: 0 for p in range(1, 10)}
            events = {p: 0 for p in range(1, 10)}
            for t in r.takes[n0:]:
                if t[2] == last[t[1]]:
                    refresh[t[1]] += 1
                else:
                    events[t[1]] += 1
                last[t[1]] = t[2]
            vals = (r._w[r._values.gen_w] - vg0) & A.M
            bumps = [b - a for a, b in zip(g0, gens(r))][1:10]
        finally:
            self.host.cmd("roll 0")
        print(f"\n  rolling 5 s, 9 pages watched, Swing (page 8) set 20/s: value events {vals / dt:.0f}/s; "
              f"value refreshes by page {refresh}; republished by events {events} (page_gen bumps {bumps})",
              file=sys.stderr)
        self.assertGreater(vals, 50)
        self.assertGreaterEqual(refresh[8], 3, "page 8 refreshed while its value changes")
        self.assertLessEqual(refresh[8], dt + 1, "at most once a second")
        for p in range(1, 8):
            self.assertEqual(refresh[p], 0, f"page {p}: no refresh for another page's value")

    def test_09_quit(self):
        r = self.r
        r.close()
        self.readers.remove(r)


class Busy(Base):
    """Every page view 100 ms late (ANTON_SHM_VIEW_DELAY_MS): the publisher keeps its pace"""
    ENV = {"ANTON_SHM_VIEW_DELAY_MS": "100"}

    def test_values_flow_while_the_worker_is_busy(self):
        r = self.reader()
        r.show(page=0)
        r.watch(ALL)
        self.assertTrue(poll_until([r], lambda: r.attached and r.page_gens is not None
                                   and self.fresh(r, range(1, 10)), timeout=10))
        all0 = r.page_gens.all_gen
        # a load in the host (its burst: 9 pages of 100 ms), the reader on a thread meanwhile
        th = threading.Thread(target=lambda: self.host.cmd(f"preset 0 {PRESET}"))
        th.start()
        try:
            self.assertTrue(poll_until([r], lambda: r.page_gens.all_gen != all0
                                       and not r.status & A.STATUS_LOADING, timeout=10, dt=0.002))
        finally:
            th.join()
        t_end = time.monotonic()
        bumped = gens(r)   # (a view in flight when the load began comes with an older stamp)
        self.assertTrue(r.burst_in_progress(), "the burst runs (9 x 100 ms)")
        # the burst in priority order (§7.4): the current page, then the others by page id
        order = []
        poll_until([r], lambda: [order.append(t[1]) for t in r.takes[len(order):]] and False, timeout=0.25,
                   dt=0.002)
        # values through the ring while the worker is busy: back at the publisher's pace
        c = next(c for c in r.entries[8].view["controls"] if c.get("values")
                 and c["values"][0]["max"] - c["values"][0]["min"] >= 3)
        lat = []
        beats = r._w[A.W_WRITER_BEAT]
        for k in range(5):
            v = c["values"][0]
            target = v["min"] + (k % 2) + 1
            t = time.monotonic()
            r.set_value(c["id"], target)
            self.assertTrue(poll_until([r], lambda: r.values[(c["id"], v.get("id", "value"))].display == target,
                                       timeout=2, dt=0.002))
            lat.append(time.monotonic() - t)
        self.assertTrue(r.burst_in_progress() or time.monotonic() - t_end > 0.7,
                        "(measured during the burst)")
        self.assertLess(max(lat), 0.08, f"a value's round trip during the burst: {lat}")
        self.assertNotEqual(r._w[A.W_WRITER_BEAT], beats, "the heartbeat moves")
        self.assertTrue(poll_until([r], lambda: r.burst_done == r.page_gens.all_gen, timeout=5))
        burst = time.monotonic() - t_end
        after = [t[1] for t in r.takes if t[0] >= t_end - 0.05 and (t[2] - bumped[t[1]]) & A.M < 0x80000000]
        self.assertEqual(after[0], 1, f"the current page first ({after})")
        firsts = list(dict.fromkeys(after))
        self.assertEqual(firsts[:9], list(range(1, 10)), f"then the others by page id ({after})")
        print(f"\n  views 100 ms late: value round trips during the burst {max(lat) * 1000:.0f} ms at most; "
              f"burst_done {burst * 1000:.0f} ms after LOADING cleared", file=sys.stderr)
        self.assertGreater(burst, 0.5)


class SizeClasses(Base):
    """Step Seq mk2 with a small class just above page 1's view: the detail's overlay makes page 1
    outgrow it"""
    LAYOUT = None

    @classmethod
    def setUpClass(cls):
        # page 1's view, with and without the overlay, from a host with the default sizes
        cls.start()
        r = cls.reader()
        r.show(page=0)
        ok = poll_until([r], lambda: r.attached and 1 in r.entries, timeout=10)
        n1 = len(r.entries[1].raw) if ok else 0
        for ev in (L.TOUCH_DOWN, L.TOUCH_LONG, L.TOUCH_UP):
            r.touch_control(91, ev, 100.0, 60.0)
            time.sleep(0.05)
        ok = ok and poll_until([r], lambda: r.detail is not None and r.entries[1].view.get("overlay"), timeout=5)
        n1o = len(r.entries[1].raw) if ok else 0
        cls.tearDownClass()
        cls.sizes = (n1, n1o)
        small = (n1 + n1o) // 2 + 16
        cls.ENV = {"ANTON_SHM_PV_SMALL": str(small), "ANTON_SHM_PV_SMALL_FIT": str(small)}
        cls.small = small
        cls.start()

    def test_page_outgrows_small(self):
        n1, n1o = self.sizes
        self.assertGreater(n1o, n1 + 32, f"the overlay makes page 1's view longer ({n1} -> {n1o})")
        r = self.reader()
        r.show(page=0)
        r.watch(1 << 2 | 1 << 3 | 1 << 4)
        self.assertTrue(poll_until([r], lambda: r.attached and self.fresh(r, (1, 2, 3, 4)), timeout=10))
        self.assertEqual(r.entries[1].cap, self.small, "page 1: small")
        for p in (2, 3, 4):
            self.assertEqual(r.entries[p].cap, 256 * 1024, f"page {p}: large (its view is above the small class)")
        others = {p: (r.dir[p], r.entries[p].layout_gen) for p in (2, 3, 4)}
        old1 = r.dir[1]
        for ev in (L.TOUCH_DOWN, L.TOUCH_LONG, L.TOUCH_UP):
            r.touch_control(91, ev, 100.0, 60.0)
            time.sleep(0.05)
        self.assertTrue(poll_until([r], lambda: r.detail is not None and self.fresh(r, (1, 5))
                                   and r.entries[1].view.get("overlay") is not None, timeout=5))
        self.assertEqual(r.entries[1].cap, 256 * 1024, "page 1 moved to a large entry")
        self.assertNotEqual(r.dir[1][1:], old1[1:], "at other offsets")
        for p in (2, 3, 4):
            self.assertEqual(r.dir[p], others[p][0], f"page {p} not moved")
            self.assertEqual(r.entries[p].layout_gen, others[p][1], f"page {p}'s layout_gen kept")
        r.detail_close()
        self.assertTrue(poll_until([r], lambda: r.detail is None and self.fresh(r, (1,)), timeout=3))
        self.assertEqual(r.entries[1].cap, 256 * 1024, "a capacity never shrinks before a release")


def tearDownModule():
    if STATS:
        print("\n  the writer's notes (ANTON_SHM_STATS):", file=sys.stderr)
        for line in STATS:
            print("   ", line, file=sys.stderr)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--build", default=str(L.BUILD))
    ap.add_argument("--harness-log", help="the host's stderr into this file (sanitizer reports)")
    ap.add_argument("-v", "--verbose", action="store_true")
    args, rest = ap.parse_known_args()
    global HARNESS_LOG
    L.BUILD = Path(args.build).resolve()
    HARNESS_LOG = args.harness_log
    if not (L.BUILD / "lv2_harness").exists():
        print(f"SKIP: no {L.BUILD / 'lv2_harness'}")
        return 77
    unittest.main(argv=[sys.argv[0]] + rest, verbosity=2 if args.verbose else 1)


if __name__ == "__main__":
    sys.exit(main())
