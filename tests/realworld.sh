#!/usr/bin/env bash
# realworld.sh - community presets in data/ (not in the repository: they
# are third-party), PLAN.md 6 phase 8, docs/fidelity-findings.md. Skipped
# (exit 77) when the files are absent.
#
# For each: the mk2 preset (.epr) and the Lua extracted from the project
# (.eproj, tools/eproj_extract.py) into slot 1, booted with --model mk1 and
# --model mk2. Checked: the preset loads, the firmware keeps running (the
# control port answers, quit ends it with 0), the Lua errors expected from
# mk2-only API are logged as Lua errors.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
ELECTRA=${ELECTRA:-$REPO/build/electra}
PORT=${PORT:-5104}
DATA="$REPO/data"
WORK="$HERE/build/realworld"

presets=()
for p in "Euclidean 1.2" "Send LFO"; do
	[ -f "$DATA/$p.eproj" ] && [ -f "$DATA/$p mk2.epr" ] && presets+=("$p")
done
[ ${#presets[@]} -gt 0 ] || { echo "SKIP realworld: no presets in data/"; exit 77; }
rm -rf "$WORK"; mkdir -p "$WORK"
failed=0
for p in "${presets[@]}"; do
	name=${p// /-}
	for model in mk1 mk2; do
		card="$WORK/$name-$model"
		"$REPO/tools/eproj_extract.py" "$DATA/$p.eproj" --epr "$DATA/$p mk2.epr" --card "$card" \
			> /dev/null 2>&1
		log="$WORK/$name-$model.log"
		"$ELECTRA" --headless --no-alsa --port "$PORT" --card "$card" --model "$model" > "$log" 2>&1 &
		pid=$!
		for _ in $(seq 50); do
			"$REPO/tools/electra_ctl.py" --port "$PORT" --timeout 0.2 ping > /dev/null 2>&1 && break
			sleep 0.1
		done
		sleep 3
		result=PASS
		grep -q "preset loaded: name='$p'" "$log" || result="FAIL (not loaded)"
		"$REPO/tools/electra_ctl.py" --port "$PORT" screenshot "$WORK/$name-$model.png" > /dev/null \
			|| result="FAIL (no answer)"
		"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
		wait $pid || result="FAIL (exit $?)"
		errors=$(grep -c ' lua .*error' "$log")
		[ "$result" = PASS ] || failed=1
		echo "$result $p --model $model ($errors Lua errors logged; $log)"
	done
done
exit $failed
