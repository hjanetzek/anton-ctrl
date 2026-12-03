#!/usr/bin/env python3
"""display_py_random.py - the Python display-list decoder and replayer
(zynlibs/zynelectra/zynelectra_widget.py) on random and mutated lists: a bad
list must give DisplayListError (decode, to_json, paint and render) or be
drawn, nothing else (docs/fuzzing.md; the C++ replayer's is the libFuzzer
harness fuzz_display).

    tests/fuzz/display_py_random.py [--seconds N] [--seed S] [SEED_DIR ...]
    tests/fuzz/display_py_random.py --replay DIR ...   each list once, unmutated

The seeds: display lists (the files of the directories given, e.g.
build-fuzz/corpus/display, and the regression inputs of fuzz_display, whose
first byte is the harness's choice and is dropped); without any, lists made
here. Each round takes a seed or a made list and mutates it (bytes flipped,
cut, repeated, an op's length or a count replaced by an extreme), then
decodes it and, with PySide6, paints it onto a QImage. Exit status 1 and
the input written to display-py-failure-*.bin on the first failure.
"""
import argparse
import os
import random
import struct
import sys
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "zynlibs", "zynelectra"))

import zynelectra_widget as zw  # noqa: E402

EXTREMES_F = [0.0, -0.0, 1.0, -1.0, 1e30, -1e30, 3.4e38, float("inf"), float("-inf"),
	float("nan"), 1e-45, 65535.0, -65536.0, 0.5]
EXTREMES_I = [0, 1, 0xFF, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 1024, 600]


def made_list(rng):
	"""a list made from scratch: a header and some ops, plausible or not"""
	ops = []
	for _ in range(rng.randint(0, 12)):
		opcode = rng.choice([0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x10, 0x11, 0x12, 0x13, 0x14,
			0x15, 0x16, 0x17, 0x1A, 0x1B, 0x1C, 0x1D, 0x20, 0x30, rng.randint(0, 0xFFFF)])
		if opcode in zw._SHAPES:
			layout = zw._SHAPES[opcode][1]
			n = struct.calcsize(layout)
			payload = bytearray(n)
			for at in range(0, n - 3, 4):
				if rng.random() < 0.5:
					struct.pack_into("<f", payload, at, rng.choice(EXTREMES_F))
				else:
					struct.pack_into("<f", payload, at, rng.uniform(-50, 300))
		elif opcode in zw._COLOURS:
			payload = struct.pack("<IB", rng.getrandbits(32), rng.choice([0, 1, 5, 16, 0xFF, 7]))
		elif opcode == 0x20:
			text = bytes(rng.getrandbits(8) for _ in range(rng.randint(0, 10)))
			n = len(text) if rng.random() < 0.8 else rng.choice(EXTREMES_I)
			head = struct.pack("<3f4B2f2H2fI", rng.uniform(0, 100), rng.uniform(0, 50),
				rng.choice(EXTREMES_F), 0, 0, 1, 0, 0.0, rng.choice(EXTREMES_F),
				rng.randint(0, 0xFFFF), rng.randint(0, 0xFFFF), rng.choice(EXTREMES_F),
				0.0, n)
			pens = b"".join(struct.pack("<f", rng.choice(EXTREMES_F)) for _ in text)
			payload = head + pens + text
		elif opcode == 0x30:
			pw = rng.choice([1, 2, 4, rng.choice(EXTREMES_I)])
			ph = rng.choice([1, 2, 4, rng.choice(EXTREMES_I)])
			payload = struct.pack("<4f3I", 0, 0, rng.choice(EXTREMES_F), rng.choice(EXTREMES_F),
				pw, ph, rng.choice([1, 0, 2])) + bytes(rng.randint(0, 64))
		else:
			payload = bytes(rng.getrandbits(8) for _ in range(rng.randint(0, 16)))
		ops.append(struct.pack("<HHI", opcode, 0, len(payload)) + payload)
	header = b"ED" + struct.pack("<BBHHIH", rng.choice([1, 1, 1, 0, 2]), 16,
		rng.choice([146, 56, 0, 1, 0xFFFF]), rng.choice([56, 146, 0, 1, 0xFFFF]), len(ops),
		rng.choice([0, 1, 2, 0xFFFF])) + b"\0\0"
	return header + b"".join(ops)


def mutate(data, rng):
	data = bytearray(data)
	for _ in range(rng.randint(1, 6)):
		kind = rng.randint(0, 6)
		if kind == 0 and data:
			data[rng.randrange(len(data))] = rng.getrandbits(8)
		elif kind == 1 and data:
			del data[rng.randrange(len(data)):]
		elif kind == 2 and data:
			at = rng.randrange(len(data))
			data[at:at] = data[at:at + rng.randint(1, 32)]
		elif kind == 3 and len(data) >= 4:
			at = rng.randrange(len(data) - 3)
			struct.pack_into("<I", data, at, rng.choice(EXTREMES_I))
		elif kind == 4 and len(data) >= 4:
			at = rng.randrange(len(data) - 3)
			struct.pack_into("<f", data, at, rng.choice(EXTREMES_F))
		elif kind == 5:
			at = rng.randrange(len(data) + 1)
			data[at:at] = bytes(rng.getrandbits(8) for _ in range(rng.randint(1, 8)))
		elif kind == 6 and len(data) >= 24:
			# an op's length (the first op's, at the header's end)
			struct.pack_into("<I", data, 16 + 4, rng.choice(EXTREMES_I))
	return bytes(data)


def seeds_from(paths):
	seeds = []
	for path in paths:
		strip = "regressions" in path
		for root, _dirs, files in os.walk(path):
			for name in sorted(files):
				with open(os.path.join(root, name), "rb") as f:
					data = f.read()
				seeds.append(data[1:] if strip else data)
	return seeds


def check(data, qt):
	"""decode and paint data; DisplayListError is the only exception allowed"""
	try:
		zw.decode(data)
		zw.to_json(data)
	except zw.DisplayListError:
		return
	if qt:
		try:
			zw.render(data, 146, 56)
			zw.render(data, 50, 300, dpr=2.0, palette={0: "#ff0000", 16: "#000000"},
				preserve_aspect=True)
		except zw.DisplayListError:
			pass


def main():
	parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
	parser.add_argument("--seconds", type=float, default=20)
	parser.add_argument("--seed", type=int, default=None)
	parser.add_argument("--replay", action="store_true",
		help="each seed once, unmutated (the regression inputs)")
	parser.add_argument("dirs", nargs="*")
	args = parser.parse_args()
	seed = args.seed if args.seed is not None else random.randrange(1 << 30)
	rng = random.Random(seed)
	qt = None
	try:
		os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
		from PySide6 import QtGui
		qt = QtGui.QGuiApplication.instance() or QtGui.QGuiApplication([])
	except ImportError:
		print("display_py_random: no PySide6: decode only")
	seeds = seeds_from(args.dirs)
	if args.replay:
		for data in seeds:
			try:
				check(data, qt is not None)
			except Exception:
				traceback.print_exc()
				print("display_py_random: FAIL on %r" % data[:64])
				return 1
		print("display_py_random: PASS, %d lists replayed" % len(seeds))
		return 0
	ended = time.monotonic() + args.seconds
	rounds = 0
	while time.monotonic() < ended:
		if seeds and rng.random() < 0.7:
			data = rng.choice(seeds)
		else:
			data = made_list(rng)
		if rng.random() < 0.9:
			data = mutate(data, rng)
		try:
			check(data, qt is not None)
		except Exception:
			name = "display-py-failure-%d-%d.bin" % (seed, rounds)
			with open(name, "wb") as f:
				f.write(data)
			traceback.print_exc()
			print("display_py_random: FAIL after %d rounds (seed %d): %s" % (rounds, seed, name))
			return 1
		rounds += 1
	print("display_py_random: PASS, %d lists in %.0f s (seed %d)" % (rounds, args.seconds, seed))
	return 0


if __name__ == "__main__":
	sys.exit(main())
