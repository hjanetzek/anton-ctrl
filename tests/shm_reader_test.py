#!/usr/bin/env python3
"""shm_reader_test.py - the reader side of the Anton plugin's shared memory protocol
(docs/lv2-shm-protocol.md, protocol 1): zynlibs/anton/anton_shm.py against the fake writer
zynlibs/anton/anton_shm_writer.py, which follows the spec's C writer sketch; and
zynlibs/anton/anton_grid.py on the recorded page views. No JACK, no libanton.

- attaching: the glob, several slots (shm_slot), header checks (slot, pid, magic, version),
  re-attach on a re-created file (new nonce, new inode), the writer gone, the writer heartbeat;
- double buffers: a copy overlapping a publish dropped and taken at the next poll; a parse
  failure final for its gen; the idle poll;
- VALUES: in order, lapped between polls (resume at gen - 384), lapped during a copy, a
  resume into slots never written (no loop), a snapshot older than applied records (values_at
  rewind), a snapshot newer;
- WIDGETS: frames, a reassignment during a copy, length 0 (keep the last);
- reader blocks: claim, beat, presence, widgets_gen seqlock, several readers (blocks 0 and 1,
  VIEW served to block 0 only), take-over of a silent live block after 5 s, a dead owner's,
  VIEW_PER_READER, the shared attachment per process (acquire);
- commands: records as sent, a busy lock (kept queued, turn deltas summed), a full ring,
  value ids over 32 bytes refused, bursts from several processes;
- display-only (the .cmd not writable): no block, no commands, VIEW index 0;
- the error seqlock; stale files swept;
- concurrency: a writer process publishing as fast as it can (min_gap 0) and pushing values,
  the reader never taking a torn view or record (--stress SECONDS, default 1).

With --writer real the same tests run against the plugin's writer (plugins/lv2/shm_writer.cpp,
build/libanton_shm_writer.so, through tests/shm_real_writer.py) instead of the fake.

    tests/shm_reader_test.py [--stress SECONDS] [--writer fake|real] [--writer-lib PATH] [-v]
"""
import argparse
import json
import logging
import multiprocessing as mp
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import zlib
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton_shm as A  # noqa: E402
import anton_shm_writer as W  # noqa: E402
import anton_grid as G  # noqa: E402

STRESS = 1.0
PAGES = HERE / "fixtures" / "presets-pages"
GRID = HERE / "fixtures" / "grid"


class Clock:
    def __init__(self):
        self.t = 1000.0

    def __call__(self):
        return self.t


def shm_base():
    return "/dev/shm" if os.path.isdir("/dev/shm") and os.access("/dev/shm", os.W_OK) else None


def view_json(page=1, controls=(), name="Main"):
    return {"page": {"id": page, "name": name}, "controls": list(controls), "groups": []}


def control(cid, value, vid="value", text=None, **kw):
    c = {"id": cid, "type": "fader", "name": f"C{cid}", "visible": True, "cell": {"row": 1, "column": cid},
         "span": {"columns": 1, "rows": 1}, "inputs": [{"potId": cid, "valueId": vid}],
         "values": [{"id": vid, "min": 0, "max": 127, "value": value, "midiValue": int(value),
                     "text": str(text if text is not None else value)}]}
    c.update(kw)
    return c


class Base(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="anton-shm-test-", dir=shm_base())
        self.clock = Clock()
        self.writers, self.readers = [], []

    def tearDown(self):
        for r in self.readers:
            r.close()
        for w in self.writers:
            w.close()
        shutil.rmtree(self.dir, ignore_errors=True)

    def writer(self, **kw):
        kw.setdefault("shm_dir", self.dir)
        kw.setdefault("clock", self.clock)
        kw.setdefault("min_gap", 0)
        kw.setdefault("sizes", {"pool": 1 << 20})
        w = W.ShmWriter(**kw).create()
        self.writers.append(w)
        return w

    def reader(self, pid=None, **kw):
        kw.setdefault("shm_dir", self.dir)
        kw.setdefault("clock", self.clock)
        r = A.AntonShm(os.getpid() if pid is None else pid, **kw)
        self.readers.append(r)
        return r

    def tick(self, r, dt=0.05):
        self.clock.t += dt
        return r.poll()


class Attach(Base):
    def test_basic(self):
        w = self.writer(slot=3)
        w.publish_pages({"current": 1, "device": "mk2", "pages": [{"id": 1, "name": "Main"}]})
        w.publish_view(view_json(1, [control(1, 64)]), page=1)
        r = self.reader()
        ch = r.poll()
        self.assertTrue(r.attached and r.full)
        self.assertEqual((r.slot, r.block), (3, 0))
        self.assertIn("attach", ch.kinds)
        self.assertEqual(r.pages["current"], 1)
        self.assertEqual(r.values[(1, "value")].display, 64.0)
        self.assertEqual(r.view_meta.page, 1)
        self.assertFalse(r.poll(), "an idle poll finds nothing")

    def test_no_file_and_retry(self):
        r = self.reader()
        self.assertFalse(r.poll() or r.attached)
        self.writer()
        self.assertFalse(self.tick(r, 0.5) or r.attached, "retries once a second")
        self.tick(r, 0.6)
        self.assertTrue(r.attached)

    def test_several_slots(self):
        self.writer(slot=1)
        self.writer(slot=2)
        r = self.reader()
        r.poll()
        self.assertFalse(r.attached, "several files: the shm_slot port decides")
        r2 = self.reader(slot_port=lambda: 2)
        r2.poll()
        self.assertEqual(r2.slot, 2)

    def test_header_checks(self):
        w = self.writer(slot=1)
        os.rename(w.path, os.path.join(self.dir, f"anton_{os.getpid()}_5"))
        r = self.reader()
        r.poll()
        self.assertFalse(r.attached, "the header's slot must match the name")

    def test_recreated(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        w.push_values([(1, "value", 5.0, 5, "5")])
        r.poll()
        nonce, ino = r.nonce, r._ino
        self.assertIn((1, "value"), r.values)
        # a crash and a new instance with the same pid: rename over, the old inode intact
        w2 = self.writer()
        self.assertNotEqual(w2.nonce, nonce)
        r.poll()
        self.assertEqual(r.nonce, nonce, "checked once a second")
        ch = self.tick(r, 1.1)
        self.assertIn("detach", ch.kinds)
        self.tick(r, 1.1)
        self.assertTrue(r.attached)
        self.assertEqual(r.nonce, w2.nonce)
        self.assertNotEqual(r._ino, ino)
        self.assertNotIn((1, "value"), r.values, "nothing kept from the old instance")

    def test_cleanup_and_pid_change(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        w.cleanup()
        self.writers.remove(w)
        ch = self.tick(r, 1.1)
        self.assertIn("detach", ch.kinds)
        self.assertFalse(r.attached)
        r.set_pid(os.getppid())
        self.tick(r, 1.1)
        self.assertFalse(r.attached)

    def test_writer_heartbeat(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        self.assertTrue(r.responding)
        for _ in range(3):
            w.beat()
            self.tick(r, 0.9)
        self.assertTrue(r.responding)
        ch = self.tick(r, 2.1)
        self.assertFalse(r.responding)
        self.assertIn("responding", ch.kinds)
        w.beat()
        self.tick(r)
        self.assertTrue(r.responding)

    def test_status_and_error_seqlock(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        w.set_status(A.STATUS_RUNTIME_ALIVE | A.STATUS_LOADING)
        self.assertIn("status", self.tick(r).kinds)
        self.assertTrue(r.status & A.STATUS_LOADING)
        seen = []
        w.set_error(-5, 7, 123, "refused", torn_hook=lambda: seen.append(r.poll()))
        self.assertNotIn("error", seen[0].kinds, "odd error_gen: skipped")
        self.tick(r)
        self.assertEqual(r.error, A.Error(-5, 7, 123, "refused"))


class DoubleBuffers(Base):
    def test_overlap_dropped(self):
        w = self.writer()
        w.publish_view(view_json(1, [control(1, 1)]), page=1)
        r = self.reader()
        r.poll()
        w.publish_view(view_json(1, [control(1, 2)]), page=1)
        # the writer publishes twice while the reader copies: the buffer it copies is rewritten
        hits = []

        def during(sid):
            if sid == A.SEC_VIEW and not hits:
                hits.append(1)
                w.publish_view(view_json(1, [control(1, 3)]), page=1)
                w.publish_view(view_json(1, [control(1, 4)]), page=1)
        r._after_copy = during
        ch = self.tick(r)
        self.assertNotIn("view", ch.kinds, "the copy is dropped")
        self.assertEqual(r.values[(1, "value")].display, 1.0)
        r._after_copy = None
        ch = self.tick(r)
        self.assertIn("view", ch.kinds)
        self.assertEqual(r.values[(1, "value")].display, 4.0)

    def test_parse_failure_final(self):
        w = self.writer()
        w.publish_pages(b"{not json")
        r = self.reader()
        with self.assertLogs("anton_shm", "WARNING") as cm:
            r.poll()
            w.push_values([(1, "value", 1.0, 1, "1")])      # moves gen_any, PAGES unchanged
            self.tick(r)
        self.assertEqual(len([m for m in cm.output if "section 1" in m]), 1, "logged once")
        w.publish_pages({"current": 2})
        self.tick(r)
        self.assertEqual(r.pages, {"current": 2})

    def test_layout_gen(self):
        w = self.writer()
        r = self.reader()
        w.publish_view(view_json(1, [control(1, 1)]), page=1)
        self.assertIn("layout", r.poll().kinds)
        w.publish_view(view_json(1, [control(1, 2)]), page=1)
        ch = self.tick(r)
        self.assertIn("view", ch.kinds)
        self.assertNotIn("layout", ch.kinds, "a recolour or value: no rebuild")
        w.publish_view(view_json(1, [control(1, 2)]), page=1, layout=True)
        self.assertIn("layout", self.tick(r).kinds)


class Values(Base):
    def test_in_order(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        w.push_values([(1, "value", float(i), i, str(i)) for i in range(100)])
        ch = self.tick(r)
        self.assertEqual(r.values[(1, "value")], A.Value(99.0, 99, "99", 0))
        self.assertEqual(ch.values, {(1, "value")})

    def test_lapped_between_polls(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        w.push_values([(i % 700 + 1, "value", float(i), 0, str(i)) for i in range(700)])
        self.tick(r)
        # resumed at gen - 384: the last 384 records applied, the first 316 not
        self.assertEqual(r.values[(700, "value")].display, 699.0)
        self.assertEqual(r.values[(700 - 383, "value")].display, 316.0)
        self.assertNotIn((700 - 384, "value"), r.values)
        self.assertEqual(r._r, w.values_gen())

    def test_lapped_during_copy(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        w.push_values([(1, "value", 1.0, 1, "1"), (2, "value", 2.0, 2, "2")])
        done = []

        def during(sid):
            if sid == A.SEC_VALUES and not done:
                done.append(1)
                w.push_values([(3, "value", float(i), 0, "x") for i in range(512)])
        r._after_copy = during
        self.tick(r)
        self.assertNotIn((1, "value"), r.values, "a record overwritten during its copy is not taken")
        self.assertEqual(r.values[(3, "value")].display, 511.0)

    def test_resume_into_unwritten(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        w.push_values([(1, "value", 1.0, 1, "1")] * 10)
        r._r = (w.values_gen() + 5) & A.M       # (a cursor ahead: as after a wrong snapshot)
        self.tick(r)
        self.assertEqual(r._r, w.values_gen(), "no endless resume into slots never written")
        w.push_values([(2, "value", 2.0, 2, "2")])
        self.tick(r)
        self.assertEqual(r.values[(2, "value")].display, 2.0)

    def test_snapshot_older_than_records(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        at = w.values_gen()
        w.push_values([(1, "value", 10.0, 10, "10")])
        self.tick(r)
        self.assertEqual(r.values[(1, "value")].display, 10.0)
        # a snapshot taken before that record (its values_at), with the old value
        w.publish_view(view_json(1, [control(1, 5)]), page=1, values_at=at)
        self.tick(r)
        self.assertEqual(r.values[(1, "value")].display, 10.0, "the newer record re-applied on top")

    def test_snapshot_newer(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        w.push_values([(1, "value", 10.0, 10, "10")])
        w.publish_view(view_json(1, [control(1, 20)]), page=1)       # values_at = gen now
        self.tick(r)
        self.assertEqual(r.values[(1, "value")].display, 10.0, "older records after a newer snapshot")
        w.push_values([(1, "value", 21.0, 21, "21")])
        self.tick(r)
        self.assertEqual(r.values[(1, "value")].display, 21.0)


class Widgets(Base):
    def test_frames(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        w.set_widgets([(7, 146, 146), (8, 10, 10)])
        w.publish_frame(7, b"ED7", 1)
        ch = self.tick(r)
        self.assertEqual(r.frames[7], A.Frame(b"ED7", 1))
        self.assertEqual(ch.frames, {7})
        self.assertGreaterEqual(r.directory[7][1], 65536 + 4 * 146 * 146)
        w.publish_frame(8, b"ED8", 1)
        self.assertEqual(self.tick(r).frames, {8})
        self.assertFalse(self.tick(r))

    def test_reassigned_during_copy(self):
        w = self.writer()
        r = self.reader()
        w.set_widgets([(7, 10, 10)])
        w.publish_frame(7, b"old", 1)
        r.poll()
        w.publish_frame(7, b"new", 2)
        done = []

        def during(sid):
            if sid == A.SEC_WIDGETS and not done:
                done.append(1)
                w.set_widgets([(9, 10, 10)])
                w.publish_frame(9, b"nine", 1)
        r._after_copy = during
        self.tick(r)
        self.assertEqual(r.frames[7].data, b"old", "dropped: the directory moved during the copy")
        r._after_copy = None
        self.tick(r)
        self.assertEqual(r.frames[9].data, b"nine")

    def test_empty_keeps_last(self):
        w = self.writer()
        r = self.reader()
        w.set_widgets([(7, 10, 10)])
        w.publish_frame(7, b"one", 1)
        r.poll()
        w.set_widgets([(7, 10, 10), (8, 10, 10)])       # 7 unchanged, 8 new without a frame
        self.tick(r)
        self.assertEqual(r.frames[7].data, b"one")
        self.assertNotIn(8, r.frames)


class Blocks(Base):
    def test_claim_beat_presence(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        r.show(page=3, widgets=[11, 12], widget_rate=15)
        for _ in range(4):
            self.tick(r, 0.25)
            blocks = w.readers()
        b = blocks[0]
        self.assertTrue(b.present)
        self.assertEqual((b.owner_pid, b.page, b.widgets_mode, b.widgets, b.widget_rate),
                         (os.getpid(), 3, A.WIDGETS_LIST, [11, 12], 15))
        self.assertEqual(w.view_block(blocks), (0, 3))
        r.hide()
        for _ in range(6):
            self.tick(r, 0.25)
        self.assertFalse(w.readers()[0].present, "a hidden UI stops beating")
        self.assertEqual(w.readers()[0].owner_pid, os.getpid(), "and keeps its block")

    def test_widgets_seqlock(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        b = (W.CMD_BLOCKS_OFF + r.block * A.BLOCK_SIZE) // 4
        r._cw[b + A.B_WGEN] |= 1                         # (as mid-change)
        self.assertIsNone(w.readers()[0].widgets, "odd: skipped this pass")
        r._cw[b + A.B_WGEN] += 1
        r.show(widgets=[5])
        self.assertEqual(w.readers()[0].widgets, [5])
        self.assertEqual(r._cw[b + A.B_WGEN] % 2, 0)

    def test_several_readers(self):
        w = self.writer()
        r0, r1 = self.reader(), self.reader()
        r0.poll()
        r1.poll()
        self.assertEqual((r0.block, r1.block), (0, 1))
        r0.show(page=2)
        r1.show(page=5)
        for _ in range(3):
            self.tick(r0, 0.25)
            r1.poll()
            blocks = w.readers()
        self.assertEqual([b.present for b in blocks[:2]], [True, True])
        blk, page = w.view_block(blocks)
        w.publish_view(view_json(page), page=page, block=blk)
        self.tick(r0)
        r1.poll()
        self.assertTrue(r0.view_served)
        self.assertFalse(r1.view_served, "v1: VIEW follows the lowest present block")
        self.assertEqual(r1.view_meta.page, 2)

    def test_take_over_silent_block(self):
        w = self.writer()
        pid = os.getpid()
        cw = w.cw
        for i in range(4):          # four live owners (our own pid) that never beat
            cw[(W.CMD_BLOCKS_OFF + i * A.BLOCK_SIZE) // 4] = pid
        r = self.reader()
        r.poll()
        self.assertIsNone(r.block)
        for _ in range(4):
            self.tick(r, 1.05)
        self.assertIsNone(r.block, "not before 5 s")
        self.tick(r, 1.05)
        self.assertIsNotNone(r.block, "taken over after 5 s of silence")
        self.assertEqual(w.readers()[r.block].owner_pid, pid)

    def test_dead_owner(self):
        p = subprocess.Popen([sys.executable, "-c", "pass"])
        p.wait()
        w = self.writer()
        for i in range(4):
            w.cw[(W.CMD_BLOCKS_OFF + i * A.BLOCK_SIZE) // 4] = p.pid if i == 2 else os.getpid()
        r = self.reader()
        r.poll()
        self.assertEqual(r.block, 2, "a dead owner's block is free")

    def test_evicted(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        w.cw[(W.CMD_BLOCKS_OFF + r.block * A.BLOCK_SIZE) // 4] = 1      # someone else took it
        ch = self.tick(r)
        self.assertIn("block", ch.kinds)
        self.tick(r, 1.1)
        self.assertEqual(r.block, 1)

    def test_view_per_reader(self):
        w = self.writer(view_per_reader=True)
        r0, r1 = self.reader(), self.reader()
        r0.poll()
        r1.poll()
        w.publish_view(view_json(1, [control(1, 1)]), page=1, block=0, index=0)
        w.publish_view(view_json(4, [control(1, 4)]), page=4, block=1, index=1)
        self.tick(r0)
        r1.poll()
        self.assertEqual((r0.view_meta.page, r1.view_meta.page), (1, 4))
        self.assertTrue(r0.view_served and r1.view_served)

    def test_shared_per_process(self):
        w = self.writer()
        v1 = A.acquire(os.getpid(), shm_dir=self.dir, clock=self.clock)
        v2 = A.acquire(os.getpid(), shm_dir=self.dir, clock=self.clock)
        self.assertIs(v1.shm, v2.shm)
        v1.poll()
        v1.show(page=2, widgets=[1, 2])
        v2.show(page=2, widgets=[2, 3])
        self.assertEqual((v1.shm.page, v1.shm.widget_list), (2, (1, 2, 3)), "the union on one page")
        v2.show(page=3)
        self.assertEqual((v1.shm.page, v1.shm.widgets_mode), (3, A.WIDGETS_PAGE), "the latest shown page")
        w.push_values([(1, "value", 1.0, 1, "1")])
        self.clock.t += 0.05
        self.assertIn("values", v1.poll().kinds)
        self.assertIn("values", v2.poll().kinds, "each viewer sees every change")
        self.assertEqual(w.readers()[0].owner_pid, os.getpid())
        self.assertEqual(sum(1 for b in w.readers() if b.owner_pid), 1, "one block per process")
        v1.release()
        v2.release()
        self.assertEqual(w.readers()[0].owner_pid, 0, "freed with the last viewer")


class Commands(Base):
    def test_records(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        self.assertTrue(r.set_value(5, 0.123456789012, "value"))
        r.touch_control(9, 1, 12.5, 30.0, touch_id=2)
        r.pot_control(8, 3, 4, delta=-5)
        r.switch_control(4, True, pot=3)
        cmds = w.consume()
        self.assertEqual([(c.cmd, c.control, c.arg, c.flags) for c in cmds],
                         [(A.CMD_SET_VALUE, 5, 0, 0), (A.CMD_TOUCH_CONTROL, 9, 1, 0), (A.CMD_POT_CONTROL, 8, -5, 0),
                          (A.CMD_SWITCH_CONTROL, 4, 1, 3)])
        self.assertEqual((cmds[1].arg2, cmds[1].arg3, cmds[1].value_id), (2, 0, ""), "touch id: arg2")
        self.assertEqual((cmds[2].arg2, cmds[2].arg3), (3, 4), "pot, event: arg2, arg3")
        self.assertEqual(cmds[0].value, 0.123456789012, "f64: a display value round-trips")
        self.assertEqual((cmds[1].value, cmds[1].y), (12.5, 30.0))
        self.assertEqual(cmds[0].producer, os.getpid())
        self.assertEqual(cmds[0].value_id, "value")
        with self.assertRaises(ValueError):
            r.set_value(1, 0, "x" * 33)

    def test_busy_lock_and_coalescing(self):
        import fcntl
        w = self.writer()
        r = self.reader()
        r.poll()
        fd = os.open(w.cmd_path, os.O_RDWR)
        fcntl.flock(fd, fcntl.LOCK_EX)
        t0 = time.monotonic()
        for _ in range(10):
            r.turn_pot(3, 2)
        r.touch_pot(3, False)
        r.turn_pot(3, 1)
        r.pot_control(7, 2, 4, -1)
        r.pot_control(7, 2, 4, -1)
        r.pot_control(7, 2, 2, -1)
        self.assertLess(time.monotonic() - t0, 0.2, "never blocks (2 ms a try)")
        self.assertEqual(r.queued, 5)
        fcntl.flock(fd, fcntl.LOCK_UN)
        os.close(fd)
        self.tick(r)
        cmds = [(c.cmd, c.control, c.arg, c.flags, c.arg2, c.arg3) for c in w.consume()]
        self.assertEqual(cmds, [(A.CMD_TURN_POT, 3, 20, 0, 0, 0), (A.CMD_TOUCH_POT, 3, 0, 0, 0, 0),
                                (A.CMD_TURN_POT, 3, 1, 0, 0, 0), (A.CMD_POT_CONTROL, 7, -2, 0, 2, 4),
                                (A.CMD_POT_CONTROL, 7, -1, 0, 2, 2)])

    def test_full_ring(self):
        w = self.writer()
        r = self.reader()
        r.poll()
        for i in range(300):
            r.set_value(1, i)
        self.assertEqual(r.queued, 300 - W.CMD_CAP)
        got = w.consume()
        self.assertEqual(len(got), W.CMD_CAP)
        self.tick(r)
        got += w.consume()
        self.assertEqual([c.value for c in got], [float(i) for i in range(300)])

    def test_bursts_from_processes(self):
        w = self.writer()
        n, k = 3, 1500
        ctx = mp.get_context("fork") if "fork" in mp.get_all_start_methods() else mp.get_context()
        procs = [ctx.Process(target=_producer, args=(self.dir, os.getpid(), p, k)) for p in range(n)]
        for p in procs:
            p.start()
        got = []
        busy = passes = 0
        deadline = time.monotonic() + 60
        while (any(p.is_alive() for p in procs) or len(got) < n * k) and time.monotonic() < deadline:
            c = w.consume()
            passes += 1
            if c is None:
                busy += 1
            else:
                got += c
            time.sleep(0.002)
        for p in procs:
            p.join()
        self.assertEqual(len(got), n * k)
        for p in range(n):
            seq = [int(c.value) for c in got if c.control == p]
            self.assertEqual(seq, list(range(k)), "each producer's commands in order, none lost or doubled")
        self.assertEqual([c.index for c in got], [i & A.M for i in range(len(got))])


def _producer(d, pid, p, k):
    r = A.AntonShm(pid, shm_dir=d)
    r.poll()
    for i in range(k):
        r.set_value(p, i)
        while r.queued > 64:
            time.sleep(0.001)
            r.flush()
    while r.queued:
        time.sleep(0.001)
        r.flush()
    r._unmap()
    os._exit(0)


class DisplayOnly(Base):
    def test_cmd_not_writable(self):
        w = self.writer()
        w.publish_view(view_json(1, [control(1, 1)]), page=1)
        saved = A._open_cmd

        def refuse(path):
            raise PermissionError(13, "Permission denied", path)
        A._open_cmd = refuse
        try:
            r = self.reader()
            r.poll()
        finally:
            A._open_cmd = saved
        self.assertTrue(r.attached)
        self.assertFalse(r.full)
        self.assertIsNone(r.block)
        self.assertFalse(r.set_value(1, 1.0), "display-only: nothing sent")
        self.assertEqual(r.values[(1, "value")].display, 1.0)
        self.assertFalse(r.view_served)

    @unittest.skipIf(os.geteuid() == 0, "root opens any file")
    def test_real_mode_bits(self):
        w = self.writer()
        os.chmod(w.cmd_path, 0o400)
        r = self.reader()
        r.poll()
        self.assertTrue(r.attached and not r.full)


class Stale(Base):
    def test_sweep(self):
        p = subprocess.Popen([sys.executable, "-c", "pass"])
        p.wait()
        names = [f"anton_{p.pid}_0", f"anton_{p.pid}_0.cmd", f"anton_{p.pid}_1.tmp"]
        for n in names:
            Path(self.dir, n).write_bytes(b"x")
        self.writer()
        live = sorted(os.listdir(self.dir))
        gone = W.ShmWriter.sweep(self.dir)
        self.assertEqual(sorted(gone), sorted(names))
        self.assertEqual(sorted(os.listdir(self.dir)), sorted(set(live) - set(names)))

    def test_leftover_tmp(self):
        Path(self.dir, f"anton_{os.getpid()}_0.tmp").write_bytes(b"x")
        self.writer()
        r = self.reader()
        r.poll()
        self.assertTrue(r.attached)
        self.assertEqual(A.find_slots(os.getpid(), self.dir), [0], ".cmd and .tmp are not slots")


class Stress(Base):
    """A writer process at full speed (min_gap 0), the reader never takes a torn view or record"""

    def test_concurrent(self):
        ctx = mp.get_context("fork") if "fork" in mp.get_all_start_methods() else mp.get_context()
        stop = ctx.Event()
        ready = ctx.Event()
        p = ctx.Process(target=_stress_writer, args=(self.dir, stop, ready))
        p.start()
        ready.wait(10)
        r = A.AntonShm(p.pid, shm_dir=self.dir)
        self.readers.append(r)
        views = recs = 0
        end = time.monotonic() + STRESS
        try:
            while time.monotonic() < end:
                ch = r.poll()
                if "view" in ch.kinds:
                    views += 1
                    v = r.view
                    body = json.dumps(v["controls"]).encode()
                    self.assertEqual(zlib.crc32(body), v["crc"], "a torn view was taken")
                for key in ch.values:
                    val = r.values[key]
                    if key[1] == "s":
                        recs += 1
                        self.assertEqual(val.text, f"{val.display:.0f}", "a torn record was taken")
                        self.assertEqual(val.midi, int(val.display) & 0x7FFFFFFF)
        finally:
            stop.set()
            p.join()
        self.assertGreater(views, 10)
        self.assertGreater(recs, 10)
        if STRESS > 1:
            print(f"\nstress: {views} views and {recs} records taken in {STRESS:.0f} s, none torn", file=sys.stderr)


def _stress_writer(d, stop, ready):
    w = W.ShmWriter(shm_dir=d, min_gap=0, sizes={"pool": 1 << 16, "view": 64 * 1024}).create()
    ready.set()
    i = 0
    while not stop.is_set():
        i += 1
        controls = [{"id": c, "values": [{"id": "v", "value": i, "text": str(i) * (1 + (i + c) % 40)}]}
                    for c in range(1, 1 + i % 50)]
        w.publish_view({"crc": zlib.crc32(json.dumps(controls).encode()), "controls": controls}, page=1)
        w.push_values([(c, "s", float(i * 64 + c), (i * 64 + c) & 0x7FFFFFFF, str(i * 64 + c)) for c in range(16)])
        w.beat()
    w.cleanup()
    os._exit(0)


class Grid(unittest.TestCase):
    """anton_grid on the recorded page views (the same placement as zynthian-ui's Grid model)"""

    def views(self, name):
        return json.loads((PAGES / name).read_text()) if (PAGES / name).exists() else json.loads((GRID / name).read_text())

    def test_mini_page(self):
        view = self.views("grid-test-mini-pages-native.json")[0]
        np = G.native_page(view)
        self.assertEqual(np["grid"], {"columns": 4, "rows": 2, "device": "mini"})
        self.assertEqual(len(np["buttons"]), 4)
        page = G.grid_page(np)
        self.assertEqual(page.rows, 2, "a Mini page shows its whole grid")
        wide = page.cell_at(0, 0)
        self.assertEqual((wide.columns, wide.rows), (2, 1))
        self.assertIs(page.cell_at(0, 1), wide)
        self.assertTrue(all(c.row < 2 for c in page.cells), "context buttons are not cells")
        self.assertEqual(page.labels[0][3], "Osc")

    def test_mk2_pages(self):
        for view in self.views("grid-test-pages-native.json"):
            page = G.view_grid(view)
            places = [(r, c) for cell in page.cells for r in range(cell.row, cell.row + cell.rows)
                      for c in range(cell.column, cell.column + cell.columns)]
            self.assertEqual(len(places), len(set(places)), "no overlaps")
            self.assertIsNone(page.buttons)
            for cell in page.cells:
                self.assertTrue(cell.row + cell.rows <= 6 and cell.column + cell.columns <= 6)

    def test_widgets_and_values(self):
        views = self.views("step-seq-mk2-pages-native.json")
        cells = [c for v in views for c in G.view_grid(v).cells]
        self.assertTrue(any(c.is_widget for c in cells))
        for c in cells:
            if not c.is_widget:
                self.assertTrue(c.values and all(isinstance(k, tuple) and k[0] == c.control for k in c.values))

    def test_detail(self):
        view = self.views("step-seq-mk2-detail-native.json")
        view = view[0] if isinstance(view, list) else view
        ov = next((v.get("overlay") for v in (view if isinstance(view, list) else [view]) if v.get("overlay")), None)
        if ov is None and isinstance(view, dict):
            ov = (view.get("page") or {}).get("overlay") or view.get("overlay")
        if ov:
            r, c, cols, rows = G.detail_place(ov, G.GRID_MK2)
            self.assertTrue(0 <= r < 6 and 0 <= c < 6 and c + cols <= 6 and r + rows <= 6)

    def test_widget_span_pot(self):
        self.assertEqual(G.widget_span([0, 0, 334, 180], 6, 6), (2, 2))
        self.assertEqual(G.widget_span(None, 4, 2, {"columns": 6, "rows": 4}), (4, 1))
        w = {"inputs": [{"potId": 2}, {"potId": 3}], "row": 0, "column": 1, "columns": 2}
        self.assertEqual(G.widget_pot(w, 2, 1, 0, 1), 3)


def main():
    global STRESS
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--stress", type=float, default=STRESS, help="seconds of the concurrency test")
    ap.add_argument("--writer", choices=("fake", "real"), default="fake",
                    help="the writer: the fake (anton_shm_writer.py) or the plugin's (shm_writer.cpp)")
    ap.add_argument("--writer-lib", default=str(REPO / "build" / "libanton_shm_writer.so"),
                    help="--writer real: the library (default build/libanton_shm_writer.so)")
    ap.add_argument("-v", "--verbose", action="store_true")
    args, rest = ap.parse_known_args()
    STRESS = args.stress
    if args.writer == "real":
        sys.path.insert(0, str(HERE))
        import shm_real_writer
        shm_real_writer.load(args.writer_lib)
        W.ShmWriter = shm_real_writer.RealShmWriter
        print(f"the plugin's writer: {args.writer_lib}", file=sys.stderr)
    logging.basicConfig(level=logging.ERROR)
    unittest.main(argv=[sys.argv[0]] + rest, verbosity=2 if args.verbose else 1)


if __name__ == "__main__":
    main()
