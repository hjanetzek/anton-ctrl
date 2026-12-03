#!/usr/bin/env bash
# run.sh - one fuzz harness for a while (docs/fuzzing.md):
#
#   tests/fuzz/run.sh TARGET [SECONDS [JOBS]]     default 600 s, 1 job
#
# build-fuzz/fuzz_TARGET on build-fuzz/corpus/TARGET (tests/fuzz/seeds.sh
# makes it; new inputs are added to it) with its dictionary, JOBS processes
# side by side sharing the corpus, each started again after a crash, a
# timeout or an out-of-memory (written to build-fuzz/artifacts/TARGET/)
# until the time is up; their logs in build-fuzz/logs/TARGET-N.log.
# FUZZ_BUILD: another build directory. (Not libFuzzer's -fork: its parent
# crashes in clang 23 after a child's crash.)
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
BUILD=${FUZZ_BUILD:-$REPO/build-fuzz}
target=${1:?usage: run.sh TARGET [SECONDS [JOBS]]}
seconds=${2:-600}
jobs=${3:-1}
binary=$BUILD/fuzz_$target
[ -x "$binary" ] || { echo "run.sh: no $binary (cmake -DFUZZ=ON, see docs/fuzzing.md)" >&2; exit 2; }
mkdir -p "$BUILD/corpus/$target" "$BUILD/artifacts/$target" "$BUILD/logs"

# per target: the largest input, the time one may take (a Lua call is cut at
# 250 ms by the watchdog; a load waits for its onReady), the memory
case $target in
staging) options="-max_len=65536 -timeout=10 -rss_limit_mb=2048" ;;
load) options="-max_len=65536 -timeout=90 -rss_limit_mb=4096" ;;
midi) options="-max_len=16384 -timeout=90 -rss_limit_mb=4096" ;;
sysexapi) options="-max_len=8192 -timeout=90 -rss_limit_mb=4096" ;;
api) options="-max_len=2048 -timeout=90 -rss_limit_mb=4096" ;;
display) options="-max_len=65536 -timeout=10 -rss_limit_mb=2048" ;;
*) echo "run.sh: no target $target" >&2; exit 2 ;;
esac
dict=
[ -f "$BUILD/dict/$target.dict" ] && dict="-dict=$BUILD/dict/$target.dict"

export ASAN_OPTIONS=${ASAN_OPTIONS:-abort_on_error=1:detect_leaks=1:allocator_may_return_null=1}
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1}
export LSAN_OPTIONS=${LSAN_OPTIONS:-suppressions=$HERE/lsan.supp}
export QT_QPA_PLATFORM=offscreen
end=$(($(date +%s) + seconds))
cd "$BUILD/artifacts/$target"
for job in $(seq "$jobs"); do
	(
		log=$BUILD/logs/$target-$job.log
		: > "$log"
		while :; do
			left=$((end - $(date +%s)))
			[ "$left" -gt 5 ] || break
			"$binary" -max_total_time="$left" -print_final_stats=1 -report_slow_units=30 $options $dict \
				-artifact_prefix="$BUILD/artifacts/$target/" "$BUILD/corpus/$target" \
				>> "$log" 2>&1 || echo "run.sh: exit $? at $(date +%T), started again" >> "$log"
		done
	) &
done
wait
