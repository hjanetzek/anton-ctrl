#!/usr/bin/env bash
# realworld.sh - community presets in data/ (not in the repository: they
# are third-party), PLAN.md 6 phase 8, docs/fidelity-findings.md. Skipped
# (exit 77) when the files are absent.
#
# For each: the mk2 preset (.epr) and the Lua extracted from the project
# (.eproj, tools/eproj_extract.py) into slot 1, booted with --model mk1 and
# --model mk2. Checked: the preset loads, the firmware keeps running (the
# control port answers, quit ends it with 0); see the table below for
# what each must do beyond that.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
ELECTRA=${ELECTRA:-$REPO/build/electra}
PORT=${PORT:-5104}
DATA=${DATA:-"$REPO/data"}   # e.g. another checkout's, from a worktree
WORK=${WORK:-"$HERE/build/realworld"}

# NAME|EPR|RUN: the project, its mk2 preset (empty: made from the project with
# tools/eproj_convert.py - Send LFO is a Mini project, its mk2 download is
# empty), and where its sequencer's run
# control is (control set, x y) with the note-on status its defaults play
# (Euclidean: channel 11, Cartesian: SEQ A on channel 3) - empty for none. Euclidean and Cartesian
# (and Send LFO) have to load without a single Lua error (the mk2 shims,
# docs/mk2-lua-gaps.md), and their sequencers have to play on the internal
# clock: those notes on MIDI 1 (din1) after the run control is touched.
# KNOB: a knob, optionally the cable (default port1), and the start of what
# turning it must send (DrivenByMoss: a relative CC on channel 16 - the DAW
# is not there, the controls are; Acid Machine: FILTER CUTOFF, CC 74 on
# device port 2, channel 3).
# Every project that comes with the editor's own mk2 download is also
# converted with tools/eproj_convert.py and must match it (--compare).
# TAP: the tempo control with a "touch" event for tap tempo (page 1, control
# set 3, knob 7): four taps 400 ms apart must set it to about 150 BPM.
table=(
	"Euclidean 1.2|Euclidean 1.2 mk2.epr|leftBottom 761 527 9A|3"
	"CARTESIAN 1.0|CARTESIAN 1.0 mk2.epr|leftBottom 427 527 92|43"
	"Send LFO|||"
	"DrivenByMoss||||1 BF 0A"
	"Acid Machine v0.9.3.1|Acid Machine v0.9.3.1 mk2.epr|||1 port2 B2 4A"
)
rm -rf "$WORK"; mkdir -p "$WORK"
found=0
failed=0
for row in "${table[@]}"; do
	IFS='|' read -r p epr run tap knob <<< "$row"
	[ -f "$DATA/$p.eproj" ] || continue
	if [ -z "$epr" ]; then
		mkdir -p "$WORK"
		epr="$WORK/${p// /-}.epr"
		"$REPO/tools/eproj_convert.py" "$DATA/$p.eproj" -o "$epr" > /dev/null 2>&1 || continue
	else
		epr="$DATA/$epr"
		[ -f "$epr" ] || continue
		if ! "$REPO/tools/eproj_convert.py" "$DATA/$p.eproj" -o "$WORK/${p// /-}-converted.epr" \
			--compare "$epr" > "$WORK/${p// /-}-convert.out" 2>&1; then
			failed=1
			echo "FAIL $p: eproj_convert differs from the editor's download ($WORK/${p// /-}-convert.out)"
		else
			echo "PASS $p: eproj_convert matches the editor's download"
		fi
	fi
	found=1
	name=${p// /-}
	for model in mk1 mk2; do
		card="$WORK/$name-$model"
		"$REPO/tools/eproj_extract.py" "$DATA/$p.eproj" --epr "$epr" --card "$card" \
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
		# the firmware keeps the first 20 characters of a preset's name
		grep -qF "preset loaded: name='${p:0:20}'" "$log" || result="FAIL (not loaded)"
		"$REPO/tools/electra_ctl.py" --port "$PORT" screenshot "$WORK/$name-$model.png" > /dev/null \
			|| result="FAIL (no answer)"
		playing=""
		if [ -n "$run" ] && [ "$result" = PASS ]; then
			read -r set x y note <<< "$run"
			printf 'button %s\nwait 500\ntouch %s %s 150\nwait 2500\nexpect din1 %s\n' \
				"$set" "$x" "$y" "$note" > "$WORK/$name-run.sim"
			if "$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/$name-run.sim" \
				> "$WORK/$name-$model-run.out" 2>&1; then
				playing=", playing"
			else
				result="FAIL (no notes on MIDI 1 after the run control)"
			fi
		fi
		if [ -n "$knob" ] && [ "$result" = PASS ]; then
			read -r pot cable expected <<< "$knob"
			case $cable in
			port1|port2|ctrl|din1|din2|host1|host2) ;;
			*) expected="$cable $expected"; cable=port1 ;;
			esac
			printf 'wait 500\npot %s 3\nwait 300\nexpect %s %s\n' "$pot" "$cable" "$expected" \
				> "$WORK/$name-knob.sim"
			if "$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/$name-knob.sim" \
				> "$WORK/$name-$model-knob.out" 2>&1; then
				playing="$playing, knob sends $expected"
			else
				result="FAIL (knob $pot sent no $expected)"
			fi
		fi
		if [ -n "$tap" ] && [ "$result" = PASS ]; then
			{
				echo "send ctrl F0 00 21 45 09 0A 00 F7"
				echo "wait 500"
				echo "button leftBottom"
				echo "wait 500"
				for _ in 1 2 3 4; do
					echo "potTouch 7 1"; echo "wait 50"; echo "potTouch 7 0"; echo "wait 350"
				done
				echo "wait 300"
				echo "send ctrl F0 00 21 45 08 0D 'local v = controls.get($tap):getValue():getValue() print(\"tap=\" .. tostring(v >= 140 and v <= 160) .. \" \" .. v)' F7"
				echo "expect ctrl F0 00 21 45 7F 00 ~ tap=true"
			} > "$WORK/$name-tap.sim"
			if "$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/$name-tap.sim" \
				> "$WORK/$name-$model-tap.out" 2>&1; then
				playing="$playing, tap tempo"
			else
				result="FAIL (tap tempo: $(grep -o 'tap=[a-z]* [0-9]*' "$WORK/$name-$model-tap.out" | head -1))"
			fi
		fi
		"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
		wait $pid || result="FAIL (exit $?)"
		errors=$(grep -c ' lua .*error\| lua .*attempt to' "$log")
		if [ "$errors" -gt 0 ] && [ "$result" = PASS ]; then
			result="FAIL ($errors Lua errors)"
		fi
		[ "$result" = PASS ] || failed=1
		echo "$result $p --model $model ($errors Lua errors logged$playing; $log)"
	done
done
[ $found -eq 1 ] || { echo "SKIP realworld: no presets in data/"; exit 77; }
exit $failed
