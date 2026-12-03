#!/usr/bin/env bash
# fuzz_replay.sh - the fuzz harnesses' regression inputs (tests/fuzz/regressions/TARGET/,
# one file per bug found, docs/fuzzing.md) run once each through the same
# harnesses linked into build/fuzz_replay (no libFuzzer; any compiler), and the
# display lists among them through the Python decoder and replayer too. In the
# ASan + UBSan build by default: a regression comes back as a sanitizer report,
# an abort (a hang outside Lua, a dead runtime) or a non-zero exit. With
# build-fuzz there (FUZZ_BUILD), also through its libFuzzer harnesses.
#
#   tests/fuzz_replay.sh                 build-asan/fuzz_replay, else build/fuzz_replay
#   FUZZ_REPLAY=build/fuzz_replay tests/fuzz_replay.sh
#   tests/fuzz_replay.sh TARGET ...      only these targets
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
REPLAY=${FUZZ_REPLAY:-}
if [ -z "$REPLAY" ]; then
	for candidate in "$REPO/build-asan/fuzz_replay" "$REPO/build/fuzz_replay"; do
		[ -x "$candidate" ] && { REPLAY=$candidate; break; }
	done
fi
[ -n "$REPLAY" ] && [ -x "$REPLAY" ] || { echo "fuzz_replay.sh: no fuzz_replay (build it: cmake --build build)" >&2; exit 2; }
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:abort_on_error=1}
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1}
export QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-offscreen}
# a sanitizer build of the C++ replayer pulls Qt in: ASan first in line
if ldd "$REPLAY" 2> /dev/null | grep -q libasan; then
	export LD_PRELOAD=$(gcc -print-file-name=libasan.so)${LD_PRELOAD:+:$LD_PRELOAD}
fi
[ $# -gt 0 ] || set -- $(ls "$HERE/fuzz/regressions")
known=$("$REPLAY" --list)
failed=0
for target in "$@"; do
	dir=$HERE/fuzz/regressions/$target
	[ -d "$dir" ] || continue
	if ! grep -qx "$target" <<< "$known"; then
		echo "SKIP $target (not in this build of fuzz_replay)"
		continue
	fi
	log=$(mktemp)
	started=$(date +%s.%N)
	if "$REPLAY" "$target" "$dir" > "$log" 2>&1; then
		LC_NUMERIC=C printf "PASS %-9s %3d inputs (%.1f s)\n" "$target" "$(ls "$dir" | wc -l)" \
			"$(echo "$(date +%s.%N) - $started" | bc)"
	else
		echo "FAIL $target"
		tail -40 "$log"
		failed=1
	fi
	rm -f "$log"
done
# and through the libFuzzer build's harnesses when there is one (clang's UBSan
# checks what gcc's does not, float-to-integer overflow among them)
FUZZ_BUILD=${FUZZ_BUILD:-$REPO/build-fuzz}
for target in "$@"; do
	dir=$HERE/fuzz/regressions/$target
	binary=$FUZZ_BUILD/fuzz_$target
	[ -d "$dir" ] && [ -x "$binary" ] || continue
	log=$(mktemp)
	if env -u LD_PRELOAD UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
		ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 "$binary" "$dir"/* > "$log" 2>&1; then
		echo "PASS $target (build-fuzz)"
	else
		echo "FAIL $target (build-fuzz)"
		grep -v '^log' "$log" | tail -40
		failed=1
	fi
	rm -f "$log"
done
# the Python decoder and replayer on the display lists
if [ -d "$HERE/fuzz/regressions/display" ] && [[ " $* " == *" display "* ]]; then
	if env -u LD_PRELOAD python3 "$HERE/fuzz/display_py_random.py" --replay "$HERE/fuzz/regressions/display"; then
		:
	else
		failed=1
	fi
fi
[ $failed -eq 0 ] && echo "fuzz_replay.sh: PASS" || echo "fuzz_replay.sh: FAIL"
exit $failed
