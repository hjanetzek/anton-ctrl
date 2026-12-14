#!/usr/bin/env bash
# seeds.sh - the fuzz harnesses' seed corpora and dictionaries (docs/fuzzing.md):
#
#   tests/fuzz/seeds.sh [BUILD]        default BUILD: build-fuzz
#
# into BUILD/corpus/TARGET/ (staging, load, midi, sysexapi, api, display) and
# BUILD/dict/TARGET.dict, from:
#   - the presets in data/ (.epr, .eproj; a link to the presets, when there),
#     the shipped ones in presets/ (.eproj) and the test fixtures (.epr with
#     their .lua);
#   - the states anton_state_get writes for the presets fuzz_api loads, and the
#     display lists their widgets record (fuzz_api with FUZZ_SEED_DIR);
#   - MIDI and Electra SysEx made here (notes, controllers, running status,
#     a SysEx split across events, the fixture's patch response; the SysEx
#     API's requests, a Lua command, a small preset upload);
#   - the regression inputs (tests/fuzz/regressions/TARGET).
# Existing corpus files are kept (a corpus grows across runs).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
BUILD=${1:-$REPO/build-fuzz}
CORPUS=$BUILD/corpus
mkdir -p "$BUILD/dict"
for t in staging load midi sysexapi api display; do
	mkdir -p "$CORPUS/$t"
done

# the dictionaries
cp "$HERE/dict/json.dict" "$BUILD/dict/staging.dict"
cat "$HERE/dict/json.dict" "$HERE/dict/lua.dict" > "$BUILD/dict/load.dict"
cp "$HERE/dict/sysex.dict" "$BUILD/dict/midi.dict"
cp "$HERE/dict/sysex.dict" "$BUILD/dict/sysexapi.dict"

# presets and projects: KIND byte, the file, for an .epr "\n--LUA--\n" and its script
python3 - "$REPO" "$CORPUS" <<'EOF'
import glob, hashlib, os, sys
repo, corpus = sys.argv[1], sys.argv[2]

def put(target, data):
    name = hashlib.sha1(data).hexdigest()
    with open(os.path.join(corpus, target, name), "wb") as f:
        f.write(data)

presets = sorted(glob.glob(os.path.join(repo, "data", "*.epr"))
                 + glob.glob(os.path.join(repo, "tests", "fixtures", "*", "*.epr"))
                 + glob.glob(os.path.join(repo, "tests", "fuzz", "presets", "*.epr")))
projects = sorted(glob.glob(os.path.join(repo, "data", "*.eproj"))
                  + glob.glob(os.path.join(repo, "presets", "*", "*.eproj"))
                  + glob.glob(os.path.join(repo, "tests", "fixtures", "*", "*.eproj")))
for path in presets:
    data = open(path, "rb").read()
    lua = path[:-4] + ".lua"
    if os.path.exists(lua):
        data += b"\n--LUA--\n" + open(lua, "rb").read()
    put("staging", b"\x00" + data)
    put("load", b"\x00" + data)
    put("load", b"\x0c" + data)  # on screen, widgets painted
for path in projects:
    data = open(path, "rb").read()
    put("staging", b"\x01" + data)
    put("staging", b"\x06" + data)  # --layout mk2
    put("staging", b"\x0b" + data)  # --layout mini
    put("load", b"\x01" + data)
    put("load", b"\x0d" + data)
EOF

# states and display lists from the presets fuzz_api loads
if [ -x "$BUILD/fuzz_api" ]; then
	seeds=$(mktemp -d)
	FUZZ_SEED_DIR=$seeds "$BUILD/fuzz_api" -runs=0 > /dev/null 2>&1 || true
	cp "$seeds"/load/* "$CORPUS/load/" 2> /dev/null || true
	cp "$seeds"/staging/* "$CORPUS/staging/" 2> /dev/null || true
	for f in "$seeds"/display/*; do
		[ -f "$f" ] || continue
		for choice in 0 4 9; do
			{ printf "\\x0$choice"; cat "$f"; } > "$CORPUS/display/$(basename "$f")-$choice"
		done
	done
	rm -rf "$seeds"
fi

# MIDI (fuzz_midi's format: a header byte per event, port | tag << 2 | length class << 4)
python3 - "$CORPUS" <<'EOF'
import hashlib, os, sys
corpus = sys.argv[1]

def event(data, port=0, tag=0):
    """an event of len(data) bytes (classes 0-11 exact, else 12-15 with two length bytes)"""
    n = len(data)
    if n <= 12:
        return bytes([port | tag << 2 | (n - 1) << 4]) + data
    for cls, limit in ((12, 64), (13, 512), (14, 4096), (15, 70000)):
        if n <= limit:
            return bytes([port | tag << 2 | cls << 4, (n - 1) >> 8, (n - 1) & 0xff]) + data
    raise ValueError(n)

def put(target, data):
    with open(os.path.join(corpus, target, hashlib.sha1(data).hexdigest()), "wb") as f:
        f.write(data)

notes = event(b"\x90\x3c\x64") + event(b"\x90\x40\x64") + event(b"\x90\x43\x64") \
    + event(b"\x80\x3c\x00") + event(b"\x90\x40\x00", tag=1) + event(b"\x80\x43\x40", tag=2)
put("midi", notes)
put("midi", event(b"\xb0\x01\x40\x02\x41\x07\x7f", port=3))          # running status
put("midi", event(b"\xb0\x63\x02\xb0\x62\x2c\xb0\x06\x10\xb0\x26\x01"))  # NRPN 300
put("midi", event(b"\xc0\x05") + event(b"\xd0\x40") + event(b"\xe0\x00\x40")
    + event(b"\xa0\x40\x22") + event(b"\xf2\x10\x00") + event(b"\xf3\x02"))
put("midi", event(b"\xfa") + event(b"\xf8") + event(b"\xf8") + event(b"\xfc") + event(b"\xfb")
    + event(b"\xfe") + event(b"\xff") + event(b"\xf6"))
put("midi", event(b"\xf0\x43\x00\x7f\x10\x20\x02\x2c\xf7"))           # the patch response
put("midi", event(b"\xf0\x43\x00\x7f\x10") + event(b"\x20\x02\xf8\x2c") + event(b"\xf7"))
put("midi", event(b"\xf0\x7e\x7f\x06\x01\xf7", tag=1) + event(b"\xf0\x01\x02\x03", tag=1)
    + event(b"\x90\x3c\x40", tag=1))                                     # an unterminated one
put("midi", event(b"\xf0" + bytes(range(0x7f)) * 2 + b"\xf7", port=1))
put("midi", event(b"\xf0\x00\x21\x45\x02\x7f\xf7"))                       # the Electra One's: dropped

# the SysEx API (fuzz_sysexapi's format: a byte, bit 7 Port 2, bits 0-6 the length;
# then the bytes after F0 00 21 45)
def api(data, port=0):
    if len(data) < 0x7f:
        return bytes([port << 7 | len(data)]) + data
    return bytes([port << 7 | 0x7f, len(data) >> 8, len(data) & 0xff]) + data

put("sysexapi", api(b"\x02\x7f") + api(b"\x02\x7c") + api(b"\x02\x7e"))
put("sysexapi", api(b"\x02\x01") + api(b"\x02\x0c") + api(b"\x02\x01\x00\x01"))
put("sysexapi", api(b"\x08\x0dprint(\"fuzz\")") + api(b"\x08\x0dcontrols.get(1):setName(\"X\")"))
preset = b'{"version":2,"name":"UP","pages":[{"id":1,"name":"P"}],"devices":[{"id":1,"port":1,"channel":1}],"controls":[{"id":1,"type":"fader","pageId":1,"controlSetId":1,"bounds":[0,0,146,56],"values":[{"id":"value","min":0,"max":127,"message":{"deviceId":1,"type":"cc7","parameterNumber":1}}],"inputs":[{"potId":1,"valueId":"value"}]}]}'
put("sysexapi", api(b"\x01\x01" + preset) + api(b"\x02\x01"))
put("sysexapi", api(b"\x01\x0c" + b"function preset.onReady() print(1) end"))
put("sysexapi", api(b"\x14\x55" + b'{"controlId":1,"valueId":"value","value":64}')
    + api(b"\x02\x52" + b"\x00") + api(b"\x14\x53\x00\x01\x10") + api(b"\x14\x54\x00\x01"))
put("sysexapi", api(b"\x14\x07\x01\x00\x00\x05") + api(b"\x14\x0e" + b'{"controlId":1,"valueId":"value","text":"x"}'))
put("sysexapi", api(b"\x09\x08\x00\x01") + api(b"\x09\x0a\x02") + api(b"\x05\x01\x00\x03"))
put("sysexapi", api(b"\x7e\x79\x7f") + api(b"\x7f\x7d\x01\x02") + api(b"\x02\x41"))
put("sysexapi", api(b"\x08\x13" + b'{"command":"switchPage","parameter":2}'))

# the API harness: structure from the bytes, random seeds do
import random
rng = random.Random(1)
for i in range(16):
    put("api", bytes(rng.getrandbits(8) for _ in range(rng.choice([16, 64, 256, 1024]))))
EOF

# the regression inputs
for t in staging load midi sysexapi api display; do
	if [ -d "$HERE/regressions/$t" ]; then
		cp "$HERE/regressions/$t"/* "$CORPUS/$t/" 2> /dev/null || true
	fi
done
for t in staging load midi sysexapi api display; do
	printf "%-9s %5d inputs\n" "$t" "$(ls "$CORPUS/$t" | wc -l)"
done
