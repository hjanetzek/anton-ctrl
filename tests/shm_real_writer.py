#!/usr/bin/env python3
"""shm_real_writer.py - the plugin's shm writer (plugins/lv2/shm_writer.cpp, built as
build/libanton_shm_writer.so with its C test interface) behind the fake writer's interface
(zynlibs/anton/anton_shm_writer.ShmWriter), so that tests/shm_reader_test.py runs the reader
against the real writer: tests/shm_reader_test.py --writer real [--writer-lib PATH].

The mechanics are the C++ writer's (creation, the double buffers, the value ring, the WIDGETS
directory and entries, the header words, the error seqlock, the reader blocks, the command
consumer, the sweep, cleanup); what the publisher thread decides (layout_gen, which page,
when) is the caller's here as in the fake. The .cmd file is mapped here too, read-write, as
`cw` (the tests write reader blocks into it as other readers would).
"""
import ctypes
import json
import mmap
import os
import struct

try:
    from . import anton_shm as S        # (as a package module)
except ImportError:
    import anton_shm as S
import anton_shm_writer as W

PAGE = 4096


class _Sizes(ctypes.Structure):
    _fields_ = [("pages", ctypes.c_uint32), ("view", ctypes.c_uint32), ("detail", ctypes.c_uint32),
                ("values", ctypes.c_uint32), ("dir", ctypes.c_uint32), ("pool", ctypes.c_uint32)]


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
                                      u64, ctypes.c_int, ctypes.c_char_p, ctypes.c_int]
    lib.anton_shmw_nonce.restype = u64
    lib.anton_shmw_nonce.argtypes = [vp]
    lib.anton_shmw_cleanup.argtypes = [vp, ctypes.c_int]
    lib.anton_shmw_close.argtypes = [vp]
    lib.anton_shmw_sweep.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
    lib.anton_shmw_publish_pages.argtypes = [vp, ctypes.c_char_p, u32, u64, ctypes.c_int]
    lib.anton_shmw_publish_view.argtypes = [vp, u32, u32, u32, u32, u32, u32, ctypes.c_char_p, u32, u64,
                                            ctypes.c_int]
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
    if lib.anton_shmw_command_size() != ctypes.sizeof(_Command) or \
            lib.anton_shmw_value_size() != ctypes.sizeof(_Value):
        raise RuntimeError("anton_shm_writer: struct sizes differ from the ctypes mirror")
    _lib = lib
    return lib


class RealShmWriter:
    """anton_shm_writer.ShmWriter's interface over the C++ writer"""

    def __init__(self, pid=None, slot=0, shm_dir=S.SHM_DIR, min_gap=0.020, clock=None, view_per_reader=False,
                 sizes=None, nonce=None):
        import time
        self.lib = _lib
        if self.lib is None:
            raise RuntimeError("shm_real_writer.load(path) first")
        self.pid = os.getpid() if pid is None else pid
        self.slot, self.shm_dir, self.min_gap = slot, shm_dir, min_gap
        self.clock = clock or time.monotonic
        self.view_per_reader = view_per_reader
        sz = {"pages": 64 * 1024, "view": 256 * 1024, "detail": 256 * 1024, "values": 512, "dir": 4096,
              "pool": W.POOL}
        sz.update(sizes or {})
        self.sizes = sz
        self._nonce = nonce or 0
        self.path = os.path.join(shm_dir, f"anton_{self.pid}_{slot}")
        self.cmd_path = self.path + ".cmd"
        self.layout_gen = {}
        self.h = None
        self.cw = self.cmm = None
        self.cfd = None

    def _now(self):
        return int(self.clock() * 1e9) & 0xFFFFFFFFFFFFFFFF

    def create(self):
        s = self.sizes
        sizes = _Sizes(s["pages"], s["view"], s["detail"], s["values"], s["dir"], s["pool"])
        why = ctypes.create_string_buffer(256)
        self.h = self.lib.anton_shmw_create(self.shm_dir.encode(), self.pid, self.slot, ctypes.byref(sizes),
                                            int(self.min_gap * 1e9), self._nonce, int(self.view_per_reader),
                                            why, 256)
        if not self.h:
            raise OSError(why.value.decode())
        self.nonce = self.lib.anton_shmw_nonce(self.h)
        self.cfd = os.open(self.cmd_path, os.O_RDWR)
        self.cmm = mmap.mmap(self.cfd, W.CMD_LEN)
        self.cw = memoryview(self.cmm).cast("I")
        return self

    def _unmap_cmd(self):
        if self.cw is not None:
            self.cw.release()
            self.cw = None
        if self.cmm is not None:
            self.cmm.close()
            self.cmm = None
        if self.cfd is not None:
            os.close(self.cfd)
            self.cfd = None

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

    def publish_pages(self, pages, force=False):
        data = pages if isinstance(pages, (bytes, bytearray)) else json.dumps(pages).encode()
        return bool(self.lib.anton_shmw_publish_pages(self.h, bytes(data), len(data), self._now(), int(force)))

    def publish_view(self, view, page=1, block=S.NONE_BLOCK, layout=False, index=0, detail=False,
                     values_at=None, force=False):
        sid = S.SEC_DETAIL_VIEW if detail else S.SEC_VIEW
        if view is None:
            return bool(self.lib.anton_shmw_publish_view(self.h, sid, index, 0, 0, 0, 0, None, 0, self._now(),
                                                         int(force)))
        key = (sid, index)
        lg, last_page = self.layout_gen.get(key, (0, None))
        if layout or page != last_page:
            lg = (lg + 1) & S.M
        data = view if isinstance(view, (bytes, bytearray)) else json.dumps(view).encode()
        va = self.values_gen() if values_at is None else values_at
        ok = bool(self.lib.anton_shmw_publish_view(self.h, sid, index, va & S.M, lg, page & S.M, block & S.M,
                                                   bytes(data), len(data), self._now(), int(force)))
        if ok:
            self.layout_gen[key] = (lg, page)
        return ok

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
        stride = 10 + 64
        out = (ctypes.c_uint32 * (4 * stride))()
        self.lib.anton_shmw_read_blocks(self.h, int(now * 1e9), out)
        blocks = []
        for i in range(4):
            o = out[i * stride:(i + 1) * stride]
            lst = [x - (1 << 32) if x & 0x80000000 else x for x in o[10:10 + o[9]]] if o[8] & 2 else None
            blocks.append(W.ReaderBlock(i, o[0], o[1], o[2], o[3], lst, o[4], o[5], o[6], o[7], bool(o[8] & 1)))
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
