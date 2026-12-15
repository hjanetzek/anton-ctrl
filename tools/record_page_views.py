#!/usr/bin/env python3
"""record_page_views.py - a preset's page views, recorded for zynthian's Grid
tests: every page's anton_page_view, in page order, as the JSON list
zynthian-ui reads (tests/unit/data/anton/*-pages*.json: a list of 01 52
documents, one a page, written on one line).

    tools/record_page_views.py PRESET [-o OUT.json] [--layout auto|mk2|mini]
    tools/record_page_views.py PRESET... -d DIR [--layout ...]
    tools/record_page_views.py PRESET -o OUT.json --check
    tools/record_page_views.py PRESET -o OUT.json --hold-step N [--check]

PRESET: an editor project (.eproj) or a preset (.epr, its .lua beside it).
Without -o or -d the recording goes to stdout. With -d each preset's file is
DIR/<preset's file name, lower case, "_" and " " as "-">-pages-native.json.
--layout: which layout of an editor project is loaded (anton_source_layout;
"auto": the mk2 one when it has controls, else the Mini's). --check: compare
with the file instead of writing it; exit 1 and name the differences when
they are not the same (tests/grid_fixtures_test.py).

The library (zynlibs/anton/anton.py; --lib, else $ANTON_LIB, else build/libanton.so)
runs the presets in one runtime without JACK (ANTON_TRANSPORT_INTERNAL), each
in a slot of its own, nothing turned or touched. The page list of anton_pages
is each view's "pages" (checked the same, and its "device" the view's
grid's); a page anton_pages lists is recorded even when hidden.

Deterministic: right after the load the views are read again and again until
two rounds STABLE_GAP apart are the same (a script's onReady and first timer
ticks settle), else the recording fails naming what moves. A preset whose
values move by themselves (a modulation driving a control) cannot be
recorded; one that only feeds lanes can (lanes are not in page views). The
errors the library logs while loading (Lua errors) are printed; --strict
fails on them.

--hold-step N (Step Seq, presets/README.md): after the load, step N's pad
(the momentary pad named N) held past the script's hold time
(anton_set_value 1, HOLD_SECONDS, 0), so the detail page shows with step N
selected; recorded instead of every page: [the current page's view (its
"overlay" the detail), the detail page's own view], once they hold still.
"""
import argparse
import json
import os
import re
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton as z  # noqa: E402

STABLE_GAP = 0.3    # seconds between two rounds of reading
STABLE_TRIES = 20   # rounds before giving up on a preset whose views move
LOAD_TIMEOUT_MS = 120000
VIEW_TIMEOUT_MS = 10000
HOLD_SECONDS = 0.8  # a pad held past Step Seq's HOLD_MS (500 ms)


def out_name(preset):
    return re.sub(r"[_ ]+", "-", Path(preset).stem.lower()) + "-pages-native.json"


def read_views(an, slot):
    """Every page's view of the source in slot, and anton_pages"""
    pages = an.pages(slot, timeout_ms=VIEW_TIMEOUT_MS)
    views = [an.page_view(slot, p["id"], timeout_ms=VIEW_TIMEOUT_MS) for p in pages["pages"]]
    return views, pages


def differences(a, b, path="", out=None, limit=20):
    """Where two JSON values differ: ["path: a != b", ...] (at most limit)"""
    out = [] if out is None else out
    if len(out) >= limit:
        return out
    if isinstance(a, dict) and isinstance(b, dict):
        for k in sorted(set(a) | set(b), key=str):
            if k not in a or k not in b:
                out.append("%s/%s: %s" % (path, k, "only in the second" if k not in a
                                          else "only in the first"))
            else:
                differences(a[k], b[k], "%s/%s" % (path, k), out, limit)
    elif isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            out.append("%s: %d entries != %d" % (path or "/", len(a), len(b)))
        for i, (x, y) in enumerate(zip(a, b)):
            differences(x, y, "%s[%d]" % (path, i), out, limit)
    elif a != b or type(a) is not type(b):
        out.append("%s: %r != %r" % (path or "/", a, b))
    return out[:limit]


def check_pages(views, pages, preset):
    # a detail page (API next, S1b-1) is listed with "detail": true
    listed = [{k: p.get(k) for k in ("id", "name", "hidden", "detail") if k != "detail" or k in p}
              for p in pages["pages"]]
    for view in views:
        if view.get("pages") != listed:
            raise SystemExit("%s: page %s's view lists other pages than anton_pages: %s"
                             % (preset, view.get("page"), differences(view.get("pages"), listed)))
        device = (view.get("grid") or {}).get("device")
        if device != pages.get("device"):
            raise SystemExit("%s: page %s's grid is a %s one, anton_pages says %s"
                             % (preset, view.get("page"), device, pages.get("device")))


def step_pad(an, slot, step):
    """the momentary pad named step (Step Seq's Steps pages), any page"""
    for page in an.pages(slot, timeout_ms=VIEW_TIMEOUT_MS)["pages"]:
        for c in an.page_view(slot, page["id"], timeout_ms=VIEW_TIMEOUT_MS)["controls"]:
            if c["type"] == "pad" and c["mode"] == "momentary" and c["name"] == str(step):
                return c["id"]
    return None


def detail_views(an, slot):
    """the current page's view and the detail page's shown over it"""
    current = an.page_view(slot, 0, timeout_ms=VIEW_TIMEOUT_MS)
    overlay = current.get("overlay")
    if not overlay:
        return [current]
    return [current, an.page_view(slot, overlay["page"], timeout_ms=VIEW_TIMEOUT_MS)]


def record_held(an, slot, preset, layout, step):
    """[the current page's view, the detail page's] with step's pad held past the hold time
    (the detail shown), once they hold still, and the errors logged"""
    record(an, slot, preset, layout, keep=True)
    pad = step_pad(an, slot, step)
    if pad is None:
        raise SystemExit("%s (%s): no momentary pad named %s" % (preset, layout, step))
    an.set_value(slot, pad, 1, timeout_ms=VIEW_TIMEOUT_MS)
    time.sleep(HOLD_SECONDS)
    an.set_value(slot, pad, 0, timeout_ms=VIEW_TIMEOUT_MS)
    last = detail_views(an, slot)
    for _ in range(STABLE_TRIES):
        time.sleep(STABLE_GAP)
        views = detail_views(an, slot)
        if views == last:
            if len(views) != 2:
                raise SystemExit("%s (%s): step %s held: no detail shown" % (preset, layout, step))
            errors = [line[2] for line in an.read_log()[0] if line[0] == z.ANTON_LOG_ERROR]
            an.source_unload(slot, timeout_ms=LOAD_TIMEOUT_MS)
            return views, errors
        moved = differences(last, views)
        last = views
    raise SystemExit("%s: its page views keep changing (%s)" % (preset, "; ".join(moved)))


def record(an, slot, preset, layout, keep=False):
    """The page views of preset loaded into slot, once they hold still, and the errors the
    library logged meanwhile (Lua errors among them). keep: the source stays loaded"""
    an.read_log()
    an.source_layout(slot, layout)
    an.source_load(slot, str(preset), timeout_ms=LOAD_TIMEOUT_MS)
    last, _ = read_views(an, slot)
    for _ in range(STABLE_TRIES):
        time.sleep(STABLE_GAP)
        views, pages = read_views(an, slot)
        if views == last:
            check_pages(views, pages, preset)
            errors = [line[2] for line in an.read_log()[0] if line[0] == z.ANTON_LOG_ERROR]
            if not keep:
                an.source_unload(slot, timeout_ms=LOAD_TIMEOUT_MS)
            return views, errors
        moved = differences(last, views)
        last = views
    raise SystemExit("%s: its page views keep changing (%s)" % (preset, "; ".join(moved)))


def dump(views):
    """As zynthian's euclidean-pages-native.json: one line, json.dumps' defaults, no newline at
    the end"""
    return json.dumps(views)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("presets", nargs="+", type=Path)
    where = parser.add_mutually_exclusive_group()
    where.add_argument("-o", "--output", type=Path, help="the recording (one preset)")
    where.add_argument("-d", "--directory", type=Path, help="DIR/NAME-pages-native.json each")
    parser.add_argument("--layout", default="auto", choices=("auto", "mk2", "mini"))
    parser.add_argument("--check", action="store_true",
                        help="compare with the file(s) instead of writing")
    parser.add_argument("--strict", action="store_true",
                        help="fail when a preset logs an error (a Lua error) while loading")
    parser.add_argument("--hold-step", type=int, metavar="N",
                        help="Step Seq: step N's pad held, the detail shown; record the current "
                             "page's view and the detail page's")
    parser.add_argument("--lib", help="the library (default: $ANTON_LIB, else build/libanton.so)")
    args = parser.parse_args(argv)
    if args.output and len(args.presets) > 1:
        parser.error("-o takes one preset; -d DIR for several")
    if args.check and not (args.output or args.directory):
        parser.error("--check needs -o or -d")
    for preset in args.presets:
        if not preset.exists():
            parser.error("no such preset: %s" % preset)

    lib = args.lib or os.environ.get("ANTON_LIB") or REPO / "build" / "libanton.so"
    an = z.anton(str(lib))
    failed = []
    with tempfile.TemporaryDirectory(prefix="record-page-views-") as work:
        an.create(str(Path(work) / "instance"), transport=z.ANTON_TRANSPORT_INTERNAL,
                  timeout_ms=LOAD_TIMEOUT_MS)
        try:
            for slot, preset in enumerate(args.presets):
                if args.hold_step:
                    views, errors = record_held(an, slot, preset, args.layout, args.hold_step)
                else:
                    views, errors = record(an, slot, preset, args.layout)
                for line in errors:
                    print("%s: error: %s" % (preset, line), file=sys.stderr)
                if errors and args.strict:
                    failed.append("%s: %d errors logged while loading" % (preset, len(errors)))
                text = dump(views)
                target = args.output or (args.directory / out_name(preset)
                                         if args.directory else None)
                if target is None:
                    sys.stdout.write(text)
                elif args.check:
                    old = target.read_text(encoding="utf-8") if target.exists() else None
                    if old != text:
                        why = (differences(json.loads(old), json.loads(text)) if old
                               else ["no such file"])
                        failed.append("%s: not the recording of %s:\n    %s"
                                      % (target, preset, "\n    ".join(why)))
                else:
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_text(text, encoding="utf-8")
                    print("%s: %d pages" % (target, len(json.loads(text))), file=sys.stderr)
        finally:
            an.destroy()
    for line in failed:
        print(line, file=sys.stderr)
    if failed:
        print("re-record: tools/record_page_views.py (tests/fixtures/grid/README.md)",
              file=sys.stderr)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
