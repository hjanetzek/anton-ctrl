#!/usr/bin/env python3
"""lv2shm_test.py - anton.lv2's UI state in shared memory (docs/lv2-shm-protocol.md, protocol 1;
plugins/lv2/shm_publisher.cpp, shm_writer.cpp) read by the reader (zynlibs/anton/anton_shm.py)
from this process, the plugin in another: build/lv2_harness --serve, a host driven over stdin
whose instances run in cycles of 256 frames at real time. No JACK.

- the stale files of a process gone swept at instantiate (a live process's kept);
- Step Seq: attach (the glob), the shm_slot port, PAGES, VIEW (the source's current page, then
  the reader's), the header (status, writer heartbeat, readers_present);
- a set_value through the command ring coming back through VALUES; an unknown command's error
  in the error fields;
- a page switch of the reader's block (VIEW follows it, served to the block);
- the detail page: opened by a long press on the step widget (touch_control DOWN, LONG, UP),
  DETAIL_VIEW and its Lua widget watched, closed by detail_close;
- Lua widget frames while the reader's block is present (the transport rolling), at most at
  the widget rate, none once it is hidden;
- a second instance in the process (Euclid Drums): its own files, slot and shm_slot;
- cleanup: an instance's files unlinked at its cleanup, the rest at the host's end.

With --jack (a JACK server: JACK_DEFAULT_SERVER as the other --jack tests; README "A kept VM
for JACK work") the same from real hosts, the reader in this process:
- jalv with Step Seq (zynthian's host, one instance a process): attach (the glob), pages, a
  set_value, the detail by a long press and detail_close, a page
  switch, frames while shown and the transport rolls (build/jacktest the timebase master),
  none while hidden; the files gone when jalv ends;
- Carla with two instances in one process: two files found by the glob, each instance's
  own pages and commands; the files gone when Carla ends.

    tests/lv2shm_test.py [--build build] [--harness-log FILE] [--jack] [-v]
    TSAN_OPTIONS=suppressions=$PWD/tests/tsan.supp tests/lv2shm_test.py --build build-tsan \\
        --harness-log /tmp/lv2shm-tsan.log     # ThreadSanitizer (-DSANITIZE_THREAD=ON)
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton_shm as A  # noqa: E402

BUILD = REPO / "build"
HARNESS_LOG = None      # --harness-log: the host's stderr (its log, sanitizer reports) to this file
TOUCH_DOWN, TOUCH_LONG, TOUCH_UP = 1, 4, 3
ANTON_ENOTIMPL = -8


def shm_base():
    return "/dev/shm" if os.path.isdir("/dev/shm") and os.access("/dev/shm", os.W_OK) else None


class Host:
    """build/lv2_harness --serve"""

    def __init__(self, shm_dir, env=None):
        e = dict(os.environ)
        e["ANTON_SHM_DIR"] = shm_dir
        e.update(env or {})
        self.err = open(HARNESS_LOG, "w") if HARNESS_LOG else subprocess.PIPE
        self.p = subprocess.Popen([str(BUILD / "lv2_harness"), str(BUILD / "anton.lv2"), "--serve"],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.err,
                                  text=True, env=e)
        self.pid = self.p.pid
        self.log = []

    def cmd(self, line, timeout=180):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        t = time.monotonic()
        while time.monotonic() - t < timeout:
            out = self.p.stdout.readline()
            if not out:
                raise RuntimeError(f"the harness ended at {line!r}")
            self.log.append(out.rstrip())
            if out.startswith("FAIL"):
                raise RuntimeError(out)
            if out.startswith("done"):
                return out.split()[1:]
        raise TimeoutError(line)

    def quit(self):
        if self.p.returncode is not None:
            return self.p.returncode, ""
        try:
            self.cmd("quit", timeout=60)
        except (RuntimeError, BrokenPipeError, ValueError):
            pass
        try:
            _, err = self.p.communicate(timeout=60)
        except subprocess.TimeoutExpired:
            self.p.kill()
            _, err = self.p.communicate()
        if HARNESS_LOG:
            self.err.close()
            err = Path(HARNESS_LOG).read_text()
        return self.p.returncode, err or ""


def poll_until(readers, cond, timeout=5.0, dt=0.02):
    t = time.monotonic()
    while time.monotonic() - t < timeout:
        for r in readers:
            r.poll()
        if cond():
            return True
        time.sleep(dt)
    for r in readers:
        r.poll()
    return cond()


class Plugin(unittest.TestCase):
    """One host process for the whole sequence (loads take seconds); the tests run in order"""

    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.mkdtemp(prefix="anton-lv2shm-test-", dir=shm_base())
        # stale files: a process that is gone, and one that lives (ours: kept)
        p = subprocess.Popen([sys.executable, "-c", "pass"])
        p.wait()
        cls.dead = [f"anton_{p.pid}_0", f"anton_{p.pid}_0.cmd", f"anton_{p.pid}_3.tmp"]
        cls.live = f"anton_{os.getpid()}_9"
        for n in cls.dead + [cls.live]:
            Path(cls.dir, n).write_bytes(b"x")
        cls.host = Host(cls.dir)
        cls.readers = []

    @classmethod
    def tearDownClass(cls):
        for r in cls.readers:
            r.close()
        cls.host.quit()
        shutil.rmtree(cls.dir, ignore_errors=True)

    def reader(self, **kw):
        r = A.AntonShm(self.host.pid, shm_dir=self.dir, **kw)
        self.readers.append(r)
        return r

    def files(self):
        return sorted(n for n in os.listdir(self.dir) if n.startswith(f"anton_{self.host.pid}_"))

    # ---- in order ----

    def test_01_sweep_and_attach(self):
        h = self.host
        self.assertEqual(h.cmd("new"), ["inst", "0"])
        left = os.listdir(self.dir)
        self.assertFalse(set(self.dead) & set(left), "a dead process's files swept at instantiate")
        self.assertIn(self.live, left, "a live process's kept")
        self.assertEqual(self.files(), [], "no files before the runtime (a scan)")
        h.cmd("preset 0 Sequencer/Step_Seq.eproj")
        h.cmd("activate 0")
        self.assertEqual(self.files(), [f"anton_{h.pid}_0", f"anton_{h.pid}_0.cmd"])
        st = os.stat(Path(self.dir, f"anton_{h.pid}_0"))
        self.assertEqual(st.st_mode & 0o777, 0o644)
        self.assertEqual(os.stat(Path(self.dir, f"anton_{h.pid}_0.cmd")).st_mode & 0o777, 0o600)
        self.assertEqual(st.st_size % 4096, 0)
        time.sleep(0.05)
        self.assertEqual(h.cmd("slot 0"), ["slot", "0", "0"], "shm_slot: the slot once ready")
        r = self.reader()
        Plugin.r = r
        self.assertTrue(poll_until([r], lambda: r.attached and r.view is not None and r.pages is not None))
        self.assertTrue(r.full)
        self.assertEqual((r.slot, r.writer_pid, r.block), (0, h.pid, 0))
        self.assertEqual([p["name"] for p in r.pages["pages"] if not p.get("detail")],
                         ["Steps", "Notes", "Velocity", "Chance"])
        self.assertEqual(r.view["page"]["id"], 1)
        self.assertEqual(r.view_meta.page, 1)
        self.assertEqual(r.view_meta.block, A.NONE_BLOCK, "no reader present: the source's current page")
        self.assertEqual(r.status & (A.STATUS_RUNTIME_ALIVE | A.STATUS_LOADING | A.STATUS_NO_PRESET),
                         A.STATUS_RUNTIME_ALIVE)
        self.assertTrue(r.flags & A.FLAG_ALIVE)
        self.assertFalse(r.flags & A.FLAG_DEVICE_MINI)
        self.assertEqual(struct.unpack_from("<HH", r._mm, 4), (1, 0), "protocol 1, minor 0")
        self.assertEqual(r._w[A.W_FEATURES], 0, "features: reserved, 0")
        ids = [struct.unpack_from("<HH", r._mm, r._w[A.W_SECTAB] + 32 * i) for i in range(r._w[A.W_NSEC])]
        self.assertEqual(ids, [(1, 0), (2, 0), (3, 0), (4, 0), (5, 0), (6, 0), (7, 0), (8, 0)],
                         "the sections, PAGE_GENS (6), PAGE_VIEWS (7) and LANES (8) always")
        self.assertIn((188, "value"), r.values)

    def test_02_present_and_heartbeat(self):
        r = self.r
        r.show(page=0)
        self.assertTrue(poll_until([r], lambda: r.readers_present == 1 and r.view_served, timeout=3))
        self.assertEqual(r.view_meta.page, 1)
        beat = r._w[A.W_WRITER_BEAT]
        time.sleep(0.3)
        self.assertGreater((r._w[A.W_WRITER_BEAT] - beat) & A.M, 0, "the writer heartbeat moves")
        self.assertTrue(r.responding)

    def test_03_set_value(self):
        r = self.r
        c = next(c for c in r.view["controls"] if c["id"] == 188)
        v = c["values"][0]
        target = v["min"] + 3 if v["value"] != v["min"] + 3 else v["min"] + 4
        self.assertTrue(r.set_value(188, target))
        self.assertTrue(poll_until([r], lambda: r.values[(188, "value")].display == target, timeout=3),
                        f"the value came back through VALUES ({r.values[(188, 'value')]}, want {target})")
        # an unknown command: the error fields
        r._send(99, control=1)
        self.assertTrue(poll_until([r], lambda: r.error is not None, timeout=3))
        self.assertEqual((r.error.code, r.error.pid), (ANTON_ENOTIMPL, os.getpid()))
        self.assertIn("99", r.error.text)

    def test_04_page_switch(self):
        r = self.r
        r.show(page=2)
        self.assertTrue(poll_until([r], lambda: r.view_meta.page == 2 and r.view_served, timeout=3))
        self.assertEqual(r.view["page"]["name"], "Notes")
        self.assertEqual(r.pages["current"], 1, "the source's current page stays")
        r.show(page=0)
        self.assertTrue(poll_until([r], lambda: r.view_meta.page == 1, timeout=3))

    def test_05_detail(self):
        r = self.r
        self.assertIsNone(r.detail)
        for ev in (TOUCH_DOWN, TOUCH_LONG, TOUCH_UP):
            r.touch_control(91, ev, 100.0, 60.0)
            time.sleep(0.05)
        self.assertTrue(poll_until([r], lambda: r.detail is not None, timeout=3), "a long press opens the detail")
        self.assertEqual(r.view["overlay"]["page"], 5)
        self.assertEqual(r.detail_meta.page, 5)
        self.assertEqual(r.detail["page"]["id"], 5)
        self.assertTrue(poll_until([r], lambda: 99 in r.directory and 99 in r.frames, timeout=3),
                        "the detail's Lua widget watched (mode 1: the page and its open detail)")
        r.detail_close()
        self.assertTrue(poll_until([r], lambda: r.detail is None, timeout=3), "closed by detail_close")
        self.assertIsNone(r.view["overlay"])
        self.assertTrue(poll_until([r], lambda: 99 not in r.directory, timeout=3))

    def test_06_frames(self):
        r = self.r
        self.host.cmd("roll 1")
        self.assertTrue(poll_until([r], lambda: 91 in r.frames, timeout=3))
        self.assertEqual(r.frames[91].data[:2], b"ED")
        seen = set()
        t = time.monotonic()
        while time.monotonic() - t < 2.0:
            r.poll()
            seen.add(r.frames[91].frame_gen)
            time.sleep(0.005)
        self.assertGreater(len(seen), 4, "frames while the transport rolls (the playhead)")
        self.assertLessEqual(len(seen), 2.0 * 30 + 3, "at most the widget rate (30)")
        r.hide()
        self.assertTrue(poll_until([r], lambda: r.readers_present == 0, timeout=3), "absent: no beat for 1 s")
        time.sleep(0.2)
        r.poll()
        last = r.frames[91].frame_gen
        time.sleep(1.5)
        r.poll()
        self.assertEqual(r.frames[91].frame_gen, last, "no frames without a present reader")
        self.assertEqual(r.view_meta.block, A.NONE_BLOCK)
        r.show(page=0)
        self.assertTrue(poll_until([r], lambda: r.frames[91].frame_gen != last, timeout=3), "and again when back")
        self.host.cmd("roll 0")

    def test_07_two_instances(self):
        h = self.host
        self.assertEqual(h.cmd("new"), ["inst", "1"])
        h.cmd("preset 1 Sequencer/Euclid_Drums.eproj")
        h.cmd("activate 1")
        self.assertEqual(self.files(), [f"anton_{h.pid}_0", f"anton_{h.pid}_0.cmd", f"anton_{h.pid}_1",
                                        f"anton_{h.pid}_1.cmd"])
        time.sleep(0.05)
        self.assertEqual(h.cmd("slot 1"), ["slot", "1", "1"])
        r1 = self.reader(slot_port=lambda: 1)
        Plugin.r1 = r1
        self.assertTrue(poll_until([r1, self.r], lambda: r1.attached and r1.view is not None and r1.pages))
        self.assertEqual(r1.slot, 1)
        self.assertNotEqual(r1.nonce, self.r.nonce)
        self.assertNotEqual(r1.pages["pages"][0]["name"], "Steps")
        r1.show(page=0)
        self.assertTrue(poll_until([r1, self.r], lambda: r1.view_served, timeout=3))
        self.assertTrue(self.r.view_served, "each instance its own reader blocks")

    def test_08_cleanup(self):
        h = self.host
        r1 = self.r1
        h.cmd("free 1")
        self.assertEqual(self.files(), [f"anton_{h.pid}_0", f"anton_{h.pid}_0.cmd"],
                         "an instance's cleanup unlinks its own two files")
        time.sleep(1.1)
        self.assertTrue(poll_until([r1], lambda: not r1.attached, timeout=3))
        self.assertTrue(self.r.attached)

    def test_09_quit(self):
        h = self.host
        code, err = h.quit()
        self.assertEqual(code, 0, err[-2000:])
        self.assertEqual(self.files(), [], "every file removed at the host's end")
        self.assertIn(self.live, os.listdir(self.dir))


# ---- real hosts (--jack) -------------------------------------------------------------------------

JACK = False


def lv2plugin():
    sys.path.insert(0, str(HERE))
    import lv2plugin_test as P
    P.lv2_path(BUILD)
    return P


def wait_files(d, pid, n, timeout=60):
    t = time.monotonic()
    while time.monotonic() - t < timeout:
        if len(A.find_slots(pid, d)) >= n:
            return True
        time.sleep(0.1)
    return False


@unittest.skipUnless(JACK or "--jack" in sys.argv, "--jack: a JACK server")
class Jalv(unittest.TestCase):
    def setUp(self):
        self.jalv = shutil.which("jalv")
        if not self.jalv:
            self.skipTest("no jalv")
        self.P = lv2plugin()
        self.dir = tempfile.mkdtemp(prefix="anton-lv2shm-jalv-", dir=shm_base())
        env = self.P.lv2_env(BUILD)
        env["ANTON_SHM_DIR"] = self.dir
        self.client = "antonshmtest"
        self.p = subprocess.Popen([self.jalv, "-x", "-n", self.client, "urn:anton:lv2"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)
        self.readers = []

    def tearDown(self):
        for r in self.readers:
            r.close()
        if self.p.poll() is None:
            self.p.kill()
            self.p.communicate()
        shutil.rmtree(self.dir, ignore_errors=True)

    def jalv_cmd(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()

    def test_jalv(self):
        self.jalv_cmd("preset urn:anton:preset:sequencer:step_seq")
        self.assertTrue(wait_files(self.dir, self.p.pid, 1), "jalv's instance made its files")
        r = A.AntonShm(self.p.pid, shm_dir=self.dir)
        self.readers.append(r)
        self.assertTrue(poll_until([r], lambda: r.attached and r.view is not None and r.pages is not None
                                   and not r.status & A.STATUS_LOADING and r.view["page"]["name"] == "Steps",
                                   timeout=60))
        self.assertEqual((r.slot, r.writer_pid), (0, self.p.pid))
        self.assertEqual([p["name"] for p in r.pages["pages"] if not p.get("detail")],
                         ["Steps", "Notes", "Velocity", "Chance"])
        r.show(page=0)
        self.assertTrue(poll_until([r], lambda: r.view_served and r.readers_present == 1, timeout=3))
        # a value through the ring
        v = next(c for c in r.view["controls"] if c["id"] == 188)["values"][0]
        target = v["min"] + 3 if v["value"] != v["min"] + 3 else v["min"] + 4
        r.set_value(188, target)
        self.assertTrue(poll_until([r], lambda: r.values[(188, "value")].display == target, timeout=3))
        # the detail
        for ev in (TOUCH_DOWN, TOUCH_LONG, TOUCH_UP):
            r.touch_control(91, ev, 100.0, 60.0)
            time.sleep(0.05)
        self.assertTrue(poll_until([r], lambda: r.detail is not None and r.detail["page"]["id"] == 5, timeout=3))
        self.assertTrue(poll_until([r], lambda: 99 in r.frames, timeout=3))
        r.detail_close()
        self.assertTrue(poll_until([r], lambda: r.detail is None and r.view["overlay"] is None, timeout=3))
        # a page of the reader's
        r.show(page=3)
        self.assertTrue(poll_until([r], lambda: r.view_meta.page == 3 and r.view_served, timeout=3))
        r.show(page=0)
        self.assertTrue(poll_until([r], lambda: r.view_meta.page == 1, timeout=3))
        # frames while the transport rolls (build/jacktest the timebase master)
        exe = self.P.jacktest_build(BUILD)
        master = self.P.jacktest(exe, self.client, "--master", 120, "--no-input", "--trace", "0.2:locate=0",
                                 "0.5:start", seconds=6.0)
        try:
            self.assertTrue(poll_until([r], lambda: 91 in r.frames, timeout=3))
            seen = set()
            t = time.monotonic()
            while time.monotonic() - t < 2.0:
                r.poll()
                seen.add(r.frames[91].frame_gen)
                time.sleep(0.005)
            self.assertGreater(len(seen), 4, "frames while rolling")
            self.assertLessEqual(len(seen), 63, "at most the widget rate")
            r.hide()
            self.assertTrue(poll_until([r], lambda: r.readers_present == 0, timeout=3))
            time.sleep(0.2)
            r.poll()
            last = r.frames[91].frame_gen
            time.sleep(1.5)
            r.poll()
            self.assertEqual(r.frames[91].frame_gen, last, "none while hidden")
        finally:
            master.communicate(timeout=60)
        # jalv's end: its files removed (SIGTERM with its input open, as lv2plugin_test.py)
        self.p.terminate()
        self.p.communicate(timeout=30)
        self.assertEqual(A.find_slots(self.p.pid, self.dir), [], "the files removed at jalv's end")
        self.assertEqual([n for n in os.listdir(self.dir) if n.startswith("anton_")], [])


@unittest.skipUnless(JACK or "--jack" in sys.argv, "--jack: a JACK server")
class Carla(unittest.TestCase):
    def test_two_instances(self):
        carla = shutil.which("carla")
        if not carla:
            self.skipTest("no carla")
        P = lv2plugin()
        d = tempfile.mkdtemp(prefix="anton-lv2shm-carla-", dir=shm_base())
        work = Path(tempfile.mkdtemp(prefix="lv2shm_test."))
        names = [("antonShmA", "Sequencer/Step_Seq.eproj"), ("antonShmB", "Sequencer/Euclid_Drums.eproj")]
        project = work / "two.carxp"
        project.write_text(P.CARLA_PROJECT % "".join(P.CARLA_PLUGIN % n for n in names))
        env = P.lv2_env(BUILD)
        env["ANTON_SHM_DIR"] = d
        env.setdefault("QT_QPA_PLATFORM", "offscreen")
        p = subprocess.Popen([carla, "--no-gui", str(project)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, env=env)
        readers = []
        try:
            self.assertTrue(wait_files(d, p.pid, 2), "two instances, two files")
            self.assertEqual(A.find_slots(p.pid, d), [0, 1])
            r0 = A.AntonShm(p.pid, shm_dir=d, slot_port=lambda: 0)
            r1 = A.AntonShm(p.pid, shm_dir=d, slot_port=lambda: 1)
            readers += [r0, r1]

            def loaded(r):
                return r.attached and r.pages is not None and r.view is not None \
                    and not r.status & (A.STATUS_LOADING | A.STATUS_NO_PRESET)
            # (Carla activates first: the default preset, then its state: the project's)
            self.assertTrue(poll_until(readers, lambda: loaded(r0) and loaded(r1)
                                       and r0.pages["pages"][0]["name"] != r1.pages["pages"][0]["name"],
                                       timeout=90),
                            f"each instance its own preset ({[r.pages for r in readers]})")
            self.assertNotEqual(r0.nonce, r1.nonce)
            for r in readers:
                r.show(page=0)
            self.assertTrue(poll_until(readers, lambda: r0.view_served and r1.view_served, timeout=3))
            # a command to each
            for r in readers:
                c = next((c for c in r.view["controls"] if c.get("type") == "fader" and c.get("values")), None)
                self.assertIsNotNone(c)
                v = c["values"][0]
                target = v["min"] + 1 if v["value"] != v["min"] + 1 else v["min"] + 2
                r.set_value(c["id"], target)
                key = (c["id"], v.get("id", "value"))
                self.assertTrue(poll_until(readers, lambda: r.values[key].display == target, timeout=3),
                                f"slot {r.slot}: control {c['id']} to {target}")
        finally:
            for r in readers:
                r.close()
            p.terminate()
            try:
                p.communicate(timeout=30)
            except subprocess.TimeoutExpired:
                p.kill()
                p.communicate()
        self.assertEqual([n for n in os.listdir(d) if n.startswith("anton_")], [], "the files removed at Carla's end")
        shutil.rmtree(d, ignore_errors=True)
        shutil.rmtree(work, ignore_errors=True)


def main():
    global BUILD, HARNESS_LOG
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--build", default=str(BUILD))
    ap.add_argument("--harness-log", help="the host's stderr into this file (sanitizer reports)")
    ap.add_argument("--jack", action="store_true", help="jalv and Carla on a JACK server (not the harness)")
    ap.add_argument("-v", "--verbose", action="store_true")
    args, rest = ap.parse_known_args()
    BUILD = Path(args.build).resolve()
    HARNESS_LOG = args.harness_log
    if args.jack:
        rest = rest + ["Jalv", "Carla"]
    if not (BUILD / "lv2_harness").exists():
        print(f"SKIP: no {BUILD / 'lv2_harness'}")
        return 77
    unittest.main(argv=[sys.argv[0]] + rest, verbosity=2 if args.verbose else 1)


if __name__ == "__main__":
    sys.exit(main())
