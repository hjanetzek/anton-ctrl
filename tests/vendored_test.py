#!/usr/bin/env python3
"""vendored_test.py - the headers and libraries vendored from zynthian-ui,
byte for byte as there (docs/mpe-plan.md A8, B1; docs/note-ids-plan.md §4):

- third_party/zynring/zynring.h is zynthian-ui's zynlibs/zynring.h at the
  commit its README names (API 28: a branch commit, "commit **HASH**");
- third_party/zynmpe/ (every file but README.md) is zynthian-ui's
  zynlibs/zynmpe/, file by file, at the commit its README names.

Each at its commit (git show HASH:PATH) when the checkout has it, else
zynthian-ui's working tree. A working tree that differs from the pinned
commit is told (not a failure: a newer copy to vendor, or a branch not
merged yet: the pins of API 28 are zynthian-ui branch n3's, not dev's).

The zynthian-ui checkout: $ZYNTHIAN_UI, else ~/bastel/github/zynthian-ui,
else zynthian-ui beside this repository (the main checkout's). Without one
the test is skipped (exit 77), as on CI.

    tests/vendored_test.py [--zynthian-ui DIR]
"""
import argparse
import os
import re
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
    def pin(readme):
        text = readme.read_text(encoding="utf-8")
        m = re.search(r"commit \*\*([0-9a-f]{7,40})\*\*", text)
        return m.group(1) if m else None

    def show(commit, path):
        if not commit:
            return None
        r = subprocess.run(["git", "-C", str(ui), "show", "%s:%s" % (commit, path)],
                           capture_output=True)
        return r.stdout if r.returncode == 0 else None

    ours = REPO / "third_party" / "zynring" / "zynring.h"
    ring_commit = pin(REPO / "third_party" / "zynring" / "README.md")
    pinned_ring = show(ring_commit, "zynlibs/zynring.h")
    current_ring = (ui / "zynlibs" / "zynring.h").read_bytes()
    print("(zynring.h: %s)" % ("commit %s" % ring_commit if pinned_ring is not None else
                               "the working tree (commit %s not in the checkout)" % ring_commit
                               if ring_commit else "the working tree"))
    check(ours.read_bytes() == (pinned_ring if pinned_ring is not None else current_ring),
          "third_party/zynring/zynring.h is zynthian-ui's zynlibs/zynring.h%s byte for byte"
          % (" at %s" % ring_commit if pinned_ring is not None else ""))
    if pinned_ring is not None and current_ring != ours.read_bytes():
        print("(note: zynthian-ui's working tree has another zynring.h: the pinned commit "
              "not merged there yet, or a newer one to vendor)")
    vendored = sorted(p for p in (REPO / "third_party" / "zynmpe").glob("*")
                      if p.is_file() and p.name != "README.md")
    theirs = ui / "zynlibs" / "zynmpe"
    if not vendored:
        print("(third_party/zynmpe: not filled yet%s)"
              % ("; zynthian-ui has zynlibs/zynmpe" if theirs.is_dir() else ""))
    else:
        readme = (REPO / "third_party" / "zynmpe" / "README.md").read_text(encoding="utf-8")
        pinned = re.search(r"commit \*\*([0-9a-f]{7,40})\*\*", readme)
        commit = pinned.group(1) if pinned else None

        def at_commit(name):
            if not commit:
                return None
            r = subprocess.run(["git", "-C", str(ui), "show", "%s:zynlibs/zynmpe/%s" % (commit, name)],
                               capture_output=True)
            return r.stdout if r.returncode == 0 else None

        have_commit = commit is not None and at_commit(vendored[0].name) is not None
        print("(zynmpe: %s)" % ("commit %s" % commit if have_commit else
                                 "the working tree (commit %s not in the checkout)" % commit
                                 if commit else "the working tree"))
        check(have_commit or theirs.is_dir(), "zynthian-ui has zynlibs/zynmpe")
        moved = []
        for p in vendored:
            other = theirs / p.name
            current = other.read_bytes() if other.is_file() else None
            reference = at_commit(p.name) if have_commit else current
            check(reference is not None and reference == p.read_bytes(),
                  "third_party/zynmpe/%s is zynthian-ui's zynlibs/zynmpe/%s%s"
                  % (p.name, p.name, " at %s" % commit if have_commit else ""))
            if have_commit and current != p.read_bytes():
                moved.append(p.name)
        if moved:
            print("(note: zynthian-ui's working tree has another %s: a newer zynmpe to vendor?)"
                  % ", ".join(moved))
    if failures:
        print("%d failed" % len(failures))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
