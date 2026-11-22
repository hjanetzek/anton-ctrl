# Architecture: one preset at a time, and how several could run

Status: findings and design ideas (2026-11-23). Nothing here is built beyond what
"Today" describes. Related: `docs/mk2-lua-gaps.md` ("Data pipes", the pinned-preset design),
`docs/qt-frontend-plan.md` §6a (rendering vs processing), PLAN.md §3.7 (the cooperative
loop), `TODO.md`.

## 1. Today

### 1.1 Threads (the host build)

| Thread | Runs |
| --- | --- |
| Firmware | `initialise()`, then the cooperative TaskScheduler loop: pots, MIDI, repaint, Lua (all preset code), the 1 ms tasks. Timer callbacks (the emulated 500 µs MIDI ISR, the MIDI output timer, the clock/`midi.at` timer) run between task passes, inside `delay()`, and since R5 also from inside long drawing operations (`hostPreemptPoint`) |
| Hi-res render | replays the recorded drawing operations onto the Qt canvases (R1) |
| GUI (main) | the Qt Quick front end: shows frames, queues input |
| ALSA in | drains the sequencer client into a queue; a second thread packetizes it |
| Control port | UDP commands, handled on the firmware thread through a queue |

All preset code, Lua included, runs on the firmware thread. Other threads only move data in
and out through queues.

### 1.2 One of everything

The firmware was written for a Teensy with 256 KB of RAM that holds one preset. Everything
per-preset is a single global or a single member of the one app object:

| Piece | Where | Consequence |
| --- | --- | --- |
| Lua interpreter | the global `lua_State *L` (`System::L`, `src/Lua/luabridge.cpp`) | every binding uses it implicitly |
| The preset model | `Controller::model` → `Model::presets` → one loaded `Preset` (controls, values, devices, overlays, pages, groups) | all code means "the" preset |
| Parameter map | one global `parameterMap` (≈26 direct uses in the Lua bindings) | values, MIDI routing and callbacks go through it |
| Lua → app | a global `luaDelegate` pointer (≈59 uses in the bindings) | `controls.get(7)` is control 7 of the loaded preset |
| Names, strings | `VramStore` handles in display memory (`Control::nameHandle`) | one pool, shared |
| Timers, schedule, transport, pipes, `midi.at` | single instances | one `timer.onTick`, one clock, one queue |
| UI | `MainWindow`/`PageView` built from that model | one preset drawn |

### 1.3 A preset switch tears everything down

`Presets.cpp` (≈ lines 263–286):

1. `preset.onLeave()`, `preset.onExit()`: the script's chance to stop cleanly.
2. `schedule_reset`, `pipe_reset`, `midi_resetPending()` (what `midi.at` holds is
   dropped), `transport_reset()` (the internal clock disarmed, no `Stop` sent).
3. `closeLua()`, then the new preset is loaded.

So a sequencer preset stops when another preset is selected. Two side effects (being fixed,
`TODO.md` "A clean preset switch"): a note-off queued with `midi.at` for a sounding note is
lost (stuck notes), and clock followers get no `Stop`.

### 1.4 Pinned presets today: a process each

The mk2 keeps "pinned" presets running in the background. Here `--pin SLOT[:PORT]` starts a
second, headless emulator process booted into that slot; its pipe samples reach the main
instance over the control port (`host/linux/pinned.cpp`). Full isolation for free and no
firmware restructuring, but: no MIDI or clock in the pinned instance yet (being added), pipes
over UDP, one process per pinned preset, no shared view.

## 2. The problem

Sequencer presets (Euclidean, Cartesian, Acid Machine, …) are only fully useful if they keep
playing while another preset is on screen. With one preset at a time (plus a pinned one on the
mk2), a "sequencer preset" is more a gadget than an instrument: switching to edit a synth
stops the pattern. There are few such presets, and each does little work per tick (a few Lua
calls per clock pulse), so running several of them cooperatively is cheap in CPU terms. What
it costs is restructuring.

## 3. Options

### A. A process per running preset (generalise `--pin`)

Run each background sequencer as its own headless instance, with MIDI out and clock routed
through the main instance (the routing being built now).

- Pros: no firmware restructuring; isolation (a crash in one doesn't stop the others);
  already half there.
- Cons: N processes; MIDI and clock cross process boundaries (UDP), so timing between
  sequencers is only as good as that link; no shared parameter view; each process has its own
  copy of everything.

### B. Preset contexts in one process (the real restructuring)

A `PresetContext` holds its own `Preset` model, `ParameterMap`, `lua_State`, timers,
schedule, transport subscriptions, pipe endpoints and MIDI bindings. A context manager owns
several; exactly one is in the foreground and has the UI; background contexts have none.

- The Lua bindings find their context through the state: each `lua_State` has an extra-space
  pointer (`lua_getextraspace`) that points to its context, replacing `luaDelegate` and the
  global `parameterMap`. So "one Lua interpreter per preset" is the right shape, but only
  together with a context; a second interpreter alone would run its script against the
  foreground preset's controls (Send LFO's `onReady` calls `controls.get(7)` before it opens
  its pipe).
- MIDI in goes to every context whose devices match; MIDI out from all contexts is merged.
- UI-touching bindings (`repaint`, `setVisible`, paint callbacks) become harmless no-ops in a
  background context; switching the foreground rebuilds the UI from that context's model
  without touching its Lua state, so a sequencer keeps running across switches.
- Work: broad rather than deep (≈60 delegate and ≈26 parameter-map uses in the bindings,
  the model code that assumes one preset, `VramStore` ownership). Memory is no concern on the
  host.

### C. A sequencer thread running background contexts cooperatively

B, plus: background contexts run on **one dedicated sequencer thread** instead of the
firmware thread.

- The sequencer thread owns every background context's Lua state (a Lua state is confined to
  one thread; several states on one thread are fine). It runs a cooperative loop: per clock
  pulse or timer tick, each context's due callbacks (`transport.onClock`, `timer.onTick`,
  `schedule`, pipe subscriptions, `midi.at` releases), in a fixed order, with a time budget
  per context.
- It is not blocked by repaints or by the foreground's Lua: sequencer timing no longer
  depends on the UI (the R5 problem disappears for background presets entirely, and this
  is also the natural home for R6's finer clock).
- One shared transport: all contexts see the same clock pulses (internal or external), so
  sequencers stay in sync by construction; pipes between contexts are plain in-memory queues
  on one thread.
- MIDI out from the sequencer thread goes into the firmware's MIDI output path through a
  lock-free queue (the timer-driven output since R5 already sends from outside the task
  loop); MIDI in for background contexts is fanned out to the sequencer thread by queue.
- Bringing a context to the foreground: it migrates from the sequencer thread to the firmware
  thread at a safe point (between ticks), or stays on the sequencer thread and only its UI
  binding changes, with UI-side calls marshalled to it. The second keeps timing uniform and is
  simpler to reason about (the UI never runs preset Lua directly; it sends "value changed"
  messages); it changes how the foreground preset's Lua runs today.
- A "running presets" list (which slots are running, which is shown, stop/start), as UI
  and SysEx, generalising the mk2's pinning.

### D. Native sequencer engine

Replace Lua sequencers by a C++ engine with presets as parameter sets. Not considered: the
whole point is to run the community presets as they are.

## 4. Recommendation and steps

Short term: A, finishing what's there (MIDI and clock for pinned instances, the clean preset
switch). It makes one or two background sequencers usable now.

Medium term, if several running sequencers become a goal: C, built in steps that each stand on
their own and are testable with the existing suites (realworld, gallery, sims):

| Step | Change | Done when |
| --- | --- | --- |
| S0 | Bindings reach their preset through a context pointer in the Lua state's extra space; still one context. A pure refactor | all suites pass unchanged |
| S1 | Contexts as objects: model, parameter map, Lua state, timers, schedule, pipes per context; still one at a time | a preset switch destroys one context and creates another; suites pass |
| S2 | Background contexts without UI, on the firmware thread; a preset switch can keep the old context running instead of destroying it | Euclidean keeps playing after switching to another preset (realworld check) |
| S3 | The sequencer thread: background contexts move to it; one shared transport; MIDI fan-out and merge by queues | two sequencers play in sync while the foreground preset repaints and runs Lua; timing.sh bounds hold for background presets |
| S4 | The foreground question (migrate, or run all preset Lua on the sequencer thread); a running-presets list (UI, SysEx, control port) | users can start, stop and show running presets |

Open questions:
- How the mk2 decides what keeps running (only pinned? a limit?), for parity of the UI.
- Whether background presets' MIDI should go out as the foreground's would (their devices'
  ports) or be routable separately.
- Memory/CPU limits worth imposing (a maximum number of running presets).
- What `controls`/`pages` calls should do in a background context: no-op, or act on the
  model only (so a background sequencer can still update its own values and the change shows
  when it is brought to the foreground). The latter is what B/C need.
