# Anton: a Linux host for Electra One presets and firmware (unofficial)

Anton runs Electra One presets (`.epr`, `.eproj`) on Linux: the Electra One mk1 firmware
(`firmware-mk1/`, the MIDI Controller app) built for the Linux desktop against a host board
layer (`host/`), as a standalone program (`build/anton`) and as a library for zynthian
(`libanton.so`). It speaks the Electra One SysEx API and MIDI as the unit does. The plan, its
state and its findings are in [PLAN.md](PLAN.md).

Anton is an unofficial project, not affiliated with Electra One. It is built on the Electra
One mk1 firmware, which Electra One publishes under the GNU GPL v3 (github.com/electraone/firmware-mk1);
`firmware-mk1/` is an unofficial fork of it (a subtree with its history), and Anton as a whole is
under the same licence.

## Checkout

```sh
git clone … anton-ctrl && cd anton-ctrl
git submodule update --init cli     # optional: electraone-cli, for tests/alsa.sh
```

`firmware-mk1/` is a subtree with its full history (since 2026-12-06): upstream
(github.com/electraone/firmware-mk1 at 93ad374, by Martin Pavlas and contributors) plus Anton's
`ANTON_HOST` changes (PLAN.md §3.9). Its history before the subtree merge (`d2b553e`) is under
the original paths: `git log d2b553e^2 -- src/Lua`. Upstream's later commits come in with
`git subtree pull --prefix=firmware-mk1 electraone master` (remote `electraone`); a change
for upstream goes out as a patch (`git format-patch` of the commit, paths relative to
`firmware-mk1/` with `--relative=firmware-mk1`).

### Parallel work in worktrees

```sh
tools/worktree.sh add r5          # ../anton-ctrl-r5 on branch r5
# … work, commit
tools/worktree.sh finish r5       # what is to merge
git merge r5
tools/worktree.sh remove r5       # only when clean and merged
```

Each worktree has its own `build/` and `tests/build/`. Give each a different control port
for the tests (`PORT=5300 tests/run.sh`).

## Build

Needs CMake, Ninja, a C++17 compiler (GCC 14+ or Clang), GNU make (CMake asks the firmware's
Makefile for its source lists), zlib, Qt 6 Gui, Quick and Qml (optional: the window and the
hi-res display, `--hires`; without Qt 6, or with `-DHIRES=OFF`, the build is headless only
and window mode says so; `-DQTQUICK=OFF` leaves out the window alone), ALSA (optional: the
sequencer client) and Python 3. SDL2 is no longer used.

```sh
cmake -S . -B build -G Ninja
cmake --build build                 # -> build/anton
```

Options: `-DSANITIZE=ON` (ASan + UBSan, use a separate build directory, e.g.
`cmake -S . -B build-asan -G Ninja -DSANITIZE=ON -DZERO_MALLOC=OFF`), `-DZERO_MALLOC=OFF` (no
zeroed allocations). Run the ASan build with `ASAN_OPTIONS=detect_leaks=0`.
`-DOPEN_FONTS=OFF` draws the 1× text in the unit's own faces (Helvetica, Arial Bold, Menlo,
Open Sans) instead of the default open ones (Liberation Sans, DejaVu Sans Mono, Open Sans:
`firmware-mk1/src/Graphics/Fonts/FontsOpen.inc`, `tools/makefont/makefont.py --open` in the
fork), which keep the unit's cells, baselines and advances, so text sits and wraps exactly as
on the unit; the 1× reference screens (`tests/fixtures/screens`) are the open faces'.
`-DSANITIZE_THREAD=ON` builds with ThreadSanitizer (e.g. `build-tsan`); run it with
`TSAN_OPTIONS=suppressions=$PWD/tests/tsan.supp` (Qt and D-Bus are not instrumented, and
their own locking shows up as false reports), and expect the timing-sensitive sims to run
too slowly to pass.

**Profiling:** `-DPROFILE=ON` builds with frame pointers everywhere, for perf's call graphs
(`kernel.perf_event_paranoid` 1 or lower):

```sh
cmake -S . -B build-prof -G Ninja -DPROFILE=ON -DHIRES=OFF && cmake --build build-prof
tools/mkcard.sh /tmp/prof stress-max
perf record -g --call-graph fp -o /tmp/perf.data build-prof/anton --headless --no-alsa --card /tmp/prof &
# ... switch pages: tools/anton_remote.py vmidi send ctrl F0 00 21 45 09 0A 01 F7, then quit
perf report -i /tmp/perf.data --children --sort symbol
```


### Install and packages

`cmake --install build --prefix /usr` installs `lib/libanton.so.1` (with the dev symlink,
`include/anton.h` and `lib/pkgconfig/anton.pc`), the AntonWidget QML module in
`ANTON_QML_DIR/AntonWidget` (default `lib/zynthian/qml`, where zynthian looks) and, with
`HIRES`, `bin/anton`, the presets shipped with it (`presets/`, a bank folder each, to
`share/anton/presets`: the modulation presets in `Automation/`, presets/README.md) and, with
the LV2 headers, the LV2 plugin's bundle in `lib/lv2/anton.lv2` ("The LV2 plugin" below;
`include/anton_hostio.h` with the dev files).
`packaging/arch/PKGBUILD` is the Arch spec arch-builds builds from
(x86_64, aarch64). `packaging/alpine/APKBUILD` is the Alpine packaging spec nura-builds
builds the `anton-ctrl` and `anton-ctrl-dev` packages from (aarch64, x86_64, armv7).

## Run

```sh
tools/mkcard.sh /tmp/card                # a card with the compat preset in slot 1
build/anton --card /tmp/card           # the window
build/anton --card /tmp/card --scale 0.75
build/anton --headless --card /tmp/card
build/anton --card /tmp/card --hires 2 # the window with the hi-res display
```

The window (the Qt Quick front end, `host/qt`; docs/qt-frontend-plan.md): the screen with
12 knobs in two rows under it and the 6 buttons at its sides, in a window that can be resized
to any size, the panel keeping its aspect. `--scale F` sizes it (1304 × 870 × F; with
`--hires N`, N; never larger than the desktop).

| Input | Does |
| --- | --- |
| left mouse button on the screen | touch (hold for a long touch: the detail view) |
| left mouse button on a knob | knob touch while held; drag up/down to turn |
| mouse wheel over a knob | turn it, 1/64 turn a click |
| left mouse button on a button | press while held |
| `1`-`6`, `Q` `W` `E` `R` `T` `Y` (or `Z`) | select knob 1-6 (top row), 7-12 (bottom row); touched while held |
| arrow keys, wheel elsewhere | turn the selected knob |
| Shift with wheel, arrows or drag | fine steps (1/8) |
| `F1` `F2` `F3` | left top, middle, bottom button (control sets 1, 2, 3) |
| `F4` `F5` `F6` | right top (request patches), middle (snapshots), bottom (pages) |
| `F12` | `window-N.png` (in the working directory, or `$ANTON_SCREENSHOT_DIR`) |
| `P` | Toggle Performance (the preset's performance page, or back; an emulator convenience) |
| drag down on the screen | a swipe: from the left the preset menu, the centre the performance page, the right the main menu; up: the page selection |
| `Ctrl+Q` or closing the window | quit |

Without a display, `QT_QPA_PLATFORM=offscreen` runs it, and the control port's `winput`
(`press|release|move X Y [fine]`, `click X Y [MS]`, `wheel X Y N [fine]`,
`key|keydown|keyup NAME`, `resize W H`; X Y in the panel's logical pixels),
`wscreenshot FILE`, `wpixel X Y` and `wstats` (frames and upload times since the last call)
drive it (the `# window` sims). Where OpenGL is a software rasteriser (llvmpipe), Qt's
software scene graph is used instead; `QT_QUICK_BACKEND` overrides that. `--ui qt` is
still accepted (it is the only window now; `--ui sdl` is refused).

```sh
build/anton --card /tmp/card --panel compact
```

**The compact panel** (`--panel compact`): one row of 6 encoders under the screen, 6 row
buttons on the left beside the screen rows of the mk2's 6 × 6 grid, and the 3 right buttons
as before. The rows are muxed by the host, not the firmware:

- The rows are the firmware's (the surface contract, `docs/surface-link.md` §6b): row r is
  control set (r − 1) / 2 + 1, its upper half (pots 1–6) for odd r and its lower half
  (pots 7–12) for even r. A row button sets the firmware's row, as `09 50 [r]` would (a
  `7E 60 [r] 00` event to a subscribed host).
- The 6 encoders (and their touch) go to the 6 pots of the active row.
- Whatever else changes the row follows: a page switch or `09 0B` (the upper row), a touch
  on another set's control, Lua `surface.setRow`, SysEx `09 50` from a host.
- A selected control (`14 51`, `surface.select`) is framed by the firmware.
- A host can drive any preset without knowing it (§6c): `02 52` answers the current page as
  the firmware has it (controls, cells, values with their text, what each knob turns),
  `7E 62` says it changed; `14 53` turns a knob, `14 54` touches it, `14 55` sets a value,
  `14 56` picks an envelope's handle (`firmware-mk1/SYSEX-API.md`).
- Keys: 1–6 (and Q–Y) the encoders, F1–F3 the upper row of set 1–3, Shift+F1–F3 the lower
  row, F4–F6 the right buttons, arrows turn the selected encoder.

| Input | Does |
| --- | --- |
| `--rows dim` | the firmware dims the controls outside the active set (the default with the normal panel) |
| `--rows marker` | no dimming; a bar beside the active screen row(s) and a thin frame around them |
| `--rows button` | no dimming; the active row's button (the normal panel: the set's left button) lit |
| `--rows marker,button` | both (the default with the compact panel) |

The control port: `button row1`…`row6 [down|up]` the row buttons, `row` the active row,
`pot N STEPS` and `potTouch N 0|1` with N 1–6 the encoders of the active row, and `rawpot`,
`rawpotTouch` the firmware's pots 1–12. The row muxing also works headless
(`--headless --panel compact`), through the control port.

- `--card DIR`: the SD card (a directory; created and laid out by the firmware on its first
  boot). Default `./card`.
- `--headless`: no window (no display needed; the screen is rendered in software either way).
- `--scale F`: the window's size, times 1304 × 870 (default 1; with `--hires N`, N, kept on
  the desktop).
- `--hires N` (2-4; a Qt 6 build): a second picture of the screen at N times the resolution,
  drawn with vector shapes and fonts beside the exact 1× one (PLAN.md §3.12). The window
  shows it in the screen's place (touch maps back to 1×); `screenshot FILE hires` writes it.
  The 1× picture, its screenshots and every test stay as they are.
- `--port N`: the UDP control port on 127.0.0.1 (default 5000; 0: a free one, named in the
  ready line; `none`: no control port).
- `--eeprom FILE`: the EEPROM (default `DIR.eeprom` next to the card).
- `--ram-model teensy|unlimited`: the free-RAM figure the firmware sees (default `teensy`).
- `--load FILE [--slot N] [--lua FILE]`: a preset into a slot before the boot, repeatable
  (see "Loading presets").
- `--pin SLOT`: a pinned preset (1-72, repeatable), as on the mk2: once the firmware has
  started, SLOT's preset is loaded into a context of its own (Lua state, parameter map) and
  keeps running in the background while another preset is shown - its timer, schedule,
  clock, MIDI in and out, and its data pipes both ways (`pipe.subscribe(bank, slot, name,
  f)`). Switching to its slot brings it forward as it was (`onEnter`); switching away again
  sends it back (`onLeave`); unpinned it is suspended, as every preset left that is not
  pinned (see `--max-suspended`). At most 16 presets in memory. The
  control port's `pin SLOT`/`unpin SLOT` do the same at run time; on the panel, the PIN
  PRESET button in the page selection and the preset menu pins or unpins the preset on
  screen (the `togglePinPreset` command), and the preset selection marks pinned slots.
  `docs/per-preset-contexts.md`, `docs/mk2-lua-gaps.md` "Data pipes".
- `--max-suspended N`: presets left (not pinned) stay in memory, suspended - no MIDI,
  timer, pipes or clock - and come back as they were when shown again (`onEnter`, no
  reload), as on the mk2; at most N of them (0-15, default 4), the least recently shown
  ending (`onExit`) beyond that. 0: a preset left ends at once (`onLeave`, `onExit`).
- `--model mk1|mk2`: what the info reply (`01 7F`) and Lua's `controller.getModel()` report
  (default mk2, the target since 2026-11-21). `mk1` changes only that: the mk2 Lua API and
  everything else stay.
- `--paint-purity off|warn|refuse`: the paint purity check (the library's
  `anton_options.paint_purity`, `include/anton.h` "Paint purity"). A paint callback should
  only draw; a call with a side effect from one (a value set, MIDI sent, a timer changed, data
  persisted, a page switched, another control repainted, ...) is noticed: `warn` (the default)
  logs a warning to stderr the first time for a control and API, with the Lua line (`paint
  purity: slot 0 control 1 paint calls value:setValue at ctrlv2/p000.lua:17 (let through)`),
  then a count at most every 10 s, and lets the call through; `refuse` also skips it (the
  binding returns nil, the paint draws on); `off` checks nothing. The control port's `purity`
  answers the counts as JSON. `tools/purity_survey.py PRESET...` runs presets through it
  (every page, touches, knobs, MIDI clock).

The firmware's log goes to stderr.

The control port takes one text command per datagram and answers each:

```sh
tools/anton_remote.py ping           # pong
tools/anton_remote.py uptime         # seconds, main loop passes, timer calls, longest pass, heap
tools/anton_remote.py tasks          # each firmware task: runs, last run, longest run
tools/anton_remote.py log 20         # the last lines of the firmware log
tools/anton_remote.py screenshot /tmp/screen.png   # a PNG of the panel
tools/anton_remote.py load my.epr 5  # a preset (.epr with its .lua, or .eproj) into slot 5
tools/anton_remote.py screenshot /tmp/hi.png hires # the hi-res display (--hires N)
tools/anton_remote.py pixel 40 60    # one pixel of the panel, RRGGBB
tools/anton_remote.py pot 1 10       # turn knob 1 by 10 steps of 1/64 turn
tools/anton_remote.py potTouch 1 1   # touch knob 1 (0: release)
tools/anton_remote.py touch 92 67 800    # a touch of 800 ms at 92, 67
tools/anton_remote.py button rightBottom # leftTop ... rightBottom, [down|up]
tools/anton_remote.py pipe list      # the data pipes and subscriptions of the running preset
tools/anton_remote.py pipe send 1 2 lfo1 0.5   # a sample, as if the preset in bank 1 slot 2 sent it
tools/anton_remote.py pin 2          # slot 2 pinned: running in the background (unpin 2)
tools/anton_remote.py contexts       # the presets in memory: bank, slot, foreground, pinned, suspended
tools/anton_remote.py lua 2 'print(x)'   # Lua in the state of slot 2's preset (a pinned one too)
tools/anton_remote.py performance    # Toggle Performance: the preset's performance page, or back
tools/anton_remote.py purity         # the paint purity check's counts (--paint-purity), JSON
tools/anton_remote.py quit
```

## MIDI

`build/anton` is an ALSA sequencer client, "Electra Controller", with the unit's ports:

| ALSA port | On the unit |
| --- | --- |
| `Electra Port 1`, `Electra Port 2` | USB device cables 1 and 2 (the controls' MIDI) |
| `Electra CTRL` | USB device cable 3: the SysEx API (editor, electraone-cli), the logger |
| `MIDI 1`, `MIDI 2` | the DIN ports |

```sh
aconnect -l                                    # client "Electra Controller" and its ports
aseqdump -p "Electra Controller:0"             # what the knobs send on Port 1
aconnect "Electra Controller:0" "Your Synth"   # or connect the port in your DAW
```

electraone-cli (the `cli/` submodule):

```sh
cmake -S cli -B build/cli -G Ninja -DELECTRAONE_BUILD_EXAMPLES=OFF && cmake --build build/cli
build/cli/electraone info                      # matches the port by "CTRL"
build/cli/electraone preset set-slot -b 0 -s 6
build/cli/electraone preset upload my.epr      # up to about 16 KB (RtMidi's ALSA backend)
build/cli/electraone lua upload my.lua
build/cli/electraone files upload --location slots --type preset --bank 0 --slot 8 big.epr
build/cli/electraone preset switch -b 0 -s 6
```

With two instances running, "CTRL" matches both: pick one with `--port CLIENT:2` (the client
number from `aconnect -l`).

Options: `--client-name NAME` (the client's name, default "Electra Controller"), `--no-alsa`
(`--midi none`: no sequencer client; the control port's virtual cables only; `--midi jack`: a
JACK client instead, "Running as a zynthian engine"),
`--midi-trace` (every message in and out on stderr), `--through` (connect Electra CTRL both
ways with `Midi Through:0` at the start: for app.electra.one in a browser that only sees Midi
Through; don't use it while another program bridges Midi Through).

**Installing presets from the web editor (Chromium).**
- **Best:** pick "Electra Controller / Electra CTRL" in the editor directly, if the browser
  lists it. Chrome's ALSA backend lists user clients like this one. It lists only Midi Through
  when its udev view of the sound cards doesn't match the sequencer's card clients (e.g. a
  sandboxed browser), which freezes its port list. Start build/anton first, then restart the
  browser.
- **Midi Through bridge:** works too (`--through`, or `aconnect` both ways). Midi Through sends
  everything back to everyone, so the firmware's own replies come back into CTRL, possibly in
  the middle of an upload. The host recognises and drops those echoes; it logs "connected both
  ways with Midi Through" when it sees the loop.
- **No pacing from Chrome:** Chrome sends a preset in 256-byte events as fast as it can, with
  no flow control and no check of the result. The input thread only drains into its own queue;
  1.5 MB bursts came through intact in tests. If the kernel still has to refuse events, the
  firmware log says so: `logsearch overrun` finds "ALSA input overrun: the kernel refused N
  events". The control port has
`vmidi send CABLE HEX` (`port1 port2 ctrl din1 din2 host1 host2`) and `vmidi log on|off`.

### The USB host sockets

The unit's two USB host sockets take class-compliant MIDI devices. Here they take other ALSA
clients:

```sh
build/anton --card /tmp/card --usb-host "Launchpad,Midi Fighter"
```

Each pattern matches clients by name (the first match takes the first free socket); a client
is a device and its ports are its cables. Devices that appear later are plugged in when they
show up, and unplugged when they go. The firmware sees each within 2 seconds (its USB host
scan); the USB host window (right bottom, then right top) and `02 10` show it, with the client
name as the product. Its MIDI comes in on the USB host port it is assigned to (port 1 by
default; `usbHostAssigments` in the configuration), and what the firmware sends on that port
goes to its first port (cable).

Virtual devices over the control port: `vmidi attach host1 NAME [VID PID]`, `vmidi send
host1[:CABLE] HEX`, `vmidi detach host1`.

## Running as a zynthian engine

What zynthian's engine for Electra One presets (`zynthian_engine_anton`, docs/zynthian-page-model.md
§4 and "M3 status") needs: one headless instance per source processor, in a directory of its
own, as a JACK MIDI client named after the processor, following JACK transport, with its data
pipes ("lanes") pushed over UDP and its state saved and restored over the control port.

```sh
build/anton --instance ~/.local/share/zynthian/anton/anton_01 --midi jack \
    --client-name anton_01 --load "data/Euclidean 1.2.eproj"
# stdout, once the presets loaded at the start have run their onReady:
ready port=40706 midi=jack transport=jack pid=772943 client=anton_01
```

| Option | Does |
| --- | --- |
| `--instance DIR` | the card `DIR/card` and the EEPROM `DIR/card.eeprom` (DIR is created), headless, a free control port unless `--port` says; nothing is written outside DIR |
| `--port N` | the control port (0: a free one; `none`: no port) |
| `--midi alsa\|jack\|none` | the MIDI backend: the ALSA sequencer client (default), a JACK MIDI client, or none |
| `--client-name NAME` | the ALSA or JACK client's name. JACK uses it exactly: a name in use stops the start (exit 1, "JACK client name … is taken") |
| `--transport midi\|jack\|internal` | the presets' external clock: MIDI clock arriving on the inputs (the default with ALSA), JACK transport (the default with `--midi jack`; MIDI clock, Start, Stop, Continue and Song Position arriving on any input are dropped), or none (dropped too; only the presets' own clocks) |
| `--clock-port NAME` | the input the JACK transport's clock arrives on: `din1` (default: MIDI IO port 1, what Euclidean and Cartesian follow by default), `port1`, `port2`, `ctrl`, `din2` |
| `--jack-out NAME` | what the JACK port `midi_out` carries: `port1` (default, USB device cable 1, where the presets send by default), `port2`, `din1`, `din2`, `ctrl`, or `merge` (Port 1, Port 2, MIDI 1, MIDI 2; a preset that sends to port 1 of every interface is then heard twice) |

**The ready line** (stdout, once, flushed; nothing else goes to stdout):
`ready port=PORT midi=alsa|jack|none transport=midi|jack|internal pid=PID[ client=NAME]`,
`client=` last, as an ALSA name may hold spaces. It comes when the firmware is in its main loop
and the presets loaded at the start (`--load`, `--pin`) have run their `onReady` (at the latest
60 s after the main loop began). The control port answers `ping` with `pong` from then on (and
earlier, during the boot).

**The JACK client.** Ports, registered in this order (zynthian's autoconnect connects a
client's first MIDI output and first MIDI input, `jclient.get_ports(jackname, …)[0]`, so a MIDI
Tool processor's output reaches the next processor):

| JACK port | Is |
| --- | --- |
| `midi_out` | output: what the firmware sends on Port 1 (`--jack-out`) |
| `Port 1 in`, `Port 1 out` | USB device cable 1 (the first input: what the chain feeds) |
| `Port 2 in`, `Port 2 out` | USB device cable 2 |
| `CTRL in`, `CTRL out` | USB device cable 3, the SysEx API |
| `MIDI 1 in`, `MIDI 1 out`, `MIDI 2 in`, `MIDI 2 out` | the DIN ports |

What comes in is handed to the firmware one JACK period after its cycle, at its frame's
offset; what the firmware sends goes out one period after it was sent, at the matching frame:
the spacing survives, the latency is constant (two periods there and back). The firmware's own
router passes MIDI on as configured (by default incoming clock and notes on Port 1 come out of
Port 1 again, so of `midi_out` too).

**JACK transport into the firmware's transport** (`--transport jack`; zynseq is the timebase
master). Each JACK cycle the client reads the transport; its position in quarter notes from
the BBT fields (`bar`, `beat`, `tick`, `ticks_per_beat`, `beats_per_bar`, `beat_type` when it
is a power of two, else a beat is a quarter note), or from the frame and the last tempo when
there is no BBT (120 BPM before any). Into the clock port (`--clock-port`), as MIDI arriving
there, so every preset's `transport.onX` and `setClockSource` work as with a MIDI clock:

| JACK transport | The firmware gets |
| --- | --- |
| stopped → rolling, at frame 0 or at a bar (less than a pulse or a period after it) | Start (`FA`), then the clock from the bar's downbeat (the first Clock after Start is the downbeat; one already past goes out at once) |
| stopped → rolling, elsewhere | Song Position (`F2`, the next sixteenth), Continue (`FB`), then the clock from that sixteenth |
| rolling | a Clock (`F8`) at every 1/24 quarter note of the position, at its frame: 24 ppq at the transport's tempo, phase-locked to the bar |
| a jump while rolling (more than two pulses and a period off) | Stop, Song Position, Continue |
| rolling → stopped | Stop (`FC`) |
| `beats_per_minute` (while BBT is valid) | `transport.getTempo()` answers it and the presets' internal clocks run at it (`setTempo` is kept and comes back when there is no BBT); `transport.getBpm()` answers it exactly (also while stopped) for a preset that follows the clock port (no `setClockSource`, or one that matches it) |

Measured (`tests/jack_test.py`, pipewire-jack, 48 kHz, 1024 frames): beats spread 1 ms;
on pipewire the first period of a roll repeats frame 0, so the first beat or two come one
period early, then lock.

**Control-port commands for the engine** (one datagram each, one reply each; replies are at
most 64 KB):

| Command | Reply |
| --- | --- |
| `ping` | `pong` |
| `load FILE [SLOT]` | `ok slot N` (FILE without spaces) |
| `lanes list` | a line per data pipe the presets in memory acquired, `lane BANK SLOT NAME sent N min X max Y range R` (below), and `subscriber HOST:PORT rate R datagrams N` when subscribed; `none` |
| `lanes subscribe [HOST:]PORT [RATE]` | `ok lanes HOST:PORT rate R` (RATE 1-2000, default 200; one subscriber, a new one replaces it) |
| `lanes unsubscribe` | `ok` |
| `state get` | the state JSON, or `error: state get: the state is N bytes, more than a datagram holds: use state get FILE` |
| `state get FILE` | `ok FILE BYTES` |
| `state set FILE`, `state set {JSON}` | when the presets are up again: `ok state restored foreground N pinned M`, or `error: state set: …` (allow 30 s) |
| `contexts` | the presets in memory |
| `jack` | the JACK client: rate, period, transport state, tempo, position, pulses, counts |
| `quit` | `bye` |

**Lane datagrams** (UDP to the subscriber, one sample each): `lane BANK SLOT NAME VALUE`, e.g.
`lane 1 1 output -0.942703426`. BANK 1-6 and SLOT 1-12 are the preset's that owns the pipe,
NAME has `%XX` for a space, a control character or `%`, VALUE is `%.9g`. Each pipe's latest
sample is sent at most RATE times a second, only when a new one came since (Send LFO sends 50 a
second: 50 datagrams a second at the default rate, 20 at RATE 20).

**Lane ranges.** VALUE is the raw float the script passed to `pipe.send`. A pipe the
modulation engine drives has the range the modulation declares (its output's: `0..1` or
`-1..1`, docs/modulation.md), reported from the start (`lanes list`: `range R`; anton_lanes:
`range` and `declared`). A plain pipe declares none: `lanes list` reports what has been seen: `min X max Y` (since the pipe's first sample,
whether subscribed or not) and `range 0..1` when every value so far fits 0..1, `range -1..1`
when they fit -1..1, `range raw` otherwise, `range unknown` before the first sample. It is an
observation: right after a start an LFO has not swung through its cycle yet (read it again
after a cycle, or use the preset's convention). Known conventions: Send LFO's `output` (and
any name it is given) is -1..1 (its DEPTH and OFFSET scale it within that); the pipe fixtures
`ramp` 0..1 and `lfo` -1..1. zynthian's modulation sources take 0..1 or -1..1 (`bipolar`):
map `range -1..1` to bipolar, `0..1` to unipolar, `raw` by the observed min and max.

**The state JSON** (`state get`; `tools/state_tool.py summary FILE` prints one):

```json
{"format": "electra-state", "version": 1, "foreground": 1,
 "presets": [
  {"slot": 1, "bank": 1, "bankSlot": 1, "name": "Send LFO",
   "foreground": true, "pinned": false, "suspended": false,
   "epr": {"version": 3, "name": "Send LFO", "...": "the preset, ctrlv2/p000.epr"},
   "lua": "-- Send LFO ... (ctrlv2/p000.lua, or null)",
   "data": "{\"pipeName\":\"output\", ...} (ctrlv2/p000.json: persist()/persistJson(), or null)",
   "performance": null,
   "values": {"version": 1, "projectId": "JZ6pW3JMNqvWMlgZmTPM",
              "parameters": [{"deviceId": 1, "messageType": 0, "parameterNumber": 1,
                              "midiValue": 40}, "..."]}}]}
```

Every preset in memory (on screen, pinned, suspended), in slot order. `values` is the
parameter map's state format (`02 41`'s content without the controls). A file that is not a
JSON object is given as a string. A state with a script is larger than a datagram (Euclidean's
is 315 KB): use the FILE variants. `state set` writes the presets' files into the card
(as `tools/state_tool.py restore` does, in-process), ends what of those slots is in memory, recalls the values at
each load (before the script, as a kept state is) and once more after its `onReady` (as if
they came in: the values' functions run; Euclidean sets its values in `onReady`), loads the
foreground (the same slot is loaded again) and the pinned ones, and answers when all have run
their `onReady`. A suspended preset gets its files and values back and comes up with them when
shown. Not in the state: the firmware's own snapshots (`ctrlv2/snaps`), the presets on the card
that are not in memory, the setup.

```sh
tests/engine_test.py      # instances, the ready line, lanes, state round trips (PORT .. PORT+9)
tests/jack_test.py        # the JACK client and transport (skipped without a JACK server)
```

## The library (libanton.so)

The same core as a shared library for zynthian's process (docs/zynthian-inprocess-plan.md,
steps L1, L2 and L3 done, the fixes from L4's first runs, the paint purity check and the
leftovers of §17: API 6): `build/libanton.so` beside `build/anton`, its C API in
`include/anton.h` (the reference, in the header's comments), a ctypes wrapper in
`zynlibs/anton/anton.py` (for zynthian-ui to carry unchanged, in the style of
zynseq.py). One runtime per process; up to 16 sources (presets in slots of the runtime's card)
in it at once, each with its own JACK client, or (API 18) a host-I/O port instead:
`include/anton_hostio.h`, the slot's MIDI exchanged with the caller's audio cycle (in at
frames, out at frames, the transport from the caller's position), real-time safe; the LV2
plugin's backend ("The LV2 plugin" below; `tests/hostio.py` drives it from Python).

```python
import anton                                   # zynlibs/anton
an = anton.anton()                        # $ANTON_LIB, else beside the file
an.create("/tmp/anton", transport=anton.ANTON_TRANSPORT_JACK)
an.source_load(0, "data/Send LFO.eproj", jackname="anton-01")
an.source_load(1, "data/Euclidean 1.2.eproj", jackname="anton-02")
an.read_lanes()           # ([(0, "output", -0.94, seq)], overflowed)
an.read_lane_samples()    # every sample with its time: ([LaneSample(slot, lane_id, name,
                          #   time_us, jack_frames, value, seq, lane_seq, lost), ...], overflowed)
an.lane_rules([anton.LaneRule(slot=0, name="output", max_rate_hz=100)])  # the reader's lanes
reader = an.lane_reader([anton.LaneRule(slot=1)]); reader.read()  # a reader of its own
an.page_view(1)           # 01 52's document of slot 1: controls with bounds, custom, hasPaint
an.set_value(0, 1, 53, "value"); an.read_values()   # value events, each with its slot
an.state_get(1, "/tmp/euclid.json"); an.state_set(1, "/tmp/euclid.json")  # slot 0 runs on
an.widget_watch(1, 1)     # a Lua widget (Euclidean's PATTERNS): FRAME_READY view events
data, generation = an.widget_frame(1, 1)            # its display list
an.touch_control(1, 1, anton.ANTON_TOUCH_CLICK, 10, 20)  # to its touch callback
an.source_unload(0); an.read_log(); an.destroy()
```

- **Build hygiene:** no Qt (the library never makes a QGuiApplication or sets
  `QT_QPA_PLATFORM`), no wrapped allocator (the RAM model is "unlimited"), position
  independent, every symbol hidden but `anton_*` (`-fvisibility=hidden`, a version script; Lua and
  the Arduino names stay inside). Nothing goes to stdout or stderr: the firmware's log, the
  host's lines and Lua's own writes go to a ring (`anton_read_log`; the firmware's trace lines
  only with `log_trace`). The firmware writes nearly everything at its "error" level (the one
  its logger always shows), so its lines are sorted by what they say: errors (failed, cannot,
  invalid, refused, a script's Lua error), warnings (missing, ignored), else `ANTON_LOG_DEBUG`;
  the scripts' `print`/`logger.write` are `ANTON_LOG_LUA`, a debug severity
  (`anton.LOG_SEVERITY` maps every level to Python's logging). A reset the firmware asks
  for stops the runtime (`ANTON_EDEAD`) instead of exec'ing the host process: `anton_alive` turns 0
  (lock-free, for the ticks), the rings hand out what is left and then answer `ANTON_EDEAD`,
  `anton_read_log` still reads (the cause), and `anton_destroy` closes its JACK clients.
- **Numbers in the C locale, whatever the host's:** a host that sets its locale from the
  environment (Qt's `setlocale(LC_ALL, "")` under `LC_NUMERIC=de_DE.UTF-8`) still gets `0.5`,
  never `0,5`, in the JSON, the value texts, anton.lv2's shared memory and the presets' Lua. Our
  own code formats and parses floats with `std::to_chars`/`std::from_chars`
  (`host/core/hostnumber.h`), the Lua writes and reads them in the C locale
  (`firmware-mk1/lib/lua/luaconf.h`, `host/bsp/hostluanumber.cpp`), and every thread of ours
  starts in a C locale object (`hostThread`, `host/core/hostlocale.h`; the calls switch the
  caller's thread for their duration and put its locale back). `setlocale()` is never called.
  `tests/locale_test.py`.
- **Threads:** named (`anton-fw` the firmware's, `anton-jackin` each JACK client's
  delivery thread; JACK's process threads are libjack's own).
- **Threads:** the firmware runs on its own thread; every call is thread-safe and queues a
  command that runs between two main loop passes; the calls that wait take `timeout_ms`
  (`ANTON_ETIMEDOUT`; 0: queue and return). Events come through rings (value events 1024,
  view events 256, log 256 × 160 bytes, lanes a latest-value table of 64 with sequence
  numbers, the lanes' timestamped samples 8192), each with an overflow flag; nothing calls
  back.
- **Sources:** `anton_source_load(slot, preset, lua, jackname, jack_out)` writes the preset
  (as `tools/load_preset.py` does, into a staging card on the caller's thread), makes its JACK client
  (named exactly `jackname`, M3's ports in M3's order; `NULL`: none), ends the slot's old preset,
  loads the new one as a pinned preset context and waits until its `onReady` has run. The
  firmware's screen stays on an empty slot; `anton_source_foreground(slot)` puts a source on it
  (-1: none). Every call's slot selects that source: page views (`anton_page_view`, any page;
  `anton_pages`), input (`anton_set_value`, `anton_step_value`, `anton_reset_value`, `anton_turn_pot`,
  `anton_touch_pot`, `anton_set_active_value`, `anton_step_active_value`; the generic provider's 02 52,
  14 53-14 56 of docs/surface-link.md §6c as calls; `anton_turn_pot` with `ANTON_POT_KNOB_STEPS`
  scales a turn of a source off screen as the unit's knob does, as on screen; without it, off
  screen is a value step per delta), lanes, state. Value events (7E 63) and
  view events carry their source's slot: page view changed and page switched (a colour,
  variant or active value changed on any page, not only the current one, gives page view
  changed for that page: pushed right after the firmware pass the change ran in, about
  1 ms, by a hook in the setters, at most one a page per 5 ms (`view_coalesce_ms`); the
  screen's current page also from 7E 62; whatever has no hook from the page views
  polled ten times a second), row and selection (7E 60/7E 61, the screen's),
  "controls changed" per source (a hash of each one's controls and groups, ten times a
  second). The page view lists the page's groups too (`groups`: label, colour, variant,
  visibility, bounds, cell and span, live after Lua's changes). The state
  is M3's electra-state JSON of one source's preset; `anton_state_set` puts the state's
  foreground preset into that slot and leaves the other sources running.
- **MIDI per source:** each source's JACK client carries only what its preset context sent
  (midi_out and the port outputs as its port map says, below), and what comes in on its inputs
  reaches only that context, SysEx and the notes `schedule.whenNotes` sees held included (a long
  SysEx split over several JACK events is put together first; CTRL in is not read). SysEx
  for the firmware itself (`F0 00 21 45`) on Port 1 in or Port 2 in is dropped, with a log line
  a second at most: the firmware hands it to its SysEx API, whose every command acts on the
  whole runtime (`7F 78` reboot and `7F 7F` update mode would stop it for good). One JACK
  transport follower for the runtime (in one of the clients) feeds every context's clock;
  a source that has run its `onReady` while the transport rolls gets Song Position and Continue
  for itself at the next bar (so a preset that ignores Song Position, as Euclidean does, plays
  the same pattern step as the sources that started at a bar, on the same pulses); a timebase
  master whose tick stalls within the beat (stock zynseq) is interpolated from the frames
  (where in the beat a roll starts: from its `JackBBTFrameOffset` when it sets one).
- **Timestamped lanes (API 13):** `anton_read_lane_samples` hands out every sample of every
  lane, not only the latest: one ring of 8192 for all lanes (8 lanes at 1 kHz for a second),
  filled lock-free on the firmware thread as each sample is sent, the oldest dropped when it is
  not read (the overflow flag, a gap in `seq`). Each sample has its lane's slot, `lane_id`
  (`anton_lanes` `id`, never reused in the runtime) and name, the raw value and its time:
  `time_us` on CLOCK_MONOTONIC (Python's `time.monotonic_ns() // 1000`; pipewire-jack's
  `jack_get_time()` too, jackd2's is CLOCK_MONOTONIC_RAW: add the offset, as `jack_frames`
  does) as the sender stamped it, a native modulation's sample exactly on the engine's 1 ms
  grid, a script's `pipe.send` the time of the call; with a JACK client, `jack_frames`, the
  same time as a JACK frame time (`jack_time_to_frames`). A host
  interpolates between them in its own time base. A source's samples go with its lanes when it
  is unloaded or replaced (also those not yet read). `anton_read_lanes` and `lane_rate` are
  unchanged; `anton_stats` `rings.lanes.samples`. Tested in `tests/modulation_test.py`
  (every sample of two 1 kHz LFOs on the grid with the sine's values, overflow, a Lua LFO,
  teardown, the JACK frames); `tests/modulation_bench.py` measures the ring too.
- **Lane rules, per-lane continuity, slim samples (API 14):** `anton_lane_rules(rt, rules, n)`
  sets the reader's lanes and rates, applied in the library as the ring is read (the producer
  is untouched): each `anton_lane_rule` matches a lane by `lane_id`, or by `slot` (-1: any)
  and `name` ("": any), the first that matches counts, a lane none matches is left out
  (`n = 0`, the default: everything); `max_rate_hz` decimates to one sample per point of an
  even grid on CLOCK_MONOTONIC, the sample nearest each point (none held back). Ids are never
  reused, so a rule by id stops matching when the source is reloaded; by slot and name it
  follows the new lane (zynthian's choice). Each sample has `lane_seq`, its number in its
  lane, and `ANTON_LANE_LOST` in its flags when samples of that lane were lost in an
  overflow before it (not those a rule left out): a reader restarts only those lanes.
  `anton_read_lane_samples_slim` hands out `anton_lane_slim` (48 bytes, no name; the names
  from `anton_lanes` by id); `anton_read_lane_samples` works as in API 13. Python:
  `read_lane_samples()` uses the slim call (names from a cached `lanes()`, looked up again
  for a new id), about 0.55 us a sample against 1.1 us before; `lane_rules([...])` with
  `LaneRule(lane_id, slot, name, max_rate_hz)` or lane ids. **Readers of their own:**
  `anton_lane_reader_open(rt)` (up to 4 beside the default reader the calls above read), each
  with its own position in the ring (from the newest sample), its own rules
  (`anton_lane_reader_rules`) and its own overflow (`anton_lane_reader_read`, the slim
  samples): one that falls behind loses only its own samples, the producer never waits; Python
  `an.lane_reader(rules)` → `LaneReader` (`read()`, `rules()`, `close()`). `jack_frames` is
  mapped through the runtime's own clients with the offset of JACK's clock (CLOCK_MONOTONIC_RAW
  with jackd2, CLOCK_MONOTONIC with pipewire-jack) measured at each read (anton.h). Tested in
  `tests/modulation_test.py`.
- **Lane lookahead (API 20, `docs/lane-lookahead-plan.md`):** the modulation engine publishes
  its lane samples ahead of their time, up to the largest horizon of the open readers (at most
  100 ms): each reader its own (`anton_options.lane_lookahead_us` and `anton_lane_horizon` the
  default reader's, `anton_lane_reader_horizon` an opened one's), handed a sample only once its
  time is within it. An event that changes a lane's future (`:set{}`, `:trigger()`,
  `:release()`, `:stop()`, a note, a synced lane's transport start, stop, relocation or tempo
  change) is a revision: a marker (`ANTON_LANE_MARKER`, the lane's `rev` one higher, from its
  time) before the samples again from there; every sample carries `rev` (the structs' former
  `reserved`) and `ANTON_LANE_AHEAD` or `ANTON_LANE_LIVE` (`pipe.send`, a modulation's first).
  `jack_frames` of a future time from a cycle clock the JACK clients publish (a jump of it, an
  xrun's, revises every lane). `anton_lane_reader_try_read` for a JACK process callback: no
  lock wait (`ANTON_EBUSY` while the reader's rules change), no allocation, no logging. Python:
  `create(lane_lookahead_us=)`, `lane_horizon()`, `lane_reader(rules, horizon_us)`,
  `LaneSample.rev`/`.flags`. Tested in `tests/lane_lookahead_test.py` and
  `tests/lane_tryread_test.c` (ctest); `tests/modulation_bench.py --lookahead` measures the
  delivery.
- **MIDI in frames (API 21; `docs/native-timing-plan.md` T0-T2):** `midi.at`'s held messages and
  the modulation engine's parameter targets (CC 7/14 bit, NRPN, RPN, pitch bend, aftertouch) go
  to a source's timed output (its JACK client, its host-I/O port) up to the MIDI horizon
  (`anton_options.midi_horizon_us`: the period and 2 ms; -1 the output timer as before) ahead of
  their time, stamped, and its audio thread places each at its frame (late ones at frame 0,
  counted); a modulation's revision voids what it made ahead (a per-target revision the audio
  thread checks, lock-free). The real-time guard: Lua and the library's waits for the firmware
  abort on a thread that runs a cycle (every build but Release). anton_stats "midiAt",
  "rtGuard", a source's "aheadPlaced", "aheadLate", "aheadDropped". Python:
  `create(midi_horizon_us=)`. Tested in `tests/timing_rt_test.c` (ctest, CI: no allocation or lock
  inside the cycle) and `tests/timing_test.py --jack` (the VM's `timing` suite).
- **Note ids and per-note expression (API 22; `docs/mpe-plan.md` phase A,
  `docs/note-ids-plan.md` N1):** every note a source sends or hears has an id (zynthian's form,
  origin 4); Lua gets and gives them (`midi.sendNoteOn`'s answer, `midi.onNoteOn`'s trailing id,
  `midi.sendExpression`, `midi.onNoteExpression`, `midi.parent`), patterns carry per-step
  pitch, pressure and timbre (a value or a curve), the modulation has an `{expression = kind}`
  target. Each output's `encoding` in the port map (plain, mpe: API 24, ids);
  `anton_source_note_rings`: zynthian's note ring (zynring v2) written by the audio thread with
  each note's id and parent (`third_party/zynring/zynring.h`, a byte-identical copy). The MPE
  presets (`presets/MPE`). anton_stats "noteIds", a source's "ring". Python:
  `source_note_rings()`. Tested in `tests/mpe.sim`, `tests/note_ring_test.c` (ctest, CI) and
  `tests/vendored_test.py`; MPE streams for phase B in `tests/fixtures/mpe`.
- **Received note ids and exact parents (API 23; `docs/note-ids-plan.md` N2):**
  `anton_source_note_rings`' in ring is read: the audio thread claims a cursor on zynthian's
  router output ring of the source's chain and takes its records as Port 1's messages with
  zynthian's ids (their port copies dropped, the port's other events with stand-ins: zynmod's
  ring-input rule). Lua's trailing ids, `midi.onNoteExpression`, the held notes (`whenNotes`'
  `id`) and the note-triggered envelopes follow them; `modulation.arp`'s steps and a pattern's or
  step's `parent` make the notes they play from the held note, during its life. anton_stats a
  source's "ringIn", "modulation" `parents`, `parentsEnded`. Tested in
  `tests/note_ring_in_test.c` (ctest, CI: a fake router) and `tests/noteids.sim`.
- **MPE in and out (API 24; `docs/mpe-plan.md` phase B):** on zynthian's zynmpe
  (`third_party/zynmpe`, vendored byte for byte from zynthian-ui, `tests/vendored_test.py`). In:
  each input port's zones learned from the device's MCM (or the port map's `"inputs".ID."mpe"`,
  the standalone's `--mpe-in`); a member channel's bend, pressure and CC 74 are its newest note's
  expressions (`midi.onNoteExpression`, the note's id: the router's or Anton's stand-in), the
  master's the zone's. Out: `"encoding": "mpe"` puts each note on a member channel of a zone
  (zynmpe's allocator: 15 voices, release tails, stealing; the MCM and RPN 0 first), its pitch,
  pressure and timbre as the channel's bend, pressure and CC 74, at their frames;
  `"outputs".ID."mpe"` sets the zone, members, bend ranges, choke and tail (the standalone:
  `--mpe-out port1[:upper,members=7,...]`). anton_stats a source's "mpe". Tested in
  `tests/mpe_test.py` (ctest, CI: `tests/fixtures/mpe` decoded and round-tripped, the settings,
  Expressive Steps and Echo encoded mpe), `tests/note_ring_in_test.c`, `tests/mpe.sim` and
  `tests/mpe_jack_test.py --jack` (the VM's `mpe` suite: JACK, and Surge XT as the MPE synth).
- **The thru's note ids, `midi.thru` (API 25; `docs/note-ids-plan.md` "The thru"):** what the
  firmware's MIDI router forwards (Port 1 in to MIDI 1 and USB HOST 1, ...) keeps the input's
  note id (a forwarded note on, its off and poly pressure: no new id, no parent, one note on per
  id); `midi.thru(false)` stops the router's thru of a preset's channel messages (the clock
  still), for presets that play the notes themselves (Echo and MPE Arp do). zynmpe re-vendored
  (zynthian-ui 67c70ced9: a member's RPN 0 zone-wide, CC 120 / 123 per channel, the upper zone's
  encoder, `MPE_EV_ZONES`), Anton's workarounds gone. Tested in `tests/thru_ids_test.c` (ctest,
  CI: a fake router, a thru-only preset and Echo, the note ons per key and id counted),
  `tests/noteids.sim`, `tests/mpe.sim`.
- **Per-note modulation, expression targets made ahead (API 26; `docs/modulation.md`
  "Per-note modulation"):** `modulation.envelope{ perNote = true }` and `modulation.lfo{
  perNote = true }` keep a voice for each note (16 a modulation, keyed by the note's id: the
  notes in, `notes = "in"`, the thru keeping their ids, or those the preset sends, `"out"`, or
  both), each triggered by its note's on with its velocity, released by its own off, freed after
  its release, the pool's oldest released voice stolen first; its values go to its note only,
  as `{expression = kind}` (an MPE member channel's CC 74, pressure or bend; plain: pressure as
  poly pressure). The `{expression}` targets, mono and per-note, are made ahead to the MIDI
  horizon and placed at frames (T2's way), a note's values never before its note on; the MPE
  encoder holds an expression that comes before its note's on for it (a note placed by its beat
  lands a few frames after its time), sends a released note's in its tail, and drops a dropped
  note's (Expressive Steps: unmatched 11 % -> 0). The preset `presets/MPE/Per_Note_Envelope`.
  anton_stats "modulation" `exprAhead`, `exprRevisions`, `"voices"`; a source's
  `expressionOrphaned`, `"mpe"` `"out"` `"waited"`. Tested in `tests/pernote.sim`,
  `tests/mpe_test.py` (ctest, CI), `tests/pernote_rt_test.c` (ctest, CI: no allocation or lock
  inside the cycle) and `tests/mpe_jack_test.py --jack` (the VM's `mpe` suite, Surge XT).
- **Parents followed, one note on per id, MPE Arp on the engine (API 27;
  `docs/modulation.md` "Parents followed", `docs/note-ids-plan.md` "As built: one note on per
  id"):** a note made from a note that came in takes that note's pitch, pressure and timbre live,
  passed on by the source's audio thread at the parent's frames (a table of 16 parents, 16
  children each), its parent's values right after its note on; `modulation.arp`'s steps follow
  all three by default, a pattern's or a step's `follow` / `amount` and Lua's `midi.parent(id,
  { follow = ..., amount = a })` on request; pitch adds to a child's own per-note pitch, its own
  pressure and timbre win; a replay's note does not follow (Echo keeps its Lua replay). Patterns
  run free (`rate`, steps a second, no transport). MPE Arp (presets/MPE) is the engine's arp now
  (a free-running pattern of `modulation.arp`'s steps; no Lua per step, no Lua forwarding).
  zynthian's contract, one note on per id per stream: an output writing the note ring or
  encoding MPE drops a second note on whose id it has (one input note forwarded to two outputs
  that both feed the chain), the copy's note off and its expressions. anton_stats a source's
  `"follow"` and `"dedupe"`. Tested in `tests/follow.sim`, `tests/mpe.sim`, `tests/mpe_test.py`,
  `tests/thru_ids_test.c`, `tests/follow_rt_test.c` (ctest, CI: no allocation or lock inside the
  cycle) and `tests/mpe_jack_test.py --jack` (the VM's `mpe` suite, Surge XT).
- **Per-note expression on zynthian's note rings (N3, API 28; `docs/note-ids-plan.md` "As built
  (N3)"):** a note's pitch, pressure and timbre travel as records of their own in the note rings,
  one MIDI 2.0 UMP message addressed by the note's id (zynring.h "Per-note expression": a per-note
  pitch bend over ±48 semitones, poly pressure, registered per-note controller 74; zyncoder
  f8159a4, zynmpe's `mpe_ump` vendored). Out: every expression for a note on the chain's output
  (Lua's `midi.sendExpression`, a pattern's step expression, the `{expression}` targets, a
  followed parent's values) after its note's on, at its frame, none after its off, pitch clamped
  to ±48; a note's pressure no longer a poly pressure record; the JACK port MIDI 1.0 as before.
  In: the router's records for the notes Anton read reach `midi.onNoteExpression` with the
  router's ids, the followed parents and the thru. anton_stats `"ring"` and `"ringIn"`
  `"expressions"` and the rest. Tested in `tests/note_expr_test.c` (ctest, CI: zynthian's own
  helpers on both sides, a round trip, no allocation or lock inside the cycle) and
  `tests/ringexpr_unit_test.cpp`.
- **Detail pages and the long press (API 15, S1b-1; `docs/native-sequencer-plan.md` §8):** a
  page a preset marks `"detail": true` is left out of the page navigation and shown by its
  script (`pages.showDetail(pageId)`, `closeDetail`, `getDetail`, `pages.onDetailChange`) as a
  framed panel over the dimmed current page, as the unit's detail windows (in Anton's window:
  its controls take the touches on the panel and the knobs, a touch outside closes it). The
  page view's `"overlay"` (`null`, or the detail page, the panel's bounds, the cells it covers,
  its control set) and `"detail":true` in the page lists; `ANTON_VIEW_OVERLAY` (arg 1 open, 0
  closed) once per change; while it shows the knobs (`anton_turn_pot`, `anton_switch_pot`,
  the page views' `knobs`) are its controls'; `anton_detail_close` (a back button); a page
  switch, a reload, a state restore and an unload close it. `ANTON_TOUCH_LONG` (Lua's `LONG`):
  a long press for a Custom control's touch callback, `DOWN`, `MOVE`..., `LONG`, `MOVE`...,
  `UP` and no `CLICK` after it; the host decides the hold time (Anton's window and the
  AntonWidget item: 500 ms). Tested in `tests/anton_test.py` (`tests/fixtures/detail`),
  `tests/detail-page.sim` (screenshots), `tests/widget_test.py`.
- **Pushes by control, page switches (API 12):** `anton_switch_control(slot, control, pot,
  down)` is a knob's push to that control's `setSwitchCallback` on any page (a host showing
  every page at once; `anton_switch_pot` reaches the current page's control on the knob);
  `ANTON_EINVAL` for a pot that is not one of its inputs, `ANTON_EREFUSED` without a switch
  callback; the control port's `switchControl SLOT CONTROL POT 0|1` the same.
  `ANTON_VIEW_PAGE_SWITCHED` comes exactly once for each change of a source's current page,
  on screen or not, also when a script switches (`pages.display`, `commands.run("switchPage"`,
  `"switchPageNext"`, `"switchPagePrev")`, which a script in the background now runs on its
  own source), within 100 ms (anton.h, the view events).
- **Mini presets (API 11; docs/mini-plan.md):** a project's mini layout loads as an Electra
  One Mini preset (`"targetDevice":"mini"`, the Mini's own pots: 1-4 the upper row of knobs,
  5-8 the lower, 9-12 the four context buttons, switches only), drawn scaled on the
  firmware's screen and reported in the Mini's 4 x 2 grid: every page view ends with
  `"grid"` (`{"columns":4,"rows":2,"device":"mini"}`, the mk2's 6 x 6) and `"buttons"` (a Mini
  preset's context buttons, row 3; a control there has `"button"` 1-4), `anton_pages` says
  the `"device"`. `anton_source_layout(slot, "auto"|"mk2"|"mini")` before `anton_source_load`
  picks the layout of a project with both (Euclidean, HARP, CARTESIAN; auto: the mk2 one).
  `anton_switch_pot(slot, pot, down)` is a knob's push (the Mini's push encoders and context
  buttons) to the script's `control:setSwitchCallback` (the page view's `hasSwitchCallback`);
  the control port's `potSwitch N 0|1` the same.
- **The port map (API 10; docs/port-map-plan.md):** `anton_source_ports(slot, json)` says per
  source what each of the unit's outputs is - `midi1`, `midi2` (MIDI IO), `usbdev1`, `usbdev2`
  (USB DEV), `usbhost1`, `usbhost2` (USB HOST), `ctrl` - and labels it (at most 10 characters):
  `"to": "chain"` (into `midi_out`, merged), `"port"` (its own JACK port) or `null` (dropped,
  counted in `anton_stats` `sources[].ports.dropped`); the input labels too. A preset device
  sends on its port of every interface at once, so two interfaces of one port to the chain are
  refused (`ANTON_EREFUSED`, the reason in `anton_last_error` and the log) unless `"merge":
  true` (for a preset that addresses the interfaces one by one, as Key Zones). Without a map:
  `jack_out`'s interface family on the port the preset's devices use, else `jack_out`'s port
  (Acid Machine, its device on port 2, with `ANTON_PORT_DIN1`: `midi2` to the chain). The map
  is the host's configuration: not in the state, kept across state restores and reloads of the
  slot. Its own JACK port: M3's `MIDI 1 out`, `MIDI 2 out`, `Port 1 out`, `Port 2 out`, `CTRL out`
  (kept: `midi_out` first, `Port 1 in` the first input), and, new, `usbhost1`, `usbhost2` (what
  goes to USB HOST, nothing plugged in). The labels show where the firmware draws port names:
  overlays whose items are the unit's port names ("Port 1"/"Port 2", "USB DEV 1", "MIDI IO 2",
  "MIDI 1", "USB HOST 1", "CTRL", with "Off"/"All"/"ALL PORT 1" beside them; Acid Machine's PORT
  list) in the page view, value events and on the screen; the USB host ports window and the
  status bar; Lua's `midi.portName` and `midi.portRoute` (Anton extensions, LUA-API.md). Text a
  script draws itself (Key Zones' destination table) keeps the unit's names. The standalone's
  control port has `ports SLOT [JSON]` for the labels (tests/portmap.sim).
- **Stalls:** `anton_stats` `firmware.longestStallMs` is the firmware thread's longest time
  without a chance for its MIDI interrupt (the other sources' clocks wait that long);
  `lastLoadBlockMs` the longest during the last load, unload or restore (2-10 ms for the presets
  in `data/` here: parsing yields to the interrupt, the main chunk and `onReady` run in passes
  of their own).
- **Lua widgets (L3):** a Custom control with a paint callback (the page view's `hasPaint`) is
  recorded, not rasterised: its paint callback runs in its source's context against a
  recording `graphics` backend, and every call becomes an op of a display list in the control's
  logical coordinates (docs/display-list.md: versioned, per-op lengths, ARGB colours
  with the Electra One's named colours as palette indexes, text with the firmware's glyph positions).
  `anton_request_paint` records once; `anton_widget_watch` adds a widget to the visible set, which is
  re-recorded when its values change or its script calls `repaint()`, at most `widget_rate`
  (30) times a second; each frame is published with a generation and a `ANTON_VIEW_FRAME_READY`
  event, and read with `anton_widget_frame` (no copy). A frame of more than `widget_op_cap` (4096)
  drawing calls is one 1x bitmap from the firmware's own renderer. Touches and knobs go to the
  control's callbacks: `anton_touch_control` (DOWN, MOVE, UP, CLICK, DOUBLECLICK, and LONG for
  a long press, in logical coordinates), `anton_pot_control` (`ANTON_POT_CHANGE`: the callback's delta as is; `ANTON_POT_TURN`:
  knob steps of 1/64 turn scaled as the unit's knob, 3 a detent of a 24-detent encoder; the
  scale is in the header's "Knob steps"); the page view's `hasPotCallback` and
  `hasTouchCallback` say which a control takes.
- **Paint purity (API 5):** recording holds only for paint callbacks that just draw (only
  watched widgets are re-recorded; a replay at another size runs no Lua). `anton_options.
  paint_purity` (`ANTON_PAINT_PURITY_WARN`, the default; `_REFUSE`; `_OFF`): a Lua call with a
  side effect made while a paint callback runs (in the recorder and on the firmware's screen
  alike) is logged as a `ANTON_LOG_WARNING` line, once per control and API and then a count at
  most every 10 s, naming the slot, the control, the API and the Lua line, and counted in
  `anton_stats` `widgets.impure` (`total`, `byApi`, `byControl`); refuse also skips the call (nil
  to the script; not a Lua error, which would cut the paint short). The calls covered are
  listed in the header. The presets in `data/` make none (docs/zynthian-inprocess-plan.md §15).
- **Native modulation (API 9; docs/modulation.md):** a preset can leave its LFOs, envelopes
  and step sequences to the firmware's modulation engine (`modulation.lfo{...}`, an Anton
  extension: LUA-API.md "Anton extensions"), sampled at 1 kHz without Lua, each driving a pipe
  (the lanes: every sample, `lane_rate` still throttles the table), a parameter's MIDI out
  (only on change, at most 200 a second by default) or a Lua function at a low rate; synced
  ones follow the JACK transport phase-locked. `anton_stats` `modulation`; `anton_lanes`
  `timing` (the samples' intervals and stamps since the last call, before the throttle) and
  `declared` (the range a modulation declares for its lane, the lane's `range` from the
  start). Five modulation presets ship with the library (`presets/Automation`: Basic LFO,
  Dual LFO, Envelope, Steps, Random; presets/README.md) and two note sequencers
  (`presets/Sequencer`: Step Seq, Euclid Drums), each with an Electra One Mini layout too
  (`anton_source_layout(slot, "mini")`: 4 x 2 pages, knob pushes, context buttons). The
  timer interrupts (the clock, MIDI in, the engine) preempt a preset's Lua, its collector and
  its parse, as on the unit.
- **No python3, no child processes:** a load's and a state restore's files are checked and
  written in-process (`host/linux/presetfiles.cpp`, the C++ port of `tools/load_preset.py`,
  `tools/eproj_convert.py` and `tools/state_tool.py restore`; JSON as Python's `json` reads
  and writes it, `host/linux/pyjson.cpp`), byte for byte what the tools write
  (`tests/presetfiles_test.py`). Euclidean's files take about 6 ms (the tool took 50 ms).
  `anton_options.tools_dir` is ignored; the Python tools stay for the command line. build/anton
  (`--load`, the control port's `load` and `state set`) uses the same code.

```sh
tests/anton_test.py                                   # the harness (data/ presets)
tests/anton_test.py --jack                            # also JACK: clients, MIDI, transport
tests/anton_test.py --lib build-asan/libanton.so # ASan + UBSan (cmake -DSANITIZE=ON)
tests/anton_test.py --lib build-tsan/libanton.so # TSan (cmake -DSANITIZE_THREAD=ON)
tests/fuzz_replay.sh                                       # the fuzz regressions (build-asan)
```

**Fuzzing** (docs/fuzzing.md): libFuzzer harnesses for the library's untrusted inputs (the
preset and state staging, the firmware's preset parser and Lua load, a source's MIDI input,
the SysEx API, the C API, the display-list replayers), built with clang in their own directory
(`cmake -S . -B build-fuzz -G Ninja -DFUZZ=ON -DCMAKE_C_COMPILER=clang
-DCMAKE_CXX_COMPILER=clang++`), seeded by `tests/fuzz/seeds.sh`, run by `tests/fuzz/run.sh
TARGET SECONDS JOBS`; the inputs of the bugs they found are replayed by `tests/fuzz_replay.sh`
in the normal builds (`build/fuzz_replay`). The long fuzz runs are CI's ("Long runs" below),
not a local step.

The widgets are drawn by the `AntonWidget` QML module (`build/qml/AntonWidget`, a
`QQuickPaintedItem` in C++, public Qt API only, built against Qt 6.12 with `-DWIDGET=ON`, the
default when Qt 6.12 Quick is there; it links neither the library nor Lua) or, where it cannot
be loaded, by the Python replayer (`zynlibs/anton/anton_widget.py`: `decode`,
`to_json`, `render` into a QImage with PySide6's QPainter):

```qml
import AntonWidget        // engine.addImportPath(".../build/qml")
AntonWidget {
    frame: widgetFrame      // the bytes of anton_widget_frame (a QByteArray), replayed at the
                            // item's size and device pixel ratio
    theme: { "16": "transparent", "3": Theme.accent }   // palette index -> colour
    onTouched: (event, x, y, id) => engine.touchControl(slot, control, event, x, y, id)
}
```

```sh
tests/widget_test.py                    # the item and the Python replayer against the
                                        # emulator's hi-res frames (tests/build/widgets/)
tests/widget_test.py --python VENV/bin/python   # also the module under a PySide6 wheel
```

A sanitizer build of the library needs its runtime loaded before Python: the harness runs
itself again with `LD_PRELOAD` (and `tests/anton-tsan.supp`: pipewire-jack is not
instrumented). With `--jack` it uses `build/jacktest` (tests/tools/jacktest.c, built when
missing) as the other end and as the timebase master. The standalone `anton` is a front end
over the same core (`host/core/runtime.cpp`: the firmware thread; window, control port and
command line in `host/linux`, `host/qt`). `-DLIBRARY=OFF` builds without the library. The
standalone links with `--wrap=malloc,…` (its RAM model); the wrappers have default visibility
and are exported, which musl's link needs (there the linker wraps the shared libraries'
unversioned `malloc` references too): checked with Alpine 3.22 in a container.

## The LV2 plugin (anton.lv2)

Anton's presets as an LV2 plugin (docs/lv2-plugin-plan.md, P1 built, P2's writer built, P3's outputs built): libanton in the host's
process, an instance a source slot, its MIDI through the library's host-I/O backend
(`include/anton_hostio.h`) instead of a JACK client. Built with the rest when the LV2 headers
are there (`lv2`; `-DLV2=OFF` leaves it out) into `build/anton.lv2/`: `anton.so`, its own
copy of `libanton.so.1` (found by the RPATH `$ORIGIN`), `manifest.ttl`, `anton.ttl`,
`presets.ttl` and the shipped presets (`tools/make_lv2_presets.py` makes the manifest and the
banks from `presets/`; the banks with their labels in `manifest.ttl` too, where zynthian reads
them), and zynthian's widget (`plugins/lv2/widget/zynthian_widget_anton.py` with
`zynlibs/anton/anton_shm.py` and `anton_grid.py` beside it, which it loads first; its
`zyngui:widget` statements merged into `manifest.ttl`). `cmake --install build --prefix /usr`
installs the bundle to `ANTON_LV2_DIR` (default `lib/lv2/anton.lv2`); the Arch and Alpine
packages carry it (`packaging/`). To try it without installing:
`LV2_PATH=$PWD/build/lv2path:/usr/lib/lv2` (`tests/lv2plugin_test.py` makes `build/lv2path`,
a directory with only the bundle in it), e.g. `jalv -n anton urn:anton:lv2` and at its prompt
`preset urn:anton:preset:sequencer:step_seq`.

- **Plugin** `urn:anton:lv2` ("Anton", a MIDI plugin): port 0 `midi_in` (atom MIDI, and
  `time:Position`, which jalv writes into it at each transport change), port 1 `midi_out`
  (atom MIDI), port 2 `latency` (reports 0: the steps are made ahead, in the engine), port 3
  `shm_slot` (an output: the slot of the instance's UI state files, -1 until they are ready),
  ports 4-7 `lane_1` .. `lane_4` (CV outputs) and 8-11 `lane_1_value` .. `lane_4_value`
  (output control ports): the modulation outputs below. No audio, no control ports for a
  preset's controls (they are not ports: the UI goes through shared memory).
- **Modulation outputs** (P3, docs/lv2-plugin-plan.md §12): a preset's modulation target
  `{output = N}` (firmware-mk1/LUA-API.md) feeds lane N: its CV output every frame, its
  control output the value at the block's last frame (hosts without CV). Lanes 1-2 are
  bipolar (-1..1), 3-4 unipolar (0..1), fixed in the TTL. The plugin reads the lanes made
  ahead by the engine (the lane lookahead) with its own lane reader in `run()` (real-time
  safe), places each sample at its frame on the host-I/O cycle's clock and interpolates
  linearly: within 2e-5 of an LFO's formula at every frame in `build/lv2_harness`. The shipped
  Automation presets feed them (Basic LFO, Random: 1; Dual LFO: 1, 2; Envelope, Steps: 3).
  Outside the plugin (no host-I/O port on the slot) an output target is inert: no `outN` lane
  in-process (a modulation with only output targets gets one lane named after its output).
  Which lanes a preset feeds and their names: the shared memory's `LANES` section. The ports
  are never in a preset or the state. At most four instances in a process get a lane reader
  (the library's four opened readers); the others' outputs stay 0.
- **Presets and banks:** `urn:anton:bank:automation` and `urn:anton:bank:sequencer`, a preset
  per shipped preset (`urn:anton:preset:sequencer:step_seq`, ...), as fm1player's. A preset's
  state is only `<urn:anton:lv2#preset>`, its path in the bundle's `presets/`. A new instance
  without state plays Step Seq.
- **State:** `<urn:anton:lv2#state>` the slot's electra-state JSON (`anton_state_get` and
  `anton_state_set`: the preset, its script, values and data), `<urn:anton:lv2#preset>` the
  shipped preset it came from, `<urn:anton:lv2#jack_out>` the port the output carries
  (`ANTON_PORT_*`, default Port 1: what a JACK client's `midi_out` carries).
- **Its own libanton:** `anton.so` loads the bundle's `libanton.so.1` (DT_RPATH `$ORIGIN`,
  before `LD_LIBRARY_PATH` and the system's), so a system with another anton-ctrl's
  `/usr/lib/libanton.so.1` (another API) does not change the plugin: the bundle's library is
  the one the plugin was built with. Every Anton instance in a host process loads the same
  bundle, so the same library and one runtime. zynthian's in-process engine (Python, ctypes on
  the system's `libanton.so.1`, in zynthian-ui) and the plugin (in jalv, the bundle's copy) are
  two libraries in two processes, so two runtimes, and that is fine: they share nothing but the
  shm files' protocol. (A process that had the system's `libanton.so.1` loaded before the
  plugin would get that one for the plugin too: the loader matches the soname first. jalv
  does not load it.)
- **One runtime per process:** created at the first `activate()` or state restore (a host's
  scan, which only instantiates, boots nothing), never destroyed by an instance (it ends with
  the process). Its directory is the process's own (`$XDG_RUNTIME_DIR/anton-PID`, else
  `/tmp/anton-UID-PID`), removed at exit; nothing an instance keeps lives there. Each instance
  takes a free slot (up to 16, the firmware's limit) and gives it back at cleanup: Carla or
  Ardour run several in one process, jalv (zynthian) one per process.
- **Real time:** `run()` calls only `anton_hostio_cycle` (lock-free rings, no allocation),
  `anton_lane_reader_try_read` and `anton_lane_info` (lock-free, no allocation);
  loads and state go through `activate()`, the state interface and `cleanup()`.
- **Live only, no freewheel:** the firmware runs on wall-clock time, so an offline export or a
  freewheeling host (cycles faster than real time) does not play right (`lv2:isLive`).
  `time:speed` other than 0 or 1 is rolling at the nominal rate; instances of one host may run
  on parallel threads (Ardour, Carla's patchbay).
- **Timing:** the pattern notes on the host's grid (within a frame, measured: none off at
  128, 256, 1000 and 1024 frames in jalv and Carla against a JACK timebase master, and at
  varying block lengths in `build/lv2_harness`); the roll's first steps a period late (LV2 has
  no "starting" state: the plugin hears of the roll in its first cycle).

- **The UI's state in shared memory** (`docs/lv2-shm-protocol.md`, protocol 1; P2): each
  instance publishes its slot's page list, page views, value events and Lua widget frames in
  `/dev/shm/anton_<pid>_<slot>` and takes commands from UIs through
  `/dev/shm/anton_<pid>_<slot>.cmd` (made at `activate()` or a state restore, removed at
  cleanup and exit; the files of processes gone are swept at instantiate).
  `zynlibs/anton/anton_shm.py` reads them, `plugins/lv2/widget/zynthian_widget_anton.py` is
  the uniwidgets widget. One publisher thread per process (`plugins/lv2/shm_publisher.cpp`,
  not real-time, never `run()`) reads the runtime's value and view rings, publishes at most
  every 20 ms per section, and executes the commands (every call queued, timeout 0). A change
  generation per page (`PAGE_GENS`) and live views of the pages a UI watches
  (its `watch_pages`, `PAGE_VIEWS`), all page views made by a view worker thread so the
  publisher never waits for one. `ANTON_SHM_DIR` moves the files (tests); `ANTON_SHM_STATS=1`
  logs the worker's page views, queue depth and bursts.

```sh
tests/hostio_test.py                # the host-I/O backend from Python, no JACK: the grid at
                                    # 64-1024 and varying blocks, state, two slots, MIDI in
tests/lv2plugin_test.py             # the bundle: build/lv2_harness (a minimal host, no JACK), lv2lint
tests/lv2plugin_test.py --jack      # jalv and Carla on a JACK server (a VM: "A kept VM" below)
tests/lv2shm_test.py                # the UI state from another process: build/lv2_harness --serve
                                    # (attach, values, commands, the detail, frames, two instances)
tests/lv2shm_test.py --jack         # the same from jalv and Carla (a JACK server)
tests/lv2shm_pages_test.py          # the page views (tests/shm_pages_reader.py, the harness): PAGE_GENS,
                                    # the watch set, PAGE_VIEWS, the worker, a load's burst
tests/shm_reader_test.py --writer real  # the reader's tests on the plugin's writer
                                    # (build/libanton_shm_writer.so)
ANTON_WIDGET_REAL=harness tests/anton_widget_test.py RealPlugin  # the widget on the plugin
                                    # (uniwidgets 0.8 on PYTHONPATH; or a jalv's pid)
tests/lv2cv_test.py                 # the modulation outputs: build/lv2_harness --cv (a test preset),
                                    # every frame against the LFOs' formulas, :set{} and :stop(),
                                    # the control outputs, LANES, the state
tests/output_targets_test.py        # {output = N} with a host-I/O port (the lanes outN) and
                                    # without (inert; an output-only modulation's own lane)
tests/lv2cv_test.py --jack          # jalv with Basic LFO, the CV ports recorded from JACK
                                    # (tests/tools/jackcv.c): signal-type CV, the sine
tests/lv2bundle_test.py             # cmake --install into a temporary prefix: the files, the
                                    # widget, RPATH $ORIGIN (the bundle's libanton mapped), the
                                    # bank labels by lilv from the manifests alone, the harness
ctest --test-dir build              # these (no JACK) and anton_test, grid_fixtures_test,
                                    # shm_reader_test, tools/rename_gate.py; 77 is a skip
```

`ANTON_LV2_STATS=PATH` makes each instance write `anton_stats` to `PATH.SLOT` at its cleanup
(the tests' look inside a host's process).

## Cards and tests

```sh
tools/mkcard.sh /tmp/card           # a card with the compat presets in slots 1-4 (compat in slot 1)
build/anton --headless --card /tmp/card
tests/run.sh                        # every tests/*.sim on a fresh card: PASS/FAIL
ANTON=build-asan/anton tests/run.sh
tests/alsa.sh                       # over the real ALSA sequencer, with electraone-cli
tests/realworld.sh                  # community presets in data/ (skipped without them)
tests/pipes.sh                      # data pipes from a pinned preset (--pin), one process
tests/engine_test.py                # as a zynthian engine: --instance, ready, lanes, state
tests/jack_test.py                  # the JACK MIDI client and JACK transport (needs a server)
tests/anton_test.py                 # libanton.so through its Python wrapper (above)
tests/modulation_test.py --jack     # the modulation engine through the library (docs/modulation.md)
tests/modulation_bench.py --jack    # a modulation's lane, its timestamped samples and CC: rate, jitter, steps (Lua vs engine)
tests/presets_test.py --jack        # the shipped presets (presets/README.md), each layout, through the library
tests/grid_fixtures_test.py         # zynthian's Grid test presets and the shipped presets' recorded page views
tests/fuzz_replay.sh                # the fuzz harnesses' regression inputs (docs/fuzzing.md)
tests/presetfiles_test.sh           # the core's preset and state files against the Python
                                    # tools', byte for byte (every preset in data/; build/presetfiles)
tests/timing.sh                     # MIDI clock jitter and CC latency during page switches
                                    # (ALSA; tests/tools/seqtiming.c stamps each event)
EXTRA_OPTIONS="--hires 2" tests/run.sh   # the same with the hi-res display running
tools/vm-test.sh                    # the quick set in a throwaway zynthian VM, Arch by default
                                    # (--distro nura: musl; local: "Testing in a VM" below)
```

A `.sim` script holds control-port commands, `wait MS` and expectations
(`expect pixel X Y RRGGBB [TOL]`, `expect screenshot NAME [TOL]`, `expect log REGEX`,
`expect reply CMD = REGEX`, `expect CABLE HEX`); see `tools/anton_sim.py`.
`SIM_UPDATE=1 tests/run.sh tests/screens.sim` writes the reference screenshots again.
On a build without Qt 6 a script that needs `--hires` (`tests/hires.sim`) is reported as
SKIP; when every script was skipped, `tests/run.sh` exits with 77.

### CI

[![CI](https://github.com/hjanetzek/anton-ctrl/actions/workflows/ci.yml/badge.svg)](https://github.com/hjanetzek/anton-ctrl/actions/workflows/ci.yml)

`.github/workflows/ci.yml` runs on every push and pull request, in containers:

- **arch** (Arch Linux: current GCC, Qt 6.12, PySide6, jack2): the full build; `tests/run.sh`
  (the window's scripts on Qt's offscreen platform), `pipes.sh`, `engine_test.py`,
  `jack_test.py` and `anton_test.py --jack` against `jackd -d dummy`, `widget_test.py`,
  `presetfiles_test.sh`, `fuzz_replay.sh`, `lv2_test.py`, `grid_fixtures_test.py`,
  `hostio_test.py`, `timing_rt_test`, `note_ring_test`, `note_ring_in_test`, `mpe_test.py`, `lv2plugin_test.py` (the plugin's harness and lv2lint), `lv2shm_test.py`,
  `lv2shm_pages_test.py` and `shm_reader_test.py --writer real` (the plugin's UI state),
  `locale_test.py` (the library and the plugin under de_DE.UTF-8, generated in the job),
  `tools/rename_gate.py`, `tools/make_mpe_fixtures.py --check`.
- **asan** (Arch, `-DSANITIZE=ON`): `anton_test.py --lib build-asan/libanton.so` and
  `fuzz_replay.sh` under ASan + UBSan.
- **alpine** (musl, `-DHIRES=OFF`): the headless build, the library and the LV2 plugin;
  `anton_test.py`, `grid_fixtures_test.py`, `hostio_test.py`, `timing_rt_test`, `note_ring_test`, `note_ring_in_test`, `mpe_test.py` (without the
  allocation and lock counts: glibc's), `lv2plugin_test.py` (no lv2lint),
  `lv2shm_test.py`, `lv2shm_pages_test.py`, `shm_reader_test.py --writer real`,
  `presetfiles_test.sh`, `fuzz_replay.sh`, `pipes.sh`, `tests/run.sh` (the window's and
  `--hires` scripts SKIP).

The VM run (below, `tools/vm-test.sh`) is local, not part of CI: it runs the suites on the
system zynthian runs (Arch's packages and the arch-builds package by default; with
`--distro nura` JACK, Qt and PySide6 on musl, which the `alpine` job has not).

data/ is not in the repository, so CI runs without the community presets. Two presets of our
own stand in for them (`tests/fixtures/lanelfo`, LANE LFO: a Lua LFO on a lane, two pages,
persisted data, for Send LFO; `tests/fixtures/stepgrid`, STEP GRID: a Lua widget step grid with
touch and knob callbacks, played on the transport, four pages, a persisted pattern bank, for
Euclidean 1.2; their layouts made by `tools/make_ci_fixtures.py`). The checks of Anton's own
code that used Send LFO and Euclidean run on them always (`anton_test.py`'s lanes, page views,
values, state round trips, two sources, Lua widgets, paint purity, the join, the load block,
log levels, no python3 and the quiet child; `widget_test.py`'s step grid frames, unknown op,
theme and click; `engine_test.py`'s round trips), and on the community presets as well where
data/ has them, so a local run keeps exercising the real ones. What stays data/-only and prints
a SKIP line in CI: Send LFO and Euclidean themselves beside our fixtures, Euclidean's own groups
and impure-call count, HARP's two layouts, Acid Machine's and Key Zones' port maps, and
`presetfiles_test.py`'s data/ presets (it checks the fixtures and presets/). Not in CI:
`alsa.sh`, `timing.sh` and `engine_test.py`'s ALSA part (no sequencer in a container),
`realworld.sh` (data/ only). Fuzzing, TSan and the repeated runs of the timing-sensitive suites
are the long runs' (below), not every push's.

### Long runs (fuzzing, stress, TSan)

`.github/workflows/long.yml` holds what takes too long for every push. Nothing of it runs
locally by default (`tests/fuzz/run.sh` and `tests/stress.sh` stay for running by hand); start it
on GitHub:

- **the label `long-ci` on a pull request to main**: adding it starts a run, and every push to
  the pull request runs it again while the label is on (a newer push cancels the older run);
- **by hand**: Actions → Long runs → Run workflow, or
  `gh workflow run long.yml --ref BRANCH -f fuzz_seconds=1800 -f stress_repeats=20`;
- **weekly** (Monday 03:17 UTC, on main): the fuzz targets only, 20 minutes each, which grows
  the corpora every pull request's run starts from.

| input (workflow_dispatch) | default | |
| --- | --- | --- |
| `fuzz_seconds` | 900 | per target (at most 5 h: a job has 6); 0: no fuzzing |
| `fuzz_targets` | all six | of `staging load midi sysexapi api display` |
| `fuzz_jobs` | 2 | libFuzzer processes per target (a runner: 4 CPUs, 16 GB) |
| `stress_repeats` | 10 | runs of each stress suite; 0: none |
| `stress_suites` | all five | of `anton modulation pattern presets run` |
| `loaded` | on | each suite also with stress-ng busy on every CPU |
| `tsan_repeats` | 2 | runs of each library suite under TSan; 0: none |

The label and the schedule take the defaults (the `env` block at the top of the workflow).
The jobs, in parallel:

- **fuzz** (one per target; Arch, clang, `-DFUZZ=ON`): seeded by `tests/fuzz/seeds.sh` from our
  fixtures and presets (no data/; `fuzz_api` loads `tests/fixtures/stepgrid`, Step Seq and
  `tests/fixtures/lanelfo` where data/'s Euclidean, CARTESIAN and Send LFO are missing), the
  corpus restored from the Actions cache (`fuzz-corpus-TARGET-*`: the pull request's own
  newest, else main's), `tests/fuzz/run.sh TARGET SECONDS JOBS`, the corpus minimized
  (`merge.sh`) and saved again. A crash, leak, timeout or out-of-memory fails the job: the
  summary lists each input with the sanitizer's `SUMMARY` line and the commands to reproduce
  it, the inputs and logs are the artifact `fuzz-findings-TARGET` (docs/fuzzing.md "Findings
  from CI").
- **stress** (one per suite and load; the `arch` job's container, the JACK server at 256
  frames rather than 1024: `pattern_test.py --jack`'s All Notes Off check, an off within
  100 ms, fails every time at 1024-frame periods, a known open item):
  `anton_test.py --jack`, `modulation_test.py --jack`, `pattern_test.py --jack`,
  `presets_test.py --jack` and `tests/run.sh`, each `stress_repeats` times through
  `tests/stress.sh`, which runs them all to the end and writes a pass count and a table of the
  failed checks (numbers folded, so one flaky gap is one row) with how often and in which runs
  to the job summary; the runs' logs are the artifact `stress-SUITE-LOAD` when one failed. A
  failure of an idle suite fails the run; the loaded ones (stress-ng) report their counts but
  do not fail it (they are for the margins).
- **tsan** (`-DSANITIZE_THREAD=ON`, `build-tsan/libanton.so`): the four library suites with
  `--jack`, `tsan_repeats` times each, libtsan preloaded with `tests/anton-tsan.supp`; a race ends a run with its
  `SUMMARY: ThreadSanitizer` line, counted like a failed check. A race, a crash or a timeout
  fails the job; the timing checks' failures (TSan is too slow for their bounds) are listed in
  the summary only (the logs are the artifact `tsan-logs`).

Not in the long runs: `tests/timing.sh` (and `alsa.sh`): they need the ALSA sequencer
(`/dev/snd/seq`), which GitHub's runners' containers do not have.

`tests/stress.sh` by hand: `tests/stress.sh -n 20 pattern -- tests/pattern_test.py --jack`
(output and summary in `tests/build/stress/`).

**Packages (nura-builds, arch-builds):** a push to `testing` or `main` whose tests pass
dispatches hjanetzek/nura-builds (Alpine: `packaging/alpine/APKBUILD`, secret
`ZYNTHIAN_NURA_DISPATCH_TOKEN`) and hjanetzek/arch-builds (Arch Linux / ALARM:
`packaging/arch/PKGBUILD`, secret `ZYNTHIAN_ARCH_DISPATCH_TOKEN`) with
`tools/nura-dispatch.sh` (`BUILDS_REPO` picks the repository) and waits for their runs:
`testing` builds the anton-ctrl-testing packages (a newer push cancels the older build);
`main` the release, a new version per commit. When both release builds succeed, the branch
`packaged` is moved to the commit.

```sh
tools/anton_walk.py /tmp/walk     # every page, control set and a few detail views of the
                                    # compat presets: screenshots, contact sheets, index.md
tools/anton_walk.py /tmp/walk --hires 3   # also a hi-res screenshot of each, and its sheet
tools/make_gallery.py               # the widget gallery: tests/fixtures/gallery/*.epr (every
                                    # control type, variant and state; tests/gallery.sim)
tools/anton_walk.py /tmp/gallery --gallery --epr tests/fixtures/gallery/gallery-pads.epr
                                    # a gallery preset at 1x, 2x and 3x: three contact sheets
tools/hires_compare.py data/euclidean3.svg /tmp/hi.png --scale 2 --out /tmp/cmp
                                    # the hi-res frame against the web editor's SVG preview
```

### Testing in a VM (Arch by default, Nura for musl)

`tools/vm-test.sh` runs the suites in a throwaway QEMU VM of zynthian (x86_64 under KVM) made
with zynthian-ui's VM tools. **Arch is the default**: an overlay of arch-builds' zynthian base
(glibc, Arch's Qt 6.12, PySide6 and Python, the arch-builds repository with our package).
**Nura is second** (`--distro nura`: postmarketOS on Alpine edge, musl, the Alpine packages as on
the devices), checked before releases; until Alpine edge's libxml2 soname transition is through
for Nura's packages (2026-12), the Nura VM can't install the build dependencies (`apk add` stops
on libxml2, and the script says so). It is local: it needs zynthian-ui's tools and the distro's
base VM on this machine (Arch: `$ZYN_VM_BASE/arch-zynthian/arch-zynthian-current`, made by
arch-builds' `tools/vm.sh`; Nura: `$ZYN_VM_BASE/base/base-current`; zynthian-ui's
`docs/qemu-testing.md` and `docs/test-vm.md`) and only calls zynthian-ui's scripts.

```sh
tools/vm-test.sh                      # Arch: build this tree in the VM, run the quick set
tools/vm-test.sh anton-jack modulation   # only these suites
tools/vm-test.sh --pkg                # the published anton-ctrl package (pacman, arch-builds):
                                      # the library suites against /usr/lib/libanton.so.1
tools/vm-test.sh --build --pkg        # both in one VM
tools/vm-test.sh --pkg ./anton-ctrl-0.1.0.r...-1-x86_64.pkg.tar.zst   # a local package (pacman -U)
tools/local-pkg.sh [REV]              # make such a package of a local commit (unreleased work,
                                      # e.g. for zynthian tests; build/pkg/, generic CPU flags)
tools/vm-test.sh --all                # every suite (default: the quick set, see below)
tools/vm-test.sh --data               # data/ synced too (local runs only)
tools/vm-test.sh --keep               # leave the VM for debugging (it says how to remove it)
tools/vm-test.sh --distro nura        # the same on Nura (musl); --pkg: apk from nura-builds,
                                      # --pkg ./x.apk: apk add --allow-untrusted
```

`--apk` and `--apk-tests` are the older names of `--pkg` and `--pkg-tests` (`apk-SUITE` of
`pkg-SUITE`); they work on both distros.

What it does: `vm_new.sh --distro D -c 4 -m 4G anton-vmtest-D-PID` (a copy-on-write overlay of
the base, a unique name, 4 vCPUs and 4 GB; `-c N` for others; the SSH port from the VM's
`vm.env`, picked free at the creation, never a fixed one), zynthian-ui's `test_vm.sh -d DIR setup`
on it (the kiosk off, and a private jackd: jack2 unpacked to `/opt/jack`, since it conflicts with
pipewire-jack, with the `/usr/local/bin/jackd` wrapper; Arch: the test dependencies are in the
base already, and jack2's libjack is used only by who sources `/opt/jack/env.sh`; Nura: Alpine's
`jack`, its libjack first in musl's library path), then the build dependencies: on Arch
`packaging/arch/PKGBUILD`'s depends and makedepends with the test tools (PySide6, Qt SVG and
Quick, bc, rsync, git, ccache; `pacman -Sy`, then `pacman -S` of the missing ones), on Nura
`apk add` of `packaging/alpine/APKBUILD`'s makedepends and the test tools. Then an rsync of the
tree (no `.git`, no build directories, no data/ without `--data`), `cmake -G Ninja` (HIRES, the
window and AntonWidget on when Qt Quick is there: both bases have Qt 6.12; through a ccache
shared by the VMs of a distro, `build-vm/ccache-arch` or `build-vm/ccache-nura` here since the
compilers differ, synced in before and back after, `--no-ccache` without), then the suites in
one SSH session on a private `jackd --no-realtime -n anton_vmtest -d dummy -r48000 -p256`
(`JACK_DEFAULT_SERVER`, `/opt/jack/env.sh` sourced where there is one; the driver's values
attached: musl's getopt misparses `-r 48000 -p 256`), with Qt on `offscreen`. The logs go to
`build-vm/NAME/` (each suite's, jackd's, `results.txt`, the tests' work files, `vm-info.txt`).
The VM is removed at the end, also on a failure or Ctrl-C, unless `--keep`.

The suites (`-h` lists them): `run` (tests/run.sh), `anton`, `anton-jack`, `modulation`,
`pattern`, `presets` (the last three with `--jack`), `timing` (build/timing_rt_test and
tests/timing_test.py --jack --compare: midi.at and the modulation's CCs at their frames, against
the output timer), `mpe` (tests/mpe_jack_test.py --jack: MPE in and out through JACK clients, the
presets' MPE on the frame grid, Surge XT's LV2 under jalv as the synth where the image has it),
`widget`, `presetfiles`, `fuzz`,
`engine`, `jack`, `grid`. The default is the quick set, all but `run`, `presetfiles` and `fuzz`
(CI runs those on every push); `--all` runs every suite. With `--pkg`: `pkg-anton`,
`pkg-anton-jack`, `pkg-modulation`, `pkg-pattern`, `pkg-presets`, `pkg-grid` with `--lib
/usr/lib/libanton.so.1` (and `ANTON_LIB`), and `pkg-widget-lib` (`widget_test.py --plugin-only`
on the package's `/usr/lib/zynthian/qml/AntonWidget`; the frame comparisons need `build/anton
--hires`, which the package doesn't ship). They run with the tests of the package's own commit:
both builders put the commit's UTC time into the version (arch-builds `0.1.0.r20261215164711-1`,
nura-builds `0.1.0_git20261214172957-r0`); `git fetch` when the package is newer than the clone;
`--pkg-tests REF|tree` for others. The tree's tests may need newer API than the package has
(`anton_read_lane_samples` before API 13), and a test the commit doesn't have yet is a SKIP.

**A kept VM for JACK work (`anton-dev`).** JACK and audio tests don't run on the development
machine (its PipeWire is the owner's working setup, and other JACK clients there, zynthian's
zynseq as the timebase master or starting, stopping and relocating the transport, move the
notes the tests time): they go into a VM kept for that, `anton-dev` (Arch, made by
`tools/vm-test.sh --keep --name anton-dev pattern`, which also builds this tree in it at
`~/anton-ctrl/build`). It is stopped while not in use and made again from the current base when
the base image is refreshed (`vm_new.sh rm anton-dev`, then the command above). Its SSH port:
`vm_new.sh port anton-dev` (`$ZYNTHIAN_UI_DIR/tools/vm_new.sh`): `vm_new.sh ssh anton-dev` logs
in, `vm_new.sh start|stop anton-dev` starts and stops it, `vm_new.sh rm anton-dev` removes it. Sync the tree and rebuild
incrementally (vm-test.sh's excludes):

```sh
ssh="ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -p $($ZYNTHIAN_UI_DIR/tools/vm_new.sh port anton-dev)"
rsync -a -e "$ssh" --exclude=/.git --exclude='/build/' --exclude='/build-*/' \
    --exclude=/tests/build/ --exclude=__pycache__ --exclude=/data ./ user@127.0.0.1:anton-ctrl/
$ssh user@127.0.0.1 'cmake --build anton-ctrl/build'
```

A JACK test on the VM's private jackd2 at a given period (`-p1024` here), in one SSH session
(the VM's logind ends a session's processes with it):

```sh
$ssh user@127.0.0.1 'sudo prlimit --pid $$ --memlock=unlimited:unlimited; . /opt/jack/env.sh
    /usr/local/bin/jackd --no-realtime -n dev -d dummy -r48000 -p1024 > /tmp/jackd.log 2>&1 &
    sleep 2; cd anton-ctrl && JACK_DEFAULT_SERVER=dev QT_QPA_PLATFORM=offscreen \
    tests/pattern_test.py --jack; kill %1'
```

(`PATTERN_DUMP=FILE` has `pattern_test.py` append each master's raw output, the events and the
transport every cycle, to FILE.)

Two settings of the VM are not the devices': the suites run with an unlimited memlock limit
(Arch's VM has that already; `--memlock-default` keeps Nura's 8 MB: jackd2's libjack then prints
"Cannot lock down ... memory area" on stderr, which `anton_test.py`'s quiet-library check counts;
the devices use pipewire-jack), and the JACK server is jackd2 from `/opt/jack`, whose clock is
CLOCK_MONOTONIC_RAW, not CLOCK_MONOTONIC (in a VM a second apart minutes after the boot; see
`anton_read_lane_samples` in `include/anton.h`).

Measured on Arch 2026-12-15 (base arch-zynthian-20261215-4: glibc 2.44, GCC 16.2, Qt 6.12.1,
PySide6 6.12.1, Python 3.14, jackd2 1.9.22; 4 vCPUs): the quick set on the tree 755 s in all (the
VM and setup 28 s, packages 2 s, the build with a cold ccache 2 min, the suites 10 min), every
suite passed (the SKIP lines: data/ only); `--pkg` with the published 0.1.0.r20261215195227-1 and
the tests of its commit (6d7fe79) 555 s, its 7 library suites passed. `--distro nura` stops at
`apk add` after 46 s (libxml2, see above).

On Nura, measured 2026-12-14 (base zynthian-base-20261213-2: Nura edge, musl, Qt 6.12.1, PySide6 6.12.1,
Python 3.14, jackd2 1.9.22; 2 vCPUs, `--build --apk`): 1145 s in all (the VM, setup and
packages 1.5 min, the build 3.5 min, the suites 14 min). Every suite passed on the tree except
`run`; the published package (0.1.0_git20261214172957, e9a6052) passed its library suites,
`pattern` skipped (not at that commit). Found and fixed: modulation_test's frame-time checks
assumed JACK's clock was CLOCK_MONOTONIC (jackd2's is the raw one; the library mapped right).
Open (TODO): two timing-sensitive sims in the 2-vCPU VM. `tests/patterns.sim` failed in 3 of 5
full `tests/run.sh` runs (alone 6 of 6 passed): the pattern's step on the clock's 18th pulse
not played when the Stop comes 10 ms later; `tests/mk2api.sim` once: a `midi.at` note 400 ms
ahead had already arrived when the script checked that it had not.

## Loading presets

At start-up, checked before the firmware boots (a file that is not a preset stops the start
with the reason). Each `--load` takes an `.epr` (with the `.lua` of the same name beside it,
or `--lua FILE`) or an editor project `.eproj`; `--slot N` (1-72, bank 1 slot 1 = 1) places
the `--load` before it, otherwise the next slot after the previous one. The last one loaded
is the slot the firmware boots into:

```sh
build/anton --card /tmp/card --load "data/Euclidean 1.2.eproj" \
    --load "data/CARTESIAN 1.0.eproj" --slot 2 \
    --load tests/fixtures/events/events.epr --slot 12
```

At run time, over the control port, with no MIDI upload: written into the card, checked, and
switched to.

```sh
tools/anton_remote.py load "data/Send LFO.eproj" 3
```

`build/anton` does the work of `tools/load_preset.py` in-process (no python3 at run time);
the tool stays for the command line (`tools/load_preset.py FILE --card DIR --slot N`), and
`build/presetfiles load FILE --card DIR --slot N` runs the C++ side the same way.

An upload that is not whole JSON (`01 01`, or a staged File Transfer commit) is refused with a
NACK, so the editor or electraone-cli reports an error, and the slot keeps what it had. The log
says why (`logsearch "not valid JSON"`).

## Presets from the web editor

The firmware reads a preset (`.epr`) and a separate Lua file, not an editor project (`.eproj`).
The editor's mk2 preset download is what it sends; the Lua comes out of the project:

```sh
tools/eproj_extract.py "My Project.eproj" --epr "My Project mk2.epr" --card /tmp/card --slot 1
```

Without the editor's mk2 download, `tools/eproj_convert.py` makes the preset from the project:
it places the mk2 layout as the editor does (identical controls, groups and overlays for
Euclidean and Cartesian, `--compare`), a Mini project's layout as a Mini preset (scaled onto
the mk2 screen, `"targetDevice":"mini"`, the Mini's pots; docs/mini-plan.md), or an older
project (`schemaVersion` 2, no layouts, e.g. DrivenByMoss; a Mini one such as Mixed Controls
on the Mini's grid) by its tiles' own slots. `--layout mk2|mini` picks one of a project's two
layouts (default auto: mk2 when it has one); `--load FILE --layout L`, the control port's
`load FILE SLOT L` and `tools/load_preset.py --layout` pass it on. `--load` uses it for any
`.eproj`:

```sh
tools/eproj_convert.py "Send LFO.eproj" -o /tmp/send-lfo.epr
tools/eproj_extract.py "Send LFO.eproj" --epr /tmp/send-lfo.epr --card /tmp/card --slot 1
```

## Fidelity against the firmware's compatibility baselines

```sh
cmake -S . -B build-trace -G Ninja -DTRACE=ON && cmake --build build-trace
tools/compat_replay.py --compare --probes     # firmware-mk1/tools/compat's scenarios
```

`--trace FILE` (trace build only) writes the firmware's behavioural trace. Results and their
explanations: [docs/fidelity-findings.md](docs/fidelity-findings.md).

## The survey

```sh
tools/survey.sh                     # every firmware source, -fsyntax-only, the build's flags
tools/survey.sh --baseline          # the firmware against its own bsp/ (the starting point)
```

Run it with bash. It writes `build/survey/summary.txt`; the committed results are in
`survey/`. Run it after each `git subtree pull` of upstream's firmware.
