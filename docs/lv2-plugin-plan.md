# Plan: Anton as an LV2 plugin (libanton in a host's process, the UI as shared state)

**Paused (the owner, 2026-12-23): no further LV2 work; maybe later as a CLAP plugin.** What is
merged stays and is kept building and tested (anton.lv2, the host-I/O backend `anton_hostio.h`, the
shm protocol, the `{output = N}` target); P4, P4a and Z are not started. A CLAP plugin would reuse
the host-I/O backend and the shm UI, and would carry what LV2 can't: note ids (`note_id` on every
note event, docs/note-ids-plan.md), polyphonic modulation and note expressions; zynthian has a
CLAP host (clapjack). The CV lane outputs have no CLAP equivalent (CLAP's modulation goes into a
plugin, not out of it): lanes would stay with the in-process engine.

Before the pause: P1 built (2026-12-16, branch `wip/lv2-p1`; §9: as built, the measurements); P2's
writer built (2026-12-16, branch `wip/lv2-p2`; §10), its page views (2026-12-17, branch
`wip/lv2-shm11`; §11; since 2026-12-17 one shm protocol 1, no 1.0/1.1 distinction), its widget
and the reader plugin-widgets'; P3's CV and control outputs built (2026-12-18, branch `wip/lv2-p3`;
§12; its MIDI 14-bit at frames open); P4 and Z open. Asked by the owner after the question "could we make an
LV2 plugin based on libanton, with the UI state and draw commands sent to the host, as
zynthian-fm1player does?". zynthian stays the main target; desktop LV2 hosts come for free where
the standard mechanisms reach.

Why now: two efforts would otherwise grow their own zynthian-only paths:
- zynthian-host is matching the Anton sequencer's timing to zynseq's (docs/native-sequencer-plan.md
  S2: frame-accurate output);
- modulation into zynthian goes through engine-specific lanes (zynthian_engine_anton, the
  modulation manager, timestamped lanes, a planned jalv automation ring).

As an LV2 plugin, Anton runs in zynseq's JACK period, takes zynseq's transport (`time:Position`)
and writes its MIDI with frame offsets from `run()`; with S2's core (§8.5: steps made ahead in
transport frames, backend-independent) that puts it on zynseq's grid. Its modulation leaves through
LV2's own outputs, which zynthian's chains and any host already route.

Background:
- zynthian-fm1player (`~/bastel/github/zynthian-fm1player`: README.md, ZYNTHIAN-DEVELOPERS.md
  "How it works" and "The shared memory file", `widget/zynthian_widget_fm1player.py`), the model;
- include/anton.h (the C API, API 17), docs/zynthian-inprocess-plan.md (libanton, §20-21 lanes),
  docs/native-sequencer-plan.md (S1/S2), docs/modulation.md, docs/display-list.md, docs/port-map-plan.md.

## 1. The model: what fm1player does

- One plugin instance per process (the firmware is static); zynthian runs each chain's plugin in
  its own jalv process.
- A worker thread drives the device (1 ms ticks, a screen frame every 15 ms); `run()` only reads an
  audio ring and queues MIDI, knobs and buttons, so its cost doesn't depend on the firmware.
- The screen (RGB888) and a panel block (LEDs, held keys, encoder turns) are published to
  `/dev/shm/fm1player_<pid>` with a sequence counter (odd while written); a reader bumps a word
  while it shows the screen, so pixels are converted only when someone looks.
- Input: control ports (relative knobs, button edges, keys), MIDI, LV2 state for the firmware and
  patch, presets and banks; a firmware's own URI adds its parameter map as ports.
- The widget is a uniwidgets declaration (zynthian's Tk and Qt UIs, a standalone runner): the
  device panel with the screen embedded, played by touch.

## 2. Anton as a plugin

```
host process (jalv per chain in zynthian; Ardour/Carla: all plugins in one)
 ├─ anton.lv2 instance(s) ──── one process-wide libanton runtime, a source slot per instance
 │    run(): atom MIDI in (frames) -> the slot's input ring
 │           the slot's timed output -> atom MIDI out at its frames (made ahead by S2, §8.5)
 │           time:Position -> the shared transport follower
 │           lane samples -> CV / control outputs (§4)
 │    firmware thread (libanton's): the presets, Lua, the engine, the display
 ├─ LV2 state: the slot's electra-state JSON (anton_state_get/set); presets and banks
 └─ /dev/shm/anton_<pid>_<slot>: the UI state (§3), read by zynthian's widget
```

- **A host-I/O backend in libanton.** Today a source owns a JACK client. The plugin needs a source
  whose MIDI is exchanged with the caller instead: an input ring the caller fills with timestamped
  messages (frame -> the firmware's clock) and an output ring of timestamped messages the caller
  drains per period. `run()` touches only these rings (no locks, no allocation), as the JACK
  process callbacks do today. The output ring is rendered at its frames; being on zynseq's grid
  also needs the notes made *ahead* of their cycle, which is S2's core (§8.5), not this backend.
- **Transport:** from the host's `time:Position` (zynthian's jalv writes it into every atom input;
  zynseq is the timebase master), replacing the JACK transport follower in this backend: the same
  BBT/tempo position, so Anton's patterns and zynseq's run on one grid.
- **One runtime per process, a slot per instance.** jalv: one instance, one slot. Hosts that load
  several instances into one process share the runtime; each instance takes a free slot (up to 16)
  and gives it back on cleanup. The global statics stop being a limit.
- **State:** LV2 state holds the slot's electra-state (values, data, the preset); the shipped
  presets (presets/Automation, presets/Sequencer) become LV2 presets in banks, as fm1player's
  firmwares.
- **Crash isolation comes back** in zynthian (jalv per chain), which the in-process engine gave up.

## 3. The UI: state and draw commands, not pixels

The shm block carries what zynthian's Anton engine reads in-process today, so the widget draws
natively (the Grid layout, AntonWidget / AntonReplay for Lua widgets, zynthian's themes):
- a header with a sequence counter (odd while written) and the reader word (fm1player's scheme);
- the page view JSON of the slot's current page and its page list, rewritten on the view events
  (API 17 pushes them: colour, variant, value, page switch, controls changed);
- the value events since the reader's last look (a small ring), for immediate controller feedback;
- the Lua widgets' display lists (the watched ones; the reader says which it shows), double
  buffered with their generations;
- optionally the 1x framebuffer (the unit-style screen as a view, converted only when shown).

Input from the widget needs more than ports (a value by control id, touches with coordinates, knob
turns on widgets, page switches):
- **a command ring** in a second shm file the UI writes (both run as the same user on zynthian),
  carrying the C API's input calls (set/step value, turn/touch pot, touch/pot a widget, switch
  page, switch control) to the slot;
- for generic hosts later: `patch:Set` messages on an atom input with the same commands, so any LV2
  UI could drive it.

## 4. Modulation, generalized

Instead of lanes as an engine-specific channel:
- **CV output ports** (`lv2:CVPort`): N lanes rendered per sample in `run()` from the native
  engine's function of time (it computes from time, so `run()` can evaluate any frame exactly; no
  interpolation, no 20 ms delay). jalv exposes CV ports as JACK audio ports, so zynthian can route
  them to plugins' CV inputs, and any host can.
- **Output control ports** (a value per block) for hosts and plugins without CV.
- **MIDI out:** 14-bit CC/NRPN at frame offsets for MIDI-controlled engines (the same path as the
  notes).
- The lane table (which pipe a CV port carries) is set by the preset (a target `{output=N}` in the
  `modulation` module). **4 lanes per instance** (fixed ports). Static metadata in the TTL
  (`lv2:name`, `lv2:minimum`/`lv2:maximum`, so bipolarity is known without shm); the dynamic part
  in the shm state per lane: `active` (the preset feeds it: an unused lane is not offered as a
  source), its name and its range.
- **CV ports stay out of presets and LV2 state** (electra-engine, zynmod phase 0, 2026-12-18): jalv
  warns once per port at start for presets that store CV ports as controls (AMS's do); the values
  come from the engine every sample anyway. zynthian detects CV ports by the JACK metadata
  `signal-type=CV` (jalv sets it when built with metadata) and doesn't route them as audio.

**The owner's position (2026-12-17, with electra-engine): LV2 CV is supported by zynthian's
modulation, it doesn't replace it.** The ModulationManager stays: bindings per ZS3/snapshot, base
vs effective values, depth, curves, the learn UX, the jalv automation ring for plugins without CV
inputs. A plugin's CV or control outputs become **generic sources** (any LV2 plugin's, not an Anton
case), in two kinds of binding, both owned by the manager:
- **routed:** a CV output to a plugin's CV input, a JACK connection the manager asks zynautoconnect
  for (sample-accurate, no zynthian processing);
- **sampled:** a CV or control output to any zctrl target, through electra-engine's planned
  **native renderer** in zynlibs (a C JACK client reading CV ports per frame and writing the jalv
  automation rings, CC at frames, or CV out; Python can't read JACK audio ports). It generalises
  from "Anton lanes" to "any CV/control output".
electra-engine starts with control outputs (per block, read from jalv's output values), then CV
via the renderer.

**As built (2026-12-18, §12):** the four CV ports `lane_1` .. `lane_4` and the output control
ports `lane_1_value` .. `lane_4_value`; ranges fixed in the TTL, lanes 1-2 bipolar (-1..1), 3-4
unipolar (0..1); rendered per frame in `run()` from the samples the engine makes ahead (the lane
lookahead), not by evaluating the engine's function there (the engine's state is the firmware
thread's): linear interpolation between its 1 kHz samples, within 2e-5 of a 2 Hz sine's formula.
The target `{output = N}`, the shm section `LANES` (8). The CV ports are outputs only, in no
preset and no state. MIDI 14-bit at frames: not in this step (TODO).

## 5. P4: a plugin URI per shipped preset (plan, 2026-12-18)

The owner's idea, modelled on zynthian-fm1player's per-firmware URIs (`urn:fm1player:felucca`:
the same binary, the firmware fixed, its parameter map as ports; ZYNTHIAN-DEVELOPERS.md "A
firmware's own URI"). It replaces the earlier "cell ports" idea (36 generic ports for the current
page).

**What:** besides the generic `urn:anton:lv2` (any preset, loaded at run time: the owner's own,
community presets, which are never shipped), the bundle declares **one plugin URI per shipped
preset** (presets/Automation, presets/Sequencer), e.g. `urn:anton:lv2:automation:basic-lfo`,
`urn:anton:lv2:sequencer:step-seq`, named "Anton Basic LFO", "Anton Step Seq". The same binary:
`instantiate()` looks the URI up in a generated table and loads that preset (and layout); the
instance can't load another preset (its ports would change), the generic URI can.

**Ports, exactly the preset's I/O** (generated from the preset by `tools/make_presets.py`, with
`--check` in CI as for the presets):
1. **CV outputs** named after their modulation (`LFO`, `Env`, ...), one per `{output = N}` target,
   with **that modulation's own range** (no fixed bipolar/unipolar compromise; no unused ports).
   The `LANES` shm section stays for the generic URI.
2. **MIDI in / out** only where the preset uses them (Step Seq: out; an LFO-to-CV preset: none).
3. **The preset's controls as control ports** (phase 2), as fm1player's slots: for each control
   value a preset marks or the generator selects (every non-hidden control of the preset's pages,
   with a cap), `<sym>` (input: its range; lists as `lv2:enumeration` scale points; `pg:group`
   per page) and `<sym>_val` (output: the preset's value, from the value events), so zynthian's
   **value followers** (the controller follows `<sym>_val`; its sends go to `<sym>`) keep
   controller and preset in step when the preset changes a value itself (a script, the widget).
   A `<sym>` change is applied with `anton_set_value` at its event time (via the plugin's worker,
   never in `run()`); during a load it waits. zynthian can then MIDI-learn and automate them, and
   desktop hosts automate them.
   - **State:** the preset's own state (`#state`, the electra-state JSON) stays authoritative;
     the port values are restored from it, not stored twice.
4. The shm UI (protocol 1) and the widget work the same for every URI.

**Phases:**
- **P4a:** URIs per shipped preset with CV and MIDI ports only (items 1, 2, 4); the generator,
  the manifest, the URI table, lv2lint, the harness and a jalv check per URI.
- **P4b:** control ports with `_val` followers (item 3), value-event to `_val` mapping, the input
  to `anton_set_value` path, the symbols' stability across preset edits (a control's symbol from
  its name and id, kept stable by the generator).

**Decisions after review (2026-12-18, electra-engine and plugin-widgets):**
- **Stable identifiers.** URIs: `urn:anton:lv2:<bank>:<preset>` with both slugs fixed in the
  generator's table (not derived from display names), never changed once shipped: snapshots store
  the URI. Port symbols: `c<control id>` for a control's first value, `c<control id>_<value id>`
  for its others (e.g. `c33`, `c201_attack`), with `_val` / `_min` / `_max` appended for the
  followers; independent of names, so a renamed control keeps its bindings. `--check` fails when a
  shipped URI or symbol disappears or changes meaning.
- **CV ports:** named after their modulation, with **the range its values really have**, symmetric
  for bipolar ones (zynmod maps source range to target range from the TTL). The generic URI keeps
  its 4 lanes and `LANES`.
- **Control ports:** zynthian's value-follower convention exactly (zyngine/zynthian_engine_jalv.py):
  `<sym>` input, `<sym>_val` output, optional `<sym>_min`/`<sym>_max`, **no `<sym>_set`**. The
  plugin applies a `<sym>` change on its **edge** (zynthian writes a different value first when
  resending the same one), and always mirrors the engine's value to `<sym>_val`. Groups
  (`pg:group`) per page in page order, `lv2:index`/`lv2:displayPriority` in the widget's page and
  cell order (a test fails if widget and TTL order diverge, as eDrumSynth's); pages in groups of 4
  where possible (zynthian's 8-at-once paging). Lists as scale points (>= 2 = a selector;
  continuous values get at most 1); controls hidden in every page view left out; no `notOnGUI`
  (jalv drops such ports); `pprops:notAutomatic` for edit/selection ports.
- **Classes and categories:** lv2 classes set so zynthian files them as MIDI tools (a generator /
  MIDI plugin class), listed under "Anton Automation" / "Anton Sequencer".
- **The widget:** one UI declared once in the bundle's manifest, linked by every URI (`ui:ui`; one
  UI URI, avoiding lilv's duplicate-UI trap). For controls that exist as ports the widget binds to
  zynthian's real controller by port symbol (one value for knobs, MIDI learn, snapshots and the
  widget); `zw.Virtual` only for values without a port. plugin-widgets adapts it.
- **Banks** with `lv2:appliesTo` and `rdfs:label`, for every URI.

**Constraints and open points:**
- Which controls become ports (all of a page's, or only those a preset marks, e.g. a
  `"port": true` field in the generator's source)? Draft: the generator's choice per preset, with a
  cap of ~64 per URI.
- A user preset based on a shipped one runs on the generic URI (no per-preset ports).
- zynthian lists each URI as its own plugin (a category per bank: "Anton Automation", "Anton
  Sequencer").

## 6. Relationship to the in-process engine

The plugin complements zynthian_engine_anton first, then may replace it:
- **for:** standard plugin packaging and chain routing, crash isolation, zynseq-aligned timing by
  construction, modulation through LV2 outputs, the same plugin in desktop hosts;
- **against:** the in-process engine's direct calls (page views, lanes without shm), already built
  and tested; the widget has to move to shm.
Before any replacement the plugin path must match the in-process engine on (electra-engine's
list): the Grid's native pages including the Mini and detail pages; live colours on all pages;
pushes by control id; the port map (Outputs, the master chain); timestamped lanes into modulation;
snapshot state including zynthian's `zynthian_port_map`/`zynthian_layout`; load time and CPU per
source. electra-engine decides with the owner after phase 2 (the UI over shm working in zynthian).

The shm protocol (docs/lv2-shm-protocol.md) covers any page via the reader's page, detail pages
(`DETAIL_VIEW`), value texts and origins (`VALUES`) and the last failed command (header). Live
colours of pages no reader shows, open for parity until 2026-12-17, came with `PAGE_GENS`, the
watch set and `PAGE_VIEWS` (§11; the protocol's §3.5, §3.6, §5.4); request/reply commands were
dropped (the protocol's Appendix A.2).

## 7. Steps

| Step | What | Where | Done when |
| --- | --- | --- | --- |
| P1 | libanton's host-I/O backend (rings in and out with times, no JACK client), slots per instance, transport from a position; anton.lv2: atom MIDI in/out with frame offsets, time:Position, LV2 state, presets and banks from presets/ | here | Step Seq and Euclid Drums play in jalv and Carla on the host's grid (onsets within one frame of their scheduled frame, given S2's core), state round trips, two instances in Carla run in one process |
| P2 | the shm UI state (§3) and the command ring; a uniwidgets declaration drawing it (Grid layout, AntonWidget), its tests | here (plugin, widget) | the Sequencer presets play and edit from zynthian's widget in a chain, as with the in-process engine |
| P3 | CV and control outputs for lanes (§4), the `{output=N}` target, MIDI 14-bit at frames | here | an LFO preset's CV output modulates a plugin's CV input in a zynthian chain, sample-accurate (outputs built, §12; the chain is Z's) |
| P4a | a plugin URI per shipped preset with exactly its CV and MIDI ports (§5) | here | each shipped preset loads as its own plugin in jalv and Carla, its CV ports named and ranged as its modulations; lv2lint clean |
| P4b | the presets' controls as control ports with `_val` followers (§5 item 3) | here, zynthian (electra-engine: value followers) | a control MIDI-learned in zynthian follows the preset and moves it |
| Z | zynthian: (1) anton.lv2 in the LV2 list and its widget (plugin-widgets); (2) the modulation manager taking CV/control outputs of any LV2 plugin as sources, routed and sampled (§4), control outputs first; (3) sampled CV via the native renderer in zynlibs, which also feeds the jalv automation ring | zynthian-ui (electra-engine, plugin-widgets) | a chain with anton.lv2 and a synth, modulated by it through a routed and a sampled binding |

## 8. Open points

1. Which hosts besides zynthian matter (Ardour, Carla, Bitwig via LV2)? They decide how much goes
   into `patch:Set`, CV and cell ports versus the shm protocol.
2. Complement or replace zynthian_engine_anton (§6).
3. The command ring's permissions (same user on zynthian; a socket otherwise?).
4. ~~CV lanes per instance~~: 4, with per-lane `active` and name in shm (§4).
5. **S2 is backend-independent, and both backends need it** (zynthian-host, 2026-12-16). Today's lag
   (notes a constant three JACK periods behind the transport, measured with jacktest as JACK
   transport master) isn't how notes leave: the JACK backend already writes them at frame offsets.
   It's when they're made: the follower turns the transport into pulses, the firmware thread takes
   a pulse and only then makes the step. In the plugin the same chain stays (time:Position in
   `run()` of cycle N, the step made after it, rendered in N+1 or N+2), since `run()` can't run the
   engine (Lua isn't RT-safe). S2's core: steps timed in transport frames (BBT/tempo/frame, which
   the follower already computes), made ahead within the engine's lookahead from the predicted
   position (relocations and tempo changes reschedule what was made ahead), rendered by whichever
   backend at their frame, behind one abstract "position at frame" transport input. zynthian-host
   builds it now against the JACK backend (the in-process engine and standalone benefit at once);
   P1 then feeds time:Position into the same interface and drains the output ring at frames.
   **Built (2026-12-16, master; docs/patterns.md "Timing (S2)"):** latency 0 at 1024/256/128 frames
   (JACK transport and MIDI clock). P1's interface is `host/bsp/hosttransport.{h,cpp}` (no JACK
   headers): in `run()`, build a `HostTransportInput` from `time:Position` and call
   `hostTransportCycle`; place output records carrying a generation with `hostTransportPlace`
   (jackmidi.cpp's render loop is the model), `usAt0` the stamp that renders at frame 0. A host
   without a "starting" state gives a roll's first steps up to about a period late.

## 9. P1 as built (2026-12-16)

**The host-I/O backend** (`include/anton_hostio.h`, API 18; `host/lib/hostio.cpp`):
- `anton_hostio_open(rt, slot, &options{rate, max_block}, timeout)` gives a slot a port (with
  or without a source in it; loads and state restores into the slot keep it) and
  `anton_hostio_close(io, timeout)` takes it away; both wait for the firmware thread's next
  pass. `anton_hostio_cycle(io, &args)` once a cycle: `in` (MIDI at frames, on a port of the
  unit's: Port 1 for a host's input), `position` (LV2's `time:Position`: rolling, frame, bar,
  bar beat, meter, tempo, the frame of the cycle it holds at; NULL when none new), `out` and
  `out_bytes` (the caller's arrays: what the port map routes to the chain, each message at its
  frame; what does not fit stays). `ANTON_TRANSPORT_HOST` (= `ANTON_TRANSPORT_JACK`) has the
  ports follow the host's transport. anton_stats `hostio` and each source's `hostio`.
- **One cycle core for both backends:** the JACK client's rings, delivery thread, rendering at
  frames and transport follower moved out of `jackmidi.cpp` into the backend-independent
  `host/linux/midicycle.{h,cpp}` (`MidiCycle::cycle`: inputs, a transport query, a reserve
  callback for the outputs). The JACK client is now ports plus `jack_transport_query` around
  it, the host-I/O port the caller's arrays plus a position around it; the follower (MIDI clock
  for the presets) runs in whichever port or client owns it. The input's sort is an insertion
  sort now (the JACK callback's `std::stable_sort` could allocate).
- **Time:** `run()` is given no time, so the library reads CLOCK_MONOTONIC at each cycle's call
  and smooths it with the frames: a delay-locked loop for the process (the start moved 1/20 of
  the way to the call, the rate within 1 % of the nominal; more than two periods off: afresh).
  The "period" (the latency of messages not timed by the transport) is the cycles' mean length.
- **Several ports in one process share the cycle** (Carla, Ardour): the first port called in a
  cycle begins it (the process's frame counter, the position's identity in
  `hostTransportCycle`; the loop), the others join it (a cycle begins when a port that ran in
  the current one runs again, or half a period after it began). One transport for the process:
  a port next to JACK clients following the JACK transport is refused, and the other way round.
- **The transport between positions:** jalv writes `time:Position` only at a change; the port
  carries the last one on by the frames, exact at frame 0 (a BBT with a frame offset of 0).
  jalv's beat comes from JACK's whole ticks: where the frames at the tempo fall within a tick of
  it (a constant tempo since frame 0, as zynseq's), they are taken (exact). A position that
  agrees with the carried one to a frame and a tick is not taken (smoother). Before any position
  the transport stands at frame 0: jalv gives none until the transport changes, and a pattern
  that never saw the transport stand starts from the next step (the roll's first step lost).
- **Real time:** `anton_hostio_cycle` takes no lock and allocates nothing (atomics, the
  single-producer single-consumer rings, a sequence-locked shared cycle and position; a
  `sem_post` wakes the delivery thread, as in the JACK callback). Every other call waits for the
  firmware thread and stays out of `run()`.
- **Slots and statics:** the runtime was already one per process with 16 sources; what was
  JACK-only (the follower's owner, the clients' registry, the timed tap's "has a client") takes
  host-I/O ports as well, and the plugin shares one runtime among its instances (a slot each).

**anton.lv2** (`plugins/lv2`): ports `midi_in` (atom: MIDI, `time:Position`), `midi_out`,
`latency` (0); state `<urn:anton:lv2#state>` (the electra-state JSON), `#preset` (a shipped
preset's path in the bundle), `#jack_out`; banks Automation and Sequencer, a preset per
shipped file (`tools/make_lv2_presets.py`, a CMake step; the files copied into the bundle).
The runtime is made at the first `activate()` or restore (a scan boots nothing), never destroyed
by an instance; its directory `$XDG_RUNTIME_DIR/anton-PID`, removed at exit. Linked to
`libanton.so.1` dynamically and `-z nodelete`. The Lua watchdog and the paint purity check at
their defaults (on). lv2lint: no FAIL (one warning: no maintainer e-mail).

**Measured** (the onsets' offsets from their grid, frames, after the roll's first beat; the
first beat's notes are a period late: LV2 has no "starting" state):

| Where | Blocks / period | Step Seq | Euclid Drums |
| --- | --- | --- | --- |
| `tests/hostio_test.py` (host, no JACK; position at the start only, and every cycle in whole ticks) | 64, 128, 256, 1024, 1000, 333, varying 32-1024 | 0.00 | 0.00 |
| `build/lv2_harness` (the plugin, two instances in one process) | 256, 1000, varying, 128 | 0.00 | 0.00 |
| jalv in anton-dev, jacktest the JACK timebase master (whole ticks), 120 BPM | 128, 256, 1000, 1024 | 0.00 | 0.00 |
| Carla (`carla --no-gui`, two instances in one process, a JACK client each) in anton-dev | 128, 256, 1000, 1024 | 0.00 | 0.00 |

**After anton-zynthian's review (2026-12-16):** API 18 (`ANTON_PORT_USBHOST1/2` for the
output's ports 5 and 6); ports of one process may be cycled on parallel threads within a cycle
(the shared cycle's beginning is a compare-and-swap claim, the others join; tested on two
threads in `hostio_test.py` and `build/lv2_harness`, and under TSan); `lv2:isLive`, no
freewheel; `time:speed` other than 0/1 is rolling at the nominal rate; a rate change needs a new
port. Not done: the downbeat of a roll that starts on a bar in its first cycle instead of a
period late. The note is made by the engine on the firmware thread once it has seen the roll
in a published position, so `run()` cannot have it in the same cycle; it would need the engine
to make the first steps ahead while the transport stands (an "armed" start: JACK's starting
cycle does this for one cycle), which is an engine change, not a backend one.

**For P2:** the plugin has no thread of its own yet. The shm writer needs one (the page views
and the value and view rings are read with the ordinary calls, which wait for the firmware
thread: not from `run()`); the runtime's rings (`anton_read_values`, `anton_read_view`) are
the process's, one reader for every slot, so with several instances in a process one thread
for the process should read them and hand each slot's events to its instance's shm file (a
per-instance reader would steal the others' events).

## 10. P2's writer as built (2026-12-16)

The plugin's side of `docs/lv2-shm-protocol.md` (protocol 1), as the spec says it; the reader
(`zynlibs/anton/anton_shm.py`) and the widget were there.

**Threads and lifetime:**
- **One publisher thread per process** (`plugins/lv2/shm_publisher.cpp`): started by the first
  instance attached (at its `activate()` or state restore, where the runtime is made: a scan
  starts nothing), stopped and joined by the last one's cleanup; the runtime lives on. It is
  the process's only caller of `anton_read_values` and `anton_read_view`, and hands each
  slot's events to its instance's files. Never `run()`.
- **A pass every 5 ms** under the list's mutex, §7's steps in order: the command rings
  (flock NB; the records copied out under the lock, executed after it, every call with
  timeout 0; command 13 with control 0 is `anton_request_paint` for each watched widget, the
  library refusing 0); the value ring drained to the slots' `VALUES`; the view events
  (CHANGED of the shown or the detail page, PAGE_SWITCHED, CONTROLS_CHANGED, OVERLAY,
  ROW_CHANGED, SELECTION mark the sections; FRAME_READY marks a frame; an overflow marks
  everything); the reader blocks; the sections; the frames; status and the heartbeat. The
  only waiting calls are `anton_pages` and `anton_page_view` (150 ms; one that runs out ends
  the pass's waiting calls, retried 50 ms later), so `writer_beat` (at the start and the end
  of each instance's pass) keeps its 250 ms while a load holds the firmware thread.
- **Per instance** (`plugins/lv2/shm_writer.cpp`): the two files made at attach (`.cmd` first;
  `.tmp` with `O_EXCL`, `fchmod` 0600 / 0644, sized once, the `getrandom` nonce, magic last,
  renamed), the shm_slot port set then (an atomic `run()` copies to the port; -1 before and
  after); at cleanup the instance leaves the list first, then its widgets are unwatched and
  its files get ALIVE cleared, magic zeroed and are unlinked; at exit (atexit, before
  libanton's own hook) every instance left the same, the mappings kept. Each instantiate
  sweeps `anton_*` files of the uid whose pid is gone. `ANTON_SHM_DIR` moves them (tests).
- **Status:** RUNTIME_ALIVE from `anton_alive`, LOADING while the instance's preset or state
  load runs (the sections wait; everything is published afresh after it), NO_PRESET without a
  source; DEVICE_MINI from the page list's device.

**Publishing:**
- Sizes as the spec's v1 (PAGES 2 x 64 KiB, VIEW and DETAIL_VIEW 2 x 256 KiB, VALUES 512 x 128,
  the directory 2 x 4 KiB, the pool 13,303,808 bytes; 14.6 MB of address space, tmpfs pages
  only where written). Every section alternates its buffers, at most once per 20 ms (a change
  sooner waits for the next pass); a content too big is not published and is logged.
- VIEW: the page of the lowest present block (0: the source's current page), else the
  source's current page, `block` the block or none; `values_at` the VALUES gen after the
  drain; `layout_gen` moves with PAGE_SWITCHED, CONTROLS_CHANGED, OVERLAY, ROW_CHANGED or a
  new page or block. DETAIL_VIEW with the view's overlay, length 0 when it closes. While the
  slot's values change the snapshot is published again once a second.
- WIDGETS: the union of the present blocks' sets (mode 1: the Lua widgets, custom with a
  paint and visible, of the block's page and the detail open over it; mode 2: the list),
  watched with `anton_widget_watch`; an entry `65536 + 4 w h` of the control's bounds from
  the pool, unchanged entries kept in place (their frames stay), changed ones reset before the
  directory that names them. Without a present block nothing is watched and the directory
  stays (its last frames). Frames at most at the highest rate a present block asks for
  (0: 30), capped at 30 (the runtime's `widget_rate`), never sooner than 20 ms.
- A block is present while its beat changed within 1 s; one seen for the first time, or with
  a new owner, counts from its first beat. A widget set is taken only from an even, unmoved
  `widgets_gen`.
- A failed command (`ANTON_E*` of the queued call, `ANTON_ENOTIMPL` for an unknown one) sets
  the error fields under their seqlock, the text `anton_last_error`'s.

**Tests** (no JACK on the host; jalv and Carla in `anton-dev`):

| Test | What | Result |
| --- | --- | --- |
| `tests/lv2shm_test.py` | `build/lv2_harness --serve` (stdin commands, cycles of 256 frames at real time on its own thread), the reader in the test's process: the sweep, attach, PAGES, VIEW, a `set_value` back through VALUES, an unknown command's error, a reader page, the detail by a long press (DOWN, LONG, UP on the steps widget) with its widget watched and `detail_close`, frames while present and rolling (at most 30/s), none while hidden and again when back, a second instance (Euclid Drums, slot 1, its own files and `shm_slot`), cleanup and exit unlinking | passes (and under TSan: no report, also `build-tsan/lv2_harness --quick`) |
| `tests/lv2shm_test.py --jack` | jalv (Step Seq) and Carla (two instances), the reader in a second process | passes in `anton-dev` |
| `tests/shm_reader_test.py --writer real` | the reader's 42 tests on the C++ writer (`build/libanton_shm_writer.so` through `tests/shm_real_writer.py`), the stress test included | passes |
| `tests/anton_widget_test.py` RealPlugin | the uniwidgets declaration (headless core) on the plugin: tabs, the grid's nodes, the display list's frames, a value round trip, a tab, the detail by a held pad and BACK | passes with the harness on the host and with jalv in `anton-dev` |

**Found on the way:** Carla's state strings (its custom data) come without a terminating NUL,
which the plugin refused: neither instance of a Carla project took its preset, so P1's Carla
runs (§9) measured Step Seq twice. Taken now with or without the NUL. jalv 1.10's console
shows no output port values (`monitors` keeps the default, `-p` prints nothing for them), so
`shm_slot` is checked in the harness.

## 11. P2's page views as built (2026-12-17)

The plugin's side of `docs/lv2-shm-protocol.md` §3.5, §3.6, §5.4 and §7 (`PAGE_GENS`, the watch
set, `PAGE_VIEWS`, the view worker), branch `wip/lv2-shm11`; built as "protocol 1.1" and, by the
owner's decision the same day, made the only protocol 1 (header minor 0, `features` 0, no 1.0
paths; the protocol's Appendix A.1). The reader is plugin-widgets'; the tests use their own
(`tests/shm_pages_reader.py`).

**Threads and ownership** (`plugins/lv2/shm_publisher.cpp`):
- **The publisher** (§10's thread) keeps the command rings, `anton_read_values` and
  `anton_read_view` (still their only caller), `VALUES`, `PAGES` (`anton_pages`, the current
  page and the page ids from it), `WIDGETS`, the header, and now `PAGE_GENS`: each pass's
  view events give `page_gen` increments by §3.5.2's attribution (at most one per page per
  pass; a page id >= 32 to entry 0), CONTROLS_CHANGED, a load's or restore's end and an
  overflow of the view ring an all-pages bump with `all_gen` and `pages_gen`; nothing while
  `LOADING`. `PAGE_GENS` is published before `PAGES`. A load's end is seen by a counter the
  instance moves (`Link::loads`), so a restore shorter than a pass is not missed. It also
  keeps a layout counter per page id (the layout events by the same attribution). It calls
  `anton_page_view` no more: the widget sets (mode 1: the Lua widgets of the block's page and
  its detail) come from the worker's latest views, taken only when made after the last
  all-pages bump.
- **The view worker** (one per process, started and stopped with the publisher, stopped
  first) makes every `anton_page_view` call and writes `VIEW`, `DETAIL_VIEW` and
  `PAGE_VIEWS`. The publisher hands it, per slot and under the worker's mutex (held for
  microseconds, never across a library call), the served set (the current page, the present
  blocks' pages and `watch_pages`, cut to the pages `PAGES` lists), VIEW's block and page, the
  layout counters, the controls with value events, a values-lost count and `LOADING`, and
  wakes it (a condition variable) when anything of that moved or a page was bumped. It hands
  back each page's view (widgets, sizes, overlay). The worker adds the open detail page (the
  last view's `"overlay"`) and VIEW's page to the served set.
- **Scheduling:** round-robin over the slots, one call per slot per round; per slot the dirty
  page of §7.4's priority (current or VIEW's page; the detail; own events, told by
  `page_gen` having moved more than `all_gen`; all-pages bumps, new and reset entries; value
  refreshes), lowest page id first, whose targets (the entry, VIEW, DETAIL_VIEW as they show
  it) are past 20 ms. A page is dirty when its stamp or `all_gen` moved since its last call,
  it has no content, VIEW or DETAIL_VIEW changed to it (or VIEW's block), a snapshot is due
  after lost values, or a value refresh is due (at most once a second; a control's page from
  the views made, an unknown control refreshes every served page). Stamps: `all_gen`, then
  `page_gen[p]`, then `VALUES`' gen, all acquire loads before the call. A failed call (a page
  that isn't there) counts as done until its page is bumped (VIEW's and DETAIL_VIEW's page:
  retried every 50 ms, §10.10); a timeout holds the slot for 50 ms. Idle it sleeps until woken,
  20 ms while dirty pages wait for their 20 ms, else at most 100 ms.
- **One call, every target:** the entry first (placed or moved if it doesn't fit), then
  `VIEW` if it shows the page (`layout_gen` moves for a new page or block or when the page's
  layout counter moved), then `DETAIL_VIEW` if the page is the open detail; `DETAIL_VIEW`
  length 0 when a view says the overlay closed. `burst_done = all_gen` once every served page
  was made (or failed) from a stamp taken after that bump and the current page is known.
- **Cleanup:** an instance's detach takes it off the publisher's list, then the worker's, and
  waits (the condition variable) until the worker is not in that slot before its files go.

**The files** (`plugins/lv2/shm_writer.cpp`): header and `.cmd` major 1 minor 0, `features` 0;
the table's `PAGE_GENS` (single-buffered, 4 KiB, n = 32, created with gen 1) and `PAGE_VIEWS`
(the directory, 2 x 4 KiB); the 33 entry states after the widget states; the pool after the
widget pool: 12 large slots (2 x 256 KiB) and 20 small (2 x 64 KiB), 8,912,896 bytes, never
written but by a publish (the state file 23.5 MB of address space). A page entering the served
set gets its entry in one re-layout with the other new ones (a watch-all fill is one directory
publish, not one every 20 ms), sized by its last view (unknown: small); a fresh small entry
whose first content is above 32 KiB, or one outgrowing 64 KiB, moves to a large slot; no
compaction; an entry out of the served set for 10 s is released. A region another entry had is
written 20 ms after the directory publish that took it at the earliest (free slots ready for
writing are taken first). Every `gen_any` increment is a `fetch_add` (R1). The tests' C
interface (`anton_shmw_*`) makes the same files: `tests/shm_reader_test.py --writer real` runs
the reader tests on the C++ writer's `PAGE_GENS`, watch set and `PAGE_VIEWS`
(`tests/shm_real_writer.py`; a test may make the pool's slot counts smaller, as with the fake).

**Environment:** `ANTON_SHM_STATS=1` logs the worker's page views a second, queue depth and
each burst (the protocol's §9). For tests: `ANTON_SHM_RELEASE_MS`, `ANTON_SHM_PV_SMALL` /
`ANTON_SHM_PV_SMALL_FIT` (the small class), `ANTON_SHM_VIEW_DELAY_MS` (a late firmware
thread); `ANTON_LV2_LAYOUT` (the plugin: a preset's project layout, "mini" for the Mini's
pages).

**Tests** (host only, no JACK):

| Test | What | Result |
| --- | --- | --- |
| `tests/lv2shm_pages_test.py` (was `lv2shm11_test.py`) | the harness with Step Seq in its Mini layout (9 pages), the test reader: the header (major 1 minor 0, `features` 0, the `.cmd` the same), the current page served with no watch; every page watched, entries stamped and fresh; a step toggled recolours hidden pages 3 and 5 (their `page_gen` alone, republished, no `layout_gen` move); a page switch (Next) bumps the old and new page, VIEW follows with the entry already fresh; the detail (a held pad) bumps the current and detail page, served without its bit, DETAIL_VIEW 0 when closed; an unwatched page's kept entry stale by its stamp, released after the delay (page id 0), watched again with its `layout_gen`; a load: nothing bumped while LOADING, one all-pages bump, `pages_gen`, every entry new with a new `layout_gen`, `burst_done`; a value changing 20 times a second refreshes only its page, once a second; with every view 100 ms late the burst takes 1.2 s, the current page first then by page id, and values set meanwhile come back within 21 ms, the heartbeat moving; Step Seq mk2 with a small class just above page 1's view: page 1 moves to a large entry when the detail's overlay makes it longer, pages 2-4 keep their place and `layout_gen` | passes; under TSan (`build-tsan`, `-DSANITIZE_THREAD=ON`, four harness processes) no report |
| `tests/lv2shm_test.py` | the tests of §10 on this writer (the header check: minor 0, `features` 0, sections 1-7) | passes; under TSan no report (also `build-tsan/lv2_harness --quick`) |
| `tests/shm_reader_test.py` (both writers), `tests/anton_widget_test.py` RealPlugin, `ctest` (10 tests, `lv2shm_pages_test` added) | | pass |

**The protocol's §9 on the host** (x86_64, a stand-in for the Duet; `ANTON_SHM_STATS`):
- A page view costs 0.2-0.3 ms on an idle firmware thread (one-page bursts 0.2-0.5 ms).
- **A load's burst**, Mini Step Seq with all 9 pages watched (the largest shipped preset: no
  shipped preset has 12 pages): 9 page views, queue depth 9, `burst_done` 2.1-2.5 ms after
  the all-pages bump (16.5 ms under TSan); the reader saw it 2.1 ms after `LOADING` cleared.
  With page views 100 ms late (a busy firmware thread) the burst took 1.2 s and the
  publisher's work (commands, values, heartbeat) did not wait for it.
- A watch-all fill (8 pages besides the current one, the reader already present): 7.4 ms
  from writing `watch_pages` to every entry fresh (one re-layout; ~170 ms with one re-layout
  per page, which the batched assignment replaced).
- **While a sequencer runs:** the shipped presets change neither values nor views while the
  transport rolls (Step Seq's and Euclid Drums' playheads are widget frames; the LFO presets
  modulate without value events), so the refresh load is zero. With a value set 20 times a
  second (Swing, page 8): 5 page views in 5 s, all page 8's (the control's page known from the
  views made); the fallback (every served page once a second) ran only for the values before
  the first views. A Duet measurement is not planned (the owner, 2026-12-18; testing is in VMs).

## 12. P3's outputs as built (2026-12-18)

Branch `wip/lv2-p3` (from master at API 20 with the lane lookahead). The design was agreed with
electra-engine, whose `zynmod` in zynthian consumes it.

**The ports** (`plugins/lv2/anton.ttl`, `lanes.h`): 4-7 `lane_1` .. `lane_4`, `lv2:CVPort`
outputs; 8-11 `lane_1_value` .. `lane_4_value`, `lv2:ControlPort` outputs (the value at the
block's last frame, for hosts without CV). `lv2:minimum`/`lv2:maximum` fixed: **lanes 1-2
-1..1, lanes 3-4 0..1.** Why two of each rather than four bipolar: a CV consumer at rest wants
0, and an envelope (or a unipolar LFO, a step sequence of 0..1) on a bipolar port would rest at
-1 once scaled to its range; with both kinds a preset picks the output by what it sends, and a
host reads the bipolarity from the TTL alone. The ports are outputs only, never stored: LV2 state
is the slot's electra-state, `#preset` and `#jack_out` (checked), and the LV2 presets carry only
`#preset`.

**The target** (firmware `luaModulation.cpp`; LUA-API.md): `{output = N [, name = "..."]}`, N 1-4,
is a pipe target on the context's pipe `outN` with its own value per sample: the generator (an
LFO's or an envelope's) taken with the output's polarity (as `bipolar` = the output's: a
unipolar LFO on output 1 swings -1..1, a bipolar one on output 3 0..1; the steps' values as they
are), then `offset + depth`, held to the output's range. Its declared range is the output's;
`name` (default `LFO`, `Envelope` or `Steps`) is the pipe's label (`pipe_declareLabel`, the
lanes list's `label L`, anton_lanes `"label"`, API 20). Chosen because the lanes are already
the engine's way out, made ahead and revised with markers: nothing new in the engine's timing,
and a script's `pipe.send` on `outN` reaches the output too (LIVE, held).

**Outside the plugin** (electra-engine's request: their modulation picker lists every lane of an
in-process source, and `out1` beside `LFO` would be the same signal twice): an output target is
**inert** where the slot has no host-I/O port when the modulation is made (the standalone host,
zynthian's in-process engine): no `outN` pipe, nothing in anton_lanes or any reader. One
exception: a modulation whose targets include no `{pipe = ...}` of its own (only outputs, and
perhaps parameters or callbacks) gets one ordinary pipe target named after its first output's
`name` (default `LFO`, `Envelope`, `Steps`), its values and declared range the modulation's own
(not the output's), so its signal is still a lane in-process. The firmware asks the library
(`hostSlotHasOutputs`, `host/core/runtime.h`: the slot's host-I/O port) when the modulation is
made, so the plugin opens its port **before** it loads a preset (at `activate()` and at a state
restore); a port opened later changes nothing until the preset makes its modulations again (a
reload). The shipped Automation presets have a pipe of their own beside their output: in-process
they list only their own lanes (`LFO`, ...), as before P3. Tested: `tests/output_targets_test.py`
(ctest; a slot with a host-I/O port: `out1` .. `out3` with their labels and the outputs' ranges;
one without: no `outN`, the pipe of its own only, `Solo` and `Envelope` for the output-only
modulations, and Basic LFO's `LFO` only), `tests/presets_test.py` (every Automation preset: its
own lanes only), `build/lv2_harness --cv` (Basic LFO feeds `lane_1` in the plugin).

**The reader in `run()`** (`anton_lv2.cpp`, `Renderer`):
- each instance opens its own lane reader at `activate()` (rules: slot = its slot, names `out1`
  .. `out4`; horizon the host's `maxBlockLength` in µs plus 2 ms, at most 100 ms: 87 ms at 4096
  frames and 48 kHz) and closes it at cleanup. The library has four opened readers, so at most
  four instances in a process have outputs (a fifth logs a warning, its outputs stay 0);
- `run()` reads it with `anton_lane_reader_try_read` (up to 16 x 256 records; `ANTON_EBUSY`:
  renders from what is held), maps each record's lane id to its output by
  `anton_lane_info` (new, real-time safe: the lane table's lock-free directory; a few ids
  remembered; another id on an output is a new lane: the held samples go, the value holds);
- per output the samples are held by time (512 at most) under the reader's rule: a marker of a
  newer revision drops the held samples at or after its time; a marker before the render
  position (the end of what was rendered) means "from now": the samples from its time go and
  the value rendered last is held at the render position until the revision's samples, which
  replace it (a `:stop()`: it holds); a sample of an older revision is stale; one of a newer
  revision without its marker, or `ANTON_LANE_LOST`, cuts as a marker at its time. A LIVE sample
  is taken at its time, which is at most now: it acts from the render position on (held, never
  interpolated into the past);
- the times: each frame's time is the host-I/O cycle's (`anton_hostio_cycle_args` gains the
  results `start_us` and `us_per_frame`: frame 0's time and the frames' rate on CLOCK_MONOTONIC
  from the library's delay-locked loop, the clock the MIDI output's frames are on). Not JACK's:
  in a plugin the runtime has no JACK client, so the samples carry no `jack_frames`; in jalv the
  loop follows the JACK cycles' calls. A frame's value is the linear interpolation of the held
  samples around its time; before the first sample the last value (0 at the start) holds; after
  the last one it holds;
- each control output is its CV's value at the block's last frame. `run()` sets a bit per output
  that got samples (`Link::lanesFed`) for the publisher.

**`LANES`** (`docs/lv2-shm-protocol.md` §3.7; `shm_writer.cpp`, `shm_publisher.cpp`): section 8,
single-buffered, a seqlock'd table of four entries (flags `ACTIVE`, minimum, maximum, a 48-byte
name), written by the publisher thread from `anton_lanes(slot)`: after a load's end, when `run()`
saw samples of a lane the table says is inactive (at most every 100 ms) and once a second. A
lane is active while the slot's preset has the pipe `outN` (whatever feeds it); its name is the
target's `name`. (anton_lanes resets each lane's "timing" figures it lists: the plugin's runtime
has no other reader of them.)

**The presets:** the Automation bank feeds the outputs (`tools/presets/*.lua`, made by
`tools/make_presets.py`): Basic LFO and Random output 1, Dual LFO 1 and 2, Envelope and Steps 3,
each named after its lane.

**Tests and measurements:**

| Test | What | Result |
| --- | --- | --- |
| `tests/lv2cv_test.py` (ctest; `build/lv2_harness --cv`, a test bundle with `Test/cvtest.epr`: a 2 Hz sine on outputs 1 and 3, a 0.1 Hz saw on 4 as the clock) | every frame against the formula at its time (the saw's value) at blocks of 256, 64, 1000 and varying 32-1024 | worst 2e-5 (bipolar), 1e-5 (unipolar); output 2 exactly 0 |
| | the frames' times | within a block each frame 20.833 µs after the last (worst 0.6 µs off), at block boundaries worst 3-4 µs (the loop's corrections); frame 0 within 65 µs of the `run()` calls (sd 10 µs) |
| | `:set{ rate = 5 }` (MIDI CC into the preset) at 256 and at varying blocks | the switch at a block's frame 0 (the marker in the rendered past), no blended frame, every frame before on 2 Hz and after on 5 Hz (worst 1.2e-4, the interpolation's), none stale; 10.7 ms after the command's frame at 256 (MIDI in a cycle later, the tick, the next block), 20.8 ms at varying |
| | `:stop()` | held from the switch, no jump (2.6e-4) |
| | the control outputs; `LANES`; the state | each the CV's last frame; lanes 1, 3, 4 active with their names, 2 inactive, the ranges; the state only `#state`, `#preset`, `#jack_out` |
| the same on `build-tsan` | | passes, no TSan report |
| `tests/lv2cv_test.py --jack` in `anton-dev` (jackd2 dummy, 48 kHz; jalv 1.10 with Basic LFO; `tests/tools/jackcv.c` records the CV ports) | the ports' JACK metadata, the signal | `signal-type` `CV` on all four (jalv sets it); lane_1 a sine of 0.9978 Hz (the preset's 0.99792 Hz in the server's frames), worst residual 1-2e-4 at 128, 256, 512 and 1024 frames; lanes 2-4 exactly 0 |
| lv2lint | | no FAIL; the one warning as before (no maintainer e-mail) |

Found on the way: the host-I/O loop learns the server's rate over its first seconds (its rate
gain is per cycle): at 1024 frames (47 cycles a second) the CV's phase in frames was off by up
to ~0.5 ms during the first ~4 s (the jalv test waits 5 s). The pattern notes are placed on the
transport and are not affected; MIDI not timed by the transport and the CV are. (TODO.)

**For electra-engine (zynmod):** the CV ports are JACK audio ports with `signal-type` `CV`
(jalv 1.10 sets it); their range from the TTL (`lv2:minimum`/`maximum`), their use from `LANES`
(the shm file the widget finds: `/dev/shm/anton_<jalv pid>_<slot>`): an inactive lane is not a
source; its name for the sources list. A routed binding connects `lane_N` to a CV input; a
sampled one reads it per frame. The control outputs (`lane_N_value`) are the per-block values for
the first, control-only phase. The values already include the preset's depth and offset; a
lane's rest value is 0 on all four.

**For plugin-widgets (the reader):** nothing breaks (section 8 is skipped by a reader that
doesn't know it). To show the lanes: take section 8 at attach, poll its `gen`, copy the table
under its seqlock (§3.7.3), `n` and `size` from the table; absent in an older file means no
lanes information.
