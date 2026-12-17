#!/usr/bin/env python3
"""shm_real_writer.py - the plugin's shm writer (plugins/lv2/shm_writer.cpp, built as
build/libanton_shm_writer.so with its C test interface) behind the fake writer's interface
(zynlibs/anton/anton_shm_writer.ShmWriter), so that tests/shm_reader_test.py runs the reader
against the real writer: tests/shm_reader_test.py --writer real [--writer-lib PATH].

The mechanics are the C++ writer's (creation, the double buffers, the value ring, the WIDGETS
directory and entries, the header words, the error seqlock, the reader blocks with their
watch_pages, the command consumer, the sweep, cleanup, the PAGE_GENS increments, PAGE_VIEWS'
placement in the size classes, moves, re-layouts, releases, the 20 ms rules of the directory and
the entries, the entry publishes, burst_done); what the publisher thread and the view worker
decide (layout_gen, which page, when; the 10 s release of an entry no longer served, §5.4.2) is
the caller's here as in the fake (anton_shm_fake.Publisher schedules over this writer as over
the fake).

There is one protocol 1 (docs/lv2-shm-protocol.md): the file always has PAGE_GENS and PAGE_VIEWS,
features 0, minor 0. The options of the 1.0 compatibility paths are still accepted so that
callers written for them keep working, and ignored: page_gens= and page_views= (both sections
are always there), view_per_reader= (one VIEW and DETAIL_VIEW, index 0: publish_view with another
index publishes nothing and returns False). self.v11, self.page_gens and self.page_views are
always True.

The .cmd file is mapped here too, read-write, as `cw` (the tests write reader blocks into it as
other readers would), and the state file as `w` (read-write: the few tests that break the file
on purpose write into it, as with the fake; `_publish`, `_gen_any`, `_state_w`, `_pv_state_w`
and `_pv_dir_content` reach past the writer's interface through the library's test hooks).
"""
import ctypes
import json
import logging
import mmap
import os
import struct
import unittest

try:
    from . import anton_shm as S        # (as a package module)
except ImportError:
    import anton_shm as S
import anton_shm_writer as W

PAGE = 4096
PV_LARGE = 256 * 1024
RELEASE_S = 10.0                # §5.4.2: an entry kept this long after its page left the served set
log = logging.getLogger("anton_shm_writer")


class _Sizes(ctypes.Structure):
    _fields_ = [("pages", ctypes.c_uint32), ("view", ctypes.c_uint32), ("detail", ctypes.c_uint32),
                ("values", ctypes.c_uint32), ("dir", ctypes.c_uint32), ("pool", ctypes.c_uint32),
                ("pv_small", ctypes.c_uint32), ("pv_small_fit", ctypes.c_uint32),
                ("pv_nlarge", ctypes.c_uint32), ("pv_nsmall", ctypes.c_uint32)]


class _Sec:
    """a section table entry (offsets from the file) and its last publish through this object"""

    def __init__(self, sid, index, entry, cap, off0, off1):
        self.sid, self.index, self.entry, self.cap, self.off = sid, index, entry, cap, (off0, off1)
        self.last = -1e9


class _Value(ctypes.Structure):
    _fields_ = [("control", ctypes.c_int32), ("midi", ctypes.c_int32), ("origin", ctypes.c_int32),
                ("display", ctypes.c_double), ("value_id", ctypes.c_char * 32), ("text", ctypes.c_char * 48)]


class _Command(ctypes.Structure):
    _fields_ = [("index", ctypes.c_uint32), ("cmd", ctypes.c_uint16), ("flags", ctypes.c_uint16),
                ("control", ctypes.c_int32), ("arg", ctypes.c_int32), ("producer", ctypes.c_uint32),
                ("value", ctypes.c_double), ("y", ctypes.c_double), ("value_id", ctypes.c_char * 33),
                ("arg2", ctypes.c_int32), ("arg3", ctypes.c_int32)]


_lib = None


def load(path):
    """the library (once)"""
    global _lib
    if _lib is not None:
        return _lib
    lib = ctypes.CDLL(str(path))
    vp, u32, u64, i32 = ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint64, ctypes.c_int32
    lib.anton_shmw_create.restype = vp
    lib.anton_shmw_create.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.POINTER(_Sizes), u64,
                                      u64, ctypes.c_char_p, ctypes.c_int]
    lib.anton_shmw_nonce.restype = u64
    lib.anton_shmw_nonce.argtypes = [vp]
    lib.anton_shmw_cleanup.argtypes = [vp, ctypes.c_int]
    lib.anton_shmw_close.argtypes = [vp]
    lib.anton_shmw_sweep.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
    lib.anton_shmw_publish_pages.argtypes = [vp, ctypes.c_char_p, u32, u64, ctypes.c_int]
    lib.anton_shmw_publish_view.argtypes = [vp, u32, u32, u32, u32, u32, ctypes.c_char_p, u32, u64, ctypes.c_int]
    lib.anton_shmw_push_values.argtypes = [vp, ctypes.POINTER(_Value), ctypes.c_int]
    lib.anton_shmw_section_gen.restype = u32
    lib.anton_shmw_section_gen.argtypes = [vp, u32, u32]
    lib.anton_shmw_set_widgets.argtypes = [vp, ctypes.POINTER(i32), ctypes.c_int, u64]
    lib.anton_shmw_publish_frame.argtypes = [vp, i32, ctypes.c_char_p, u32, u32, u64, ctypes.c_int]
    lib.anton_shmw_beat.argtypes = [vp]
    lib.anton_shmw_set_status.argtypes = [vp, u32]
    lib.anton_shmw_set_flags.argtypes = [vp, u32]
    lib.anton_shmw_error_begin.argtypes = [vp, i32, u32, u32, ctypes.c_char_p]
    lib.anton_shmw_error_end.argtypes = [vp]
    lib.anton_shmw_read_blocks.argtypes = [vp, u64, ctypes.POINTER(u32)]
    lib.anton_shmw_consume.argtypes = [vp, ctypes.POINTER(_Command), ctypes.c_int]
    lib.anton_shmw_bump_page_gens.argtypes = [vp, u32, ctypes.c_int, ctypes.c_int]
    lib.anton_shmw_page_gen.restype = u32
    lib.anton_shmw_page_gen.argtypes = [vp, ctypes.c_int, u32]
    lib.anton_shmw_pv_place.argtypes = [vp, u32, u32, u32, u64]
    lib.anton_shmw_pv_place_all.argtypes = [vp, ctypes.POINTER(u32), ctypes.c_int, u32, u64]
    lib.anton_shmw_pv_release.argtypes = [vp, u32, u64]
    lib.anton_shmw_pv_due.argtypes = [vp, u32, u64]
    lib.anton_shmw_pv_publish.argtypes = [vp, u32, ctypes.POINTER(u32), ctypes.c_char_p, u32, u64]
    lib.anton_shmw_pv_entries.restype = u32
    lib.anton_shmw_pv_entries.argtypes = [vp]
    lib.anton_shmw_pv_slot.argtypes = [vp, u32, ctypes.POINTER(u32)]
    lib.anton_shmw_set_burst_done.argtypes = [vp, u32]
    lib.anton_shmw_publish_raw.argtypes = [vp, u32, u32, ctypes.c_char_p, u32, u64, ctypes.c_int]
    lib.anton_shmw_gen_any.argtypes = [vp]
    lib.anton_shmw_offsets.argtypes = [vp, ctypes.POINTER(u32)]
    if lib.anton_shmw_command_size() != ctypes.sizeof(_Command) or \
            lib.anton_shmw_value_size() != ctypes.sizeof(_Value):
        raise RuntimeError("anton_shm_writer: struct sizes differ from the ctypes mirror")
    _lib = lib
    return lib


class RealShmWriter:
    """anton_shm_writer.ShmWriter's interface over the C++ writer"""

    def __init__(self, pid=None, slot=0, shm_dir=S.SHM_DIR, min_gap=0.020, clock=None, view_per_reader=False,
                 sizes=None, nonce=None, page_gens=True, page_views=True):
        import time
        self.lib = _lib
        if self.lib is None:
            raise RuntimeError("shm_real_writer.load(path) first")
        # (page_gens, page_views, view_per_reader: the 1.0 compatibility options, ignored)
        self.page_gens = self.page_views = self.v11 = True
        self.pid = os.getpid() if pid is None else pid
        self.slot, self.shm_dir, self.min_gap = slot, shm_dir, min_gap
        self.clock = clock or time.monotonic
        self.view_per_reader = False
        sz = {"pages": 64 * 1024, "view": 256 * 1024, "detail": 256 * 1024, "values": 512, "dir": 4096,
              "pool": W.POOL, "pv_large": PV_LARGE, "pv_small": 0, "pv_nlarge": 0, "pv_nsmall": 0}
        sz.update(sizes or {})
        if sz["pv_large"] != PV_LARGE:
            raise unittest.SkipTest("the plugin's writer has one large class (256 KiB)")
        self.sizes = sz
        self._nonce = nonce or 0
        self.path = os.path.join(shm_dir, f"anton_{self.pid}_{slot}")
        self.cmd_path = self.path + ".cmd"
        self.layout_gen = {}
        self.h = None
        self.cw = self.cmm = None
        self.cfd = None
        self.w = self.mm = None
        self.fd = None
        # the view worker's bookkeeping (policy, not mechanics: the plugin's worker keeps the same)
        self.pv_layout_gen = {}             # page id -> its layout_gen (§3.6.2: per page id)
        self.pv_last = {}                   # page id -> its last content publish (seconds)
        self.pv_unserved = {}               # page id -> since when it is out of the served set
        self.moves = 0

    def _ns(self, t=None):
        return int((self.clock() if t is None else t) * 1e9) & 0xFFFFFFFFFFFFFFFF

    def _now(self):
        return self._ns()

    def create(self):
        s = self.sizes
        sizes = _Sizes(s["pages"], s["view"], s["detail"], s["values"], s["dir"], s["pool"], s["pv_small"], 0,
                       s["pv_nlarge"], s["pv_nsmall"])
        why = ctypes.create_string_buffer(256)
        self.h = self.lib.anton_shmw_create(self.shm_dir.encode(), self.pid, self.slot, ctypes.byref(sizes),
                                            int(self.min_gap * 1e9), self._nonce, why, 256)
        if not self.h:
            raise OSError(why.value.decode())
        self.nonce = self.lib.anton_shmw_nonce(self.h)
        self.cfd = os.open(self.cmd_path, os.O_RDWR)
        self.cmm = mmap.mmap(self.cfd, W.CMD_LEN)
        self.cw = memoryview(self.cmm).cast("I")
        self.fd = os.open(self.path, os.O_RDWR)
        self.length = os.fstat(self.fd).st_size
        self.mm = mmap.mmap(self.fd, self.length)
        self.w = memoryview(self.mm).cast("I")
        self.secs = {}
        tab, n = self.w[S.W_SECTAB], self.w[S.W_NSEC]
        for i in range(n):
            sid, index, _g, _a, cap, o0, o1 = struct.unpack_from("<HHIIIII", self.mm, tab + 32 * i)
            self.secs[(sid, index)] = _Sec(sid, index, tab + 32 * i, cap, o0, o1)
        off = (ctypes.c_uint32 * 4)()
        self.lib.anton_shmw_offsets(self.h, off)
        self.states_off, self.pv_states_off, self.pv_pool_off, self.pv_pool_size = off[:]
        return self

    def _unmap_cmd(self):
        for mv in ("cw", "w"):
            if getattr(self, mv) is not None:
                getattr(self, mv).release()
                setattr(self, mv, None)
        for m in ("cmm", "mm"):
            if getattr(self, m) is not None:
                getattr(self, m).close()
                setattr(self, m, None)
        for fd in ("cfd", "fd"):
            if getattr(self, fd) is not None:
                os.close(getattr(self, fd))
                setattr(self, fd, None)

    def close(self):
        self._unmap_cmd()
        if self.h:
            self.lib.anton_shmw_close(self.h)
            self.h = None

    def cleanup(self, unlink=True):
        self._unmap_cmd()
        if self.h:
            self.lib.anton_shmw_cleanup(self.h, int(unlink))
            self.h = None

    @staticmethod
    def sweep(shm_dir=S.SHM_DIR):
        out = ctypes.create_string_buffer(65536)
        _lib.anton_shmw_sweep(shm_dir.encode(), out, 65536)
        return [n for n in out.value.decode().split("\n") if n]

    # ---- sections ----

    def section_gen(self, sid, index=0):
        return self.lib.anton_shmw_section_gen(self.h, sid, index)

    def values_gen(self):
        return self.section_gen(S.SEC_VALUES)

    def _published(self, sid, index, ok):
        if ok:
            self.secs[(sid, index)].last = self.clock()
        return ok

    def publish_pages(self, pages, force=False):
        data = pages if isinstance(pages, (bytes, bytearray)) else json.dumps(pages).encode()
        return self._published(S.SEC_PAGES, 0, bool(self.lib.anton_shmw_publish_pages(
            self.h, bytes(data), len(data), self._now(), int(force))))

    def publish_view(self, view, page=1, block=S.NONE_BLOCK, layout=False, index=0, detail=False,
                     values_at=None, force=False):
        sid = S.SEC_DETAIL_VIEW if detail else S.SEC_VIEW
        if index != 0:
            return False                # (no per-reader VIEW: only index 0 exists)
        if view is None:
            return self._published(sid, index, bool(self.lib.anton_shmw_publish_view(
                self.h, sid, 0, 0, 0, 0, None, 0, self._now(), int(force))))
        key = (sid, index)
        lg, last_page = self.layout_gen.get(key, (0, None))
        if layout or page != last_page:
            lg = (lg + 1) & S.M
        data = view if isinstance(view, (bytes, bytearray)) else json.dumps(view).encode()
        va = self.values_gen() if values_at is None else values_at
        ok = bool(self.lib.anton_shmw_publish_view(self.h, sid, va & S.M, lg, page & S.M, block & S.M,
                                                   bytes(data), len(data), self._now(), int(force)))
        if ok:
            self.layout_gen[key] = (lg, page)
        return self._published(sid, index, ok)

    def push_values(self, records):
        arr = (_Value * max(1, len(records)))()
        for k, r in enumerate(records):
            control, vid, disp, midi, text = r[:5]
            v = arr[k]
            v.control, v.midi, v.origin, v.display = control, midi, r[5] if len(r) > 5 else 0, float(disp)
            v.value_id = vid.encode()[:32]
            v.text = text.encode()[:47]
        if records:
            self.lib.anton_shmw_push_values(self.h, arr, len(records))

    def set_widgets(self, widgets, force=True):
        flat = []
        for control, cw, ch in widgets[:64]:
            flat += [int(control), int(cw), int(ch)]
        arr = (ctypes.c_int32 * max(1, len(flat)))(*flat)
        self.lib.anton_shmw_set_widgets(self.h, arr, len(widgets[:64]), self._now())
        return True

    def publish_frame(self, control, data, frame_gen=0):
        return bool(self.lib.anton_shmw_publish_frame(self.h, control, bytes(data), len(data), frame_gen & S.M,
                                                      self._now(), 1 if self.min_gap == 0 else 0))

    # ---- header words ----

    def beat(self):
        self.lib.anton_shmw_beat(self.h)

    def set_status(self, status):
        self.lib.anton_shmw_set_status(self.h, status)

    def set_flags(self, flags):
        self.lib.anton_shmw_set_flags(self.h, flags)

    def set_error(self, code, cmd=0, pid=0, text="", torn_hook=None):
        self.lib.anton_shmw_error_begin(self.h, code, cmd, pid, text.encode()[:63])
        if torn_hook is not None:
            torn_hook()
        self.lib.anton_shmw_error_end(self.h)

    # ---- reader blocks, commands ----

    def readers(self, now=None):
        now = self.clock() if now is None else now
        stride = 11 + 64
        out = (ctypes.c_uint32 * (4 * stride))()
        self.lib.anton_shmw_read_blocks(self.h, int(now * 1e9), out)
        blocks = []
        for i in range(4):
            o = out[i * stride:(i + 1) * stride]
            lst = [x - (1 << 32) if x & 0x80000000 else x for x in o[11:11 + o[9]]] if o[8] & 2 else None
            blocks.append(W.ReaderBlock(i, o[0], o[1], o[2], o[3], lst, o[4], o[5], o[6], o[7], bool(o[8] & 1),
                                        o[10]))
        return blocks

    def view_block(self, blocks):
        for b in blocks:
            if b.present:
                return b.index, b.page
        return None, 0

    def consume(self):
        arr = (_Command * 4096)()
        n = self.lib.anton_shmw_consume(self.h, arr, 4096)
        if n < 0:
            return None
        out = []
        for c in arr[:n]:
            vid = "" if c.cmd in W.NO_VALUE_ID else c.value_id.decode("utf-8", "replace")
            out.append(W.Command(c.index, c.cmd, c.flags, c.control, c.arg, c.producer, c.value, c.y, vid,
                                 c.arg2, c.arg3))
        return out

    # ---- PAGE_GENS (§3.5), the publisher's -------------------------------------------------------

    def bump_pages(self, pages=(), all_pages=False, pages_list=False, torn_hook=None):
        """One pass's increments (§3.5.2) by the C++ writer: page_gen of each page (ids beyond the
        table: entry 0); all_pages: every entry, then all_gen; pages_list: pages_gen. (torn_hook:
        the fake's; not between this writer's stores)"""
        mask = 0
        for p in pages:
            mask |= 1 << (p if 0 < p < S.PV_PAGES else 0)
        if not mask and not all_pages and not pages_list:
            return False
        self.lib.anton_shmw_bump_page_gens(self.h, mask, int(all_pages), int(pages_list))
        if torn_hook is not None:
            torn_hook()
        return True

    def page_gen(self, p):
        return self.lib.anton_shmw_page_gen(self.h, 0, p)

    def all_gen(self):
        return self.lib.anton_shmw_page_gen(self.h, 1, 0)

    def pages_gen(self):
        return self.lib.anton_shmw_page_gen(self.h, 2, 0)

    # ---- PAGE_VIEWS (§3.6), the view worker's -----------------------------------------------------

    def burst_done(self):
        return self.lib.anton_shmw_page_gen(self.h, 3, 0)

    def set_burst_done(self, all_gen):
        self.lib.anton_shmw_set_burst_done(self.h, all_gen & S.M)

    @property
    def pv_entry(self):
        """the page ids that have an entry"""
        m = self.lib.anton_shmw_pv_entries(self.h)
        return {p for p in range(1, S.PV_PAGES) if m >> p & 1}

    @property
    def relayouts(self):
        return (self.section_gen(S.SEC_PAGE_VIEWS) - 1) & S.M      # (the first: the empty directory)

    def pv_offsets(self, p):
        """(class, capacity, (offset 0, offset 1)) of p's entry, or None"""
        out = (ctypes.c_uint32 * 4)()
        if self.lib.anton_shmw_pv_slot(self.h, p, out) < 0:
            return None
        return ("large" if out[3] else "small", out[0], (out[1], out[2]))

    def _expired(self, now):
        m = 0
        for p, t in self.pv_unserved.items():
            if now - t >= RELEASE_S:
                m |= 1 << p
        return m

    def _forget_released(self):
        have = self.pv_entry
        for p in list(self.pv_unserved):
            if p not in have:
                del self.pv_unserved[p]

    def serve(self, pages, now=None):
        """The served set now: pages leaving it keep their entries RELEASE_S (§5.4.2), then are
        released (the C++ writer's re-layout, when the directory is due; else with the next)"""
        now = self.clock() if now is None else now
        for p in self.pv_entry:
            if p in pages:
                self.pv_unserved.pop(p, None)
            else:
                self.pv_unserved.setdefault(p, now)
        release = self._expired(now)
        if release and self.lib.anton_shmw_pv_release(self.h, release, self._ns(now)):
            self._forget_released()

    def place_all(self, want, now=None):
        """n pages placed in one re-layout (the worker's batch): want [(page, bytes)]; the number
        placed, or -1 (the directory not due)"""
        now = self.clock() if now is None else now
        flat = [x for pb in want for x in pb]
        arr = (ctypes.c_uint32 * max(1, len(flat)))(*flat)
        n = self.lib.anton_shmw_pv_place_all(self.h, arr, len(want), self._expired(now), self._ns(now))
        self._forget_released()
        return n

    def publish_page(self, p, view, values_at=None, stamp=None, layout=False, now=None):
        """A PAGE_VIEWS entry's content, placed and published by the C++ writer (§3.6.2, §3.6.4):
        the prefix (values_at: VALUES' gen now unless given; the page's layout_gen, incremented
        with layout=True; p; stamp: page_gen[p] now unless given), then the JSON. True:
        published; False: deferred (a 20 ms rule); None: no room (logged)"""
        now = self.clock() if now is None else now
        data = bytes(view) if isinstance(view, (bytes, bytearray)) else json.dumps(view).encode()
        n = S.VIEW_PREFIX + len(data)
        if n > PV_LARGE:
            log.warning(f"page {p}: {n} bytes, larger than a large slot: not published")
            return None
        before = self.pv_offsets(p)
        got = self.lib.anton_shmw_pv_place(self.h, p, n, self._expired(now), self._ns(now))
        self._forget_released()
        if got < 0:
            return False
        if got == 0:
            log.warning(f"page {p}: no free slot for {n} bytes")
            return None
        self.pv_unserved.pop(p, None)
        after = self.pv_offsets(p)
        if before is not None and after != before:
            self.moves += 1
        if not self.lib.anton_shmw_pv_due(self.h, p, self._ns(now)):
            return False
        lg = self.pv_layout_gen.get(p, 0)
        if layout:
            lg = (lg + 1) & S.M
        va = self.values_gen() if values_at is None else values_at
        st = self.page_gen(p) if stamp is None else stamp
        prefix = (ctypes.c_uint32 * 4)(va & S.M, lg, p, st & S.M)
        if not self.lib.anton_shmw_pv_publish(self.h, p, prefix, data, len(data), self._ns(now)):
            return False
        self.pv_layout_gen[p] = lg
        self.pv_last[p] = now
        return True

    # ---- past the writer's interface (tests that break the file on purpose) ----------------------

    def _publish(self, s, content, force=False):
        return self._published(s.sid, s.index, bool(self.lib.anton_shmw_publish_raw(
            self.h, s.sid, s.index, bytes(content), len(content), self._now(), int(force))))

    def _gen_any(self):
        self.lib.anton_shmw_gen_any(self.h)

    def _state_w(self, k):
        return (self.states_off + k * S.ENTRY_STATE) // 4

    def _pv_state_w(self, p):
        return (self.pv_states_off + p * S.PV_STATE) // 4

    def _pv_dir_content(self):
        s = self.secs[(S.SEC_PAGE_VIEWS, 0)]
        ew = s.entry // 4
        b = self.w[ew + 2]
        return bytes(self.mm[s.off[b]:s.off[b] + self.w[ew + 6 + b]])
