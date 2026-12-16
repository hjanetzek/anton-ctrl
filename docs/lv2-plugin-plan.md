# Plan: Anton as an LV2 plugin (libanton in a host's process, the UI as shared state)

Status: plan (2026-12-16), nothing built. Asked by the owner after the question "could we make an
LV2 plugin based on libanton, with the UI state and draw commands sent to the host, as
zynthian-fm1player does?". zynthian stays the main target; desktop LV2 hosts come for free where
the standard mechanisms reach.

Why now: two efforts would otherwise grow their own zynthian-only paths:
- zynthian-host is matching the Anton sequencer's timing to zynseq's (docs/native-sequencer-plan.md
  S2: frame-accurate output);
- modulation into zynthian goes through engine-specific lanes (zynthian_engine_anton, the
  modulation manager, timestamped lanes, a planned jalv automation ring).

As an LV2 plugin, Anton gets zynseq's timing by construction (it runs in the same JACK period, its
MIDI written with frame offsets by `run()`), and its modulation leaves through LV2's own outputs,
which zynthian's chains and any host already route.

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
 │           the slot's timed output -> atom MIDI out at its frames  (S2 for free)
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
  process callbacks do today. The S1 pattern engine already makes notes with times; S2's
  frame-accurate rendering lands here first.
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
- optionally the 1x framebuffer (the Electra-style screen as a view, converted only when shown).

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
  `modulation` module) and published in the shm UI state with names and ranges.

zynthian's modulation manager then needs no Anton case: a plugin's CV or control outputs are its
generic sources (the same as any LV2 LFO plugin's), and electra-engine's planned jalv automation
ring stays useful for driving plugins without CV inputs, fed from any source.

## 5. Parameters as ports (for automation and generic hosts)

LV2 ports are fixed; a preset's controls aren't. As fm1player's per-firmware URI does with slots:
- a fixed set of "cell" control ports for the current page's grid (6 x 6 = 36), their names and
  ranges published in the shm UI state, followed by zynthian's dynamic-range value followers
  (`<sym>` input and `<sym>_val` output);
- or no ports for zynthian (the shm protocol does it all) and cells only for desktop hosts.
Decide after phase 2.

## 6. Relationship to the in-process engine

The plugin complements zynthian_engine_anton first, then may replace it:
- **for:** standard plugin packaging and chain routing, crash isolation, zynseq-aligned timing by
  construction, modulation through LV2 outputs, the same plugin in desktop hosts;
- **against:** the in-process engine's direct calls (page views, lanes without shm), already built
  and tested; the widget has to move to shm.
electra-engine decides with the owner after phase 2 (the UI over shm working in zynthian).

## 7. Steps

| Step | What | Where | Done when |
| --- | --- | --- | --- |
| P1 | libanton's host-I/O backend (rings in and out with times, no JACK client), slots per instance, transport from a position; anton.lv2: atom MIDI in/out with frame offsets, time:Position, LV2 state, presets and banks from presets/ | here | Step Seq and Euclid Drums play in jalv and Carla on the host's grid (onsets within one frame of their scheduled frame), state round trips, two instances in Carla run in one process |
| P2 | the shm UI state (§3) and the command ring; a uniwidgets declaration drawing it (Grid layout, AntonWidget), its tests | here (plugin, widget) | the Sequencer presets play and edit from zynthian's widget in a chain, as with the in-process engine |
| P3 | CV and control outputs for lanes (§4), the `{output=N}` target, MIDI 14-bit at frames | here | an LFO preset's CV output modulates a plugin's CV input in a zynthian chain, sample-accurate |
| P4 | cell ports (§5) if decided; desktop-host polish (`patch:Set` input) | here | automation of cells in Ardour |
| Z | zynthian: the plugin in its LV2 list, the widget, the modulation manager taking LV2 CV/control outputs as sources | zynthian-ui (electra-engine) | a chain with anton.lv2 and a synth, modulated by it |

## 8. Open points

1. Which hosts besides zynthian matter (Ardour, Carla, Bitwig via LV2)? They decide how much goes
   into `patch:Set`, CV and cell ports versus the shm protocol.
2. Complement or replace zynthian_engine_anton (§6).
3. The command ring's permissions (same user on zynthian; a socket otherwise?).
4. CV lanes per instance: a fixed number (e.g. 4) and how presets assign them.
5. Where native sequencing's S2 goes: the host-I/O backend gives frame offsets by construction;
   does the JACK backend still need its own S2 then, for standalone use?
