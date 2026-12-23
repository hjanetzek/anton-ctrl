#!/usr/bin/env python3
"""vendored_test.py - the headers and libraries vendored from zynthian-ui,
byte for byte as there (docs/mpe-plan.md A8, B1; docs/note-ids-plan.md §4):

- third_party/zynring/zynring.h is zynthian-ui's zynlibs/zynring.h;
- third_party/zynmpe/ (once filled: every file but README.md) is
  zynthian-ui's zynlibs/zynmpe/, file by file.

The zynthian-ui checkout: $ZYNTHIAN_UI, else ~/bastel/github/zynthian-ui,
else zynthian-ui beside this repository (the main checkout's). Without one
the test is skipped (exit 77), as on CI.

    tests/vendored_test.py [--zynthian-ui DIR]
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
failures = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def checkouts():
    if os.environ.get("ZYNTHIAN_UI"):
        yield Path(os.environ["ZYNTHIAN_UI"])
    yield Path.home() / "bastel" / "github" / "zynthian-ui"
    yield REPO.parent / "zynthian-ui"
    # a worktree's main checkout (git's common directory) and its parent
    try:
        common = subprocess.run(["git", "-C", str(REPO), "rev-parse", "--git-common-dir"],
                                capture_output=True, text=True, check=True).stdout.strip()
        main = (REPO / common).resolve().parent
        yield main.parent / "zynthian-ui"
    except (OSError, subprocess.CalledProcessError):
        pass


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--zynthian-ui", type=Path)
    args = parser.parse_args()
    candidates = [args.zynthian_ui] if args.zynthian_ui else list(checkouts())
    ui = next((c for c in candidates if c and (c / "zynlibs" / "zynring.h").is_file()), None)
    if ui is None:
        print("SKIP no zynthian-ui checkout with zynlibs/zynring.h (looked in %s)"
              % ", ".join(str(c) for c in candidates if c))
        return 77
    print("(zynthian-ui: %s)" % ui)
    ours = REPO / "third_party" / "zynring" / "zynring.h"
    check(ours.read_bytes() == (ui / "zynlibs" / "zynring.h").read_bytes(),
          "third_party/zynring/zynring.h is zynthian-ui's zynlibs/zynring.h byte for byte")
    vendored = sorted(p for p in (REPO / "third_party" / "zynmpe").glob("*")
                      if p.is_file() and p.name != "README.md")
    theirs = ui / "zynlibs" / "zynmpe"
    if not vendored:
        print("(third_party/zynmpe: not filled yet%s)"
              % ("; zynthian-ui has zynlibs/zynmpe" if theirs.is_dir() else ""))
    else:
        check(theirs.is_dir(), "zynthian-ui has zynlibs/zynmpe")
        for p in vendored:
            other = theirs / p.name
            check(other.is_file() and other.read_bytes() == p.read_bytes(),
                  "third_party/zynmpe/%s is zynthian-ui's zynlibs/zynmpe/%s" % (p.name, p.name))
    if failures:
        print("%d failed" % len(failures))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
