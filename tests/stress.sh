#!/usr/bin/env bash
# stress.sh - a test suite run again and again, for the timing-sensitive
# checks that fail now and then (README "Long runs"): every run to the end,
# however the others went, then a pass count and each check that failed
# with how often. Made for the CI's long runs (.github/workflows/long.yml),
# not for a local default; by hand it is the same:
#
#   tests/stress.sh [-n RUNS] [-o DIR] [-t SECONDS] NAME -- COMMAND ...
#   tests/stress.sh -n 20 pattern -- tests/pattern_test.py --jack
#
# A run passes on exit 0 (or 77, all skipped). A failed check is a line
# starting "FAIL " (the Python tests' check(), tests/run.sh's sims) or a
# sanitizer's "SUMMARY: ...Sanitizer" line, counted
# with its numbers as '#' (a measured gap differs from run to run); a run
# that fails without one counts as "exit STATUS". Each run's output in
# DIR/NAME-I.log (default tests/build/stress), the summary in DIR/NAME.md
# (Markdown, for the job summary) and on stdout. -t: a run's time limit
# (default 1800 s; over it, "timeout"). Exit 1 when a run failed.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
runs=10
out=$HERE/build/stress
limit=1800
while getopts n:o:t: option; do
	case $option in
	n) runs=$OPTARG ;;
	o) out=$OPTARG ;;
	t) limit=$OPTARG ;;
	*) exit 2 ;;
	esac
done
shift $((OPTIND - 1))
name=${1:?usage: stress.sh [-n RUNS] [-o DIR] [-t SECONDS] NAME -- COMMAND ...}
shift
[ "${1:-}" = -- ] && shift
[ $# -gt 0 ] || { echo "stress.sh: no command" >&2; exit 2; }
mkdir -p "$out"
fails=$out/$name.fails
: > "$fails"
passed=0
started=$(date +%s)
for i in $(seq "$runs"); do
	log=$out/$name-$i.log
	t0=$(date +%s)
	timeout -k 30 "$limit" "$@" > "$log" 2>&1
	status=$?
	took=$(($(date +%s) - t0))
	if [ $status -eq 0 ] || [ $status -eq 77 ]; then
		passed=$((passed + 1))
		echo "run $i/$runs: pass (${took} s)"
		continue
	fi
	# the failed checks, and a sanitizer's reports (TSan's "SUMMARY: ThreadSanitizer:
	# data race FILE:LINE in FUNCTION")
	lines=$(grep -a -E '^FAIL |^SUMMARY: [A-Za-z]+Sanitizer' "$log" | sed 's/[[:space:]]*$//' | sort -u)
	if [ $status -eq 124 ] || [ $status -eq 137 ]; then
		lines=$(printf '%s\ntimeout after %s s' "$lines" "$limit" | sed '/^$/d')
	elif [ -z "$lines" ]; then
		lines="exit $status"
	fi
	echo "run $i/$runs: FAIL (exit $status, ${took} s, $log)"
	sed 's/^/    /' <<< "$lines"
	while IFS= read -r line; do
		case $line in
		exit* | timeout*) key=$line ;;
		*) key=$(sed -E 's/[0-9]+(\.[0-9]+)?/#/g' <<< "$line") ;;
		esac
		printf '%s\t%s\t%s\n' "$key" "$i" "$line" >> "$fails"
	done <<< "$lines"
done

summary=$out/$name.md
{
	if [ $passed -eq "$runs" ]; then
		echo "**$name**: $passed of $runs runs passed ($(($(date +%s) - started)) s)"
	else
		echo "**$name**: $passed of $runs runs passed ($(($(date +%s) - started)) s); failed checks:"
		echo
		echo "| check | failed | runs | first seen as |"
		echo "| --- | --: | --- | --- |"
		# a check counted once per run (with its numbers folded, two slots' lines can be one)
		cut -f1,2 "$fails" | sort -u | cut -f1 | sort | uniq -c | sort -rn | while read -r count key; do
			which=$(awk -F'\t' -v k="$key" '$1 == k { print $2 }' "$fails" | sort -nu | paste -sd, -)
			first=$(awk -F'\t' -v k="$key" '$1 == k { print $3; exit }' "$fails")
			printf '| `%s` | %s of %s | %s | `%s` |\n' "${key//|/\\|}" "$count" "$runs" "$which" "${first//|/\\|}"
		done
	fi
	echo
} > "$summary"
echo
cat "$summary"
[ $passed -eq "$runs" ]
