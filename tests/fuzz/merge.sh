#!/usr/bin/env bash
# merge.sh - a target's corpus minimized (libFuzzer's -merge=1: the smallest
# set of inputs with the same coverage), in place (docs/fuzzing.md):
#
#   tests/fuzz/merge.sh TARGET ...
#
# The parallel jobs of tests/fuzz/run.sh each add what they find; run this
# between runs. FUZZ_BUILD: another build directory.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
BUILD=${FUZZ_BUILD:-$REPO/build-fuzz}
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:allocator_may_return_null=1}
export QT_QPA_PLATFORM=offscreen
for target in "$@"; do
	corpus=$BUILD/corpus/$target
	merged=$BUILD/corpus/$target.merged
	rm -rf "$merged"
	mkdir -p "$merged"
	before=$(ls "$corpus" | wc -l)
	"$BUILD/fuzz_$target" -merge=1 -timeout=120 -rss_limit_mb=4096 -max_len=65536 \
		"$merged" "$corpus" > "$BUILD/logs/merge-$target.log" 2>&1
	rm -rf "$corpus"
	mv "$merged" "$corpus"
	echo "$target: $before -> $(ls "$corpus" | wc -l) inputs"
done
