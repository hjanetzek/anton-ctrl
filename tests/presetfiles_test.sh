#!/bin/sh
# presetfiles_test.sh - tests/presetfiles_test.py (the core's preset and
# state files against the Python tools'), skipped (exit 77) where there is
# no python3 to compare with.
HERE=$(cd "${0%/*}" && pwd)
if ! command -v python3 > /dev/null 2>&1; then
	echo "SKIP: no python3 (the reference implementation)"
	exit 77
fi
exec python3 "$HERE/presetfiles_test.py" "$@"
