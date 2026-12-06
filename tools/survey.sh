#!/usr/bin/env bash
# survey.sh - the host syntax survey (PLAN.md 6, phase 1): every firmware
# source of the host build, compiled with -fsyntax-only with exactly the
# flags of the CMake build (build/compile_commands.json). Kept for pin bumps:
# run it after a `git subtree pull` of upstream's firmware, before fixing
# the build.
#
#   tools/survey.sh [BUILD_DIR]          default build/; writes
#                                        BUILD_DIR/survey/{summary.txt,*.err}
#   SURVEY_ALL=1 tools/survey.sh         also the host/ sources
#   tools/survey.sh --baseline [OUTDIR]  the firmware against its own,
#                                        unchanged bsp/ (the starting point:
#                                        what fails without the host layer;
#                                        SURVEY_FW=DIR for another tree,
#                                        e.g. a worktree of the upstream pin)
#
# Run with bash (zsh does not split unquoted variables).
set -u
REPO=$(cd "$(dirname "$0")/.." && pwd)
FW=${SURVEY_FW:-$REPO/firmware-mk1}
JOBS=$(nproc)

report() {	# OUT TOTAL: summary of the *.err files in OUT
	local out=$1 total=$2 failed
	failed=$(find "$out" -name '*.err' -size +0 | wc -l)
	{
		echo "host syntax survey, $(date -I), firmware-mk1 $(git -C "$FW" describe --always --dirty --tags 2>/dev/null)"
		echo "compiler: $(${CXX:-g++} --version | head -1)"
		echo "files: $total, compile: $((total - failed)), fail: $failed"
		for f in $(find "$out" -name '*.err' -size +0 | sort); do
			echo
			echo "== $(basename "$f" .err | tr '%' '/')"
			grep -m3 'error' "$f"
		done
	} > "$out/summary.txt"
	head -3 "$out/summary.txt"
	[ "$failed" -eq 0 ]
}

if [ "${1:-}" = "--baseline" ]; then
	OUT=${2:-$REPO/build/survey-baseline}
	rm -rf "$OUT"; mkdir -p "$OUT"
	cd "$FW"
	VARS=$(make -s --no-print-directory -f Makefile -f "$REPO/cmake/printvars.mk" \
		APPPATH=apps/controller PRINTVARS="CPP_FILES APPCPP_FILES INC L_INC L_APP_INC" printvars)
	val() { echo "$VARS" | sed -n "s/^$1=//p"; }
	INC="-I. -Isrc -Ibsp -Ibsp/usb $(val INC) $(val L_INC) $(val L_APP_INC)"
	DEFS="-DF_CPU=180000000 -D__MK66FX1M0__ -DARDUINOJSON_ENABLE_STD_STRING \
		-DARDUINOJSON_ENABLE_ARDUINO_STRING=0 -DARDUINO=182 -DTEENSYDUINO -DSD_FORCE_1BIT_BUS=0"
	FILES="$(val CPP_FILES) $(val APPCPP_FILES)"
	export INC DEFS OUT
	printf '%s\n' $FILES | xargs -P "$JOBS" -I{} sh -c \
		'${CXX:-g++} -std=gnu++17 -fsyntax-only -fshort-enums -w $DEFS $INC "{}" \
			2> "$OUT/$(echo {} | tr / %).err"'
	report "$OUT" "$(printf '%s\n' $FILES | wc -l)"
	exit
fi

BUILD=${1:-$REPO/build}
if [ ! -f "$BUILD/compile_commands.json" ]; then
	cmake -S "$REPO" -B "$BUILD" -G Ninja > /dev/null || exit 1
fi
OUT="$BUILD/survey"
rm -rf "$OUT"; mkdir -p "$OUT"
# one line per source: directory, command with -fsyntax-only for -o/-c
python3 -I - "$BUILD/compile_commands.json" "$FW" "${SURVEY_ALL:-0}" > "$OUT/commands" <<'PY'
import json, shlex, sys
db, fw, all_ = json.load(open(sys.argv[1])), sys.argv[2], sys.argv[3] == "1"
for e in db:
    f = e["file"]
    if not all_ and not f.startswith(fw + "/"):
        continue
    args = shlex.split(e["command"])
    out, i = [], 0
    while i < len(args):
        if args[i] == "-o":
            i += 2
            continue
        if args[i] == "-c":
            i += 1
            continue
        out.append(args[i]); i += 1
    rel = f[len(fw) + 1:] if f.startswith(fw + "/") else "host:" + f.rsplit("/host/", 1)[-1]
    print(e["directory"] + "\t" + rel.replace("/", "%") + "\t" + shlex.join(out + ["-fsyntax-only"]))
PY
export OUT
tr '\t' '\001' < "$OUT/commands" | xargs -d '\n' -P "$JOBS" -I{} bash -c \
	'IFS=$'"'"'\001'"'"' read -r dir name cmd <<< "{}"; cd "$dir" && eval "$cmd" 2> "$OUT/$name.err" > /dev/null'
report "$OUT" "$(wc -l < "$OUT/commands")"
