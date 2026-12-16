#!/usr/bin/env python3
"""record_widget_frames.py - Lua widget frames of a preset, recorded for the LV2 widget's tests and
demo (tests/fixtures/shm-widget/NAME-CONTROL-N.ed: anton_widget_frame's display lists, format 1).

    tools/record_widget_frames.py PRESET NAME [--layout auto|mk2|mini] [--frames 3] [--gap 0.4]

PRESET: an editor project (presets/...). NAME: the recording's name as the page view recordings
name it (step-seq-mk2, euclid-drums-mini, ...). Every Lua widget of every page is watched; after
the first frame, --frames frames --gap seconds apart (the internal transport runs, so animated
widgets move). The library: --lib, else $ANTON_LIB, else build/libanton.so.
"""
import argparse
import os
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton as z  # noqa: E402

OUT = REPO / "tests" / "fixtures" / "shm-widget"


def main(argv=None):
	ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
	ap.add_argument("preset", type=Path)
	ap.add_argument("name")
	ap.add_argument("--layout", default="auto", choices=("auto", "mk2", "mini"))
	ap.add_argument("--frames", type=int, default=3)
	ap.add_argument("--gap", type=float, default=0.4)
	ap.add_argument("--lib")
	a = ap.parse_args(argv)
	an = z.anton(a.lib or os.environ.get("ANTON_LIB") or str(REPO / "build" / "libanton.so"))
	OUT.mkdir(parents=True, exist_ok=True)
	with tempfile.TemporaryDirectory() as d:
		an.create(d + "/instance", transport=z.ANTON_TRANSPORT_INTERNAL, timeout_ms=120000)
		try:
			an.source_layout(0, a.layout)
			an.source_load(0, str(a.preset), timeout_ms=120000)
			widgets = []
			for p in an.pages(0)["pages"]:
				for c in an.page_view(0, p["id"])["controls"]:
					if c.get("custom") and c.get("hasPaint") and c["id"] not in widgets:
						widgets.append(c["id"])
			for c in widgets:
				an.widget_watch(0, c, True)
			time.sleep(1.0)
			for n in range(a.frames):
				for c in widgets:
					data, gen = an.widget_frame(0, c)
					if data:
						path = OUT / f"{a.name}-{c}-{n}.ed"
						path.write_bytes(data)
						print(f"{path.relative_to(REPO)}: {len(data)} bytes, gen {gen}", file=sys.stderr)
				time.sleep(a.gap)
		finally:
			an.destroy()
	return 0


if __name__ == "__main__":
	sys.exit(main())
