# Architecture: one preset at a time, and how several could run

Status: findings and design ideas (2026-11-23); option B is built since (S0-S2 of
`docs/per-preset-contexts.md`): several presets in memory in one process, each a context, the
one on screen bound to the window, pinned ones running in the background. §1 is the firmware
as it was before (§1.4 updated); §1a is what S2 changed. Related: `docs/mk2-lua-gaps.md` ("Data pipes", the pinned-preset design),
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

### 1.4 Pinned presets: a process each (until S2)

The mk2 keeps "pinned" presets running in the background. Until S2, `--pin SLOT[:PORT]`
started a second, headless emulator process booted into that slot, its pipe samples
reaching the main instance over the control port (`host/linux/pinned.cpp`): no MIDI or clock
in the pinned instance, pipes over UDP, a process per pinned preset. Removed with S2
(`pinned.cpp`, `--boot-slot`, `--pipe-peer`, the peer link); see §1a.

### 1a. Since S2: contexts in one process

- `PresetContext` (`src/Lua/luaContext.h`, found from a Lua state by `ctx(L)`): the Lua
  state, `Preset`, `ParameterMap`, delegate, timer, transport, `midi.at` hold; the
  controller's part (`Model/ContextState.h`): the background delegate, the MIDI callbacks
  defined, control callbacks, schedule, note triggers. `Model/PresetContexts` owns them:
  the foreground and the rest (at most 8, `Presets::MaxContexts`).
- The foreground's delegate is `MainWindow`; the others have a `BackgroundDelegate`: their
  changes to their own controls, groups, page and info text stay in their model, nothing
  reaches the screen, `02 41`, `02 52` or the surface and value events (`7E 62`, `7E 63`).
  When a pinned preset comes forward, the window takes its page, control set and info text.
- Fanned out, foreground first: MIDI in (each map, `midi.onX`, `transport.onX`, note
  triggers), the 1 ms ticks (schedule, transport), the timers (a task each), the map pass (one
  25 ms task over every enabled map), GC. MIDI out from any context goes out of the same
  ports (`Midi::PresetScope`: its own preset's devices). Pipes: one registry, keyed by bank,
  slot and name.
- Lifecycle (since P2 of `docs/pinning-performance-plan.md`, the mk2's): a preset left is
  kept - pinned it runs on, not pinned it is **suspended** (`PresetContext::suspended`: the
  MIDI dispatch, the map pass, the timer, the schedule, pipe deliveries and the clock skip
  it; its `midi.at` note-offs, sounding notes and a running clock are stopped at
  suspension). A switch to a slot in memory resumes it (`onEnter`, no reload); `onExit`
  only when it ends: a reload, a removal, an upload, an eviction (beyond
  `PresetContexts::maxSuspended`, `--max-suspended`, the least recently shown).
  `Presets::pin`/`unpin` (`--pin SLOT`, the control port's `pin`/`unpin`, PIN PRESET):
  unpinned in the background, suspended. The mk1's preset-size check applies only when no
  other preset is in memory.

### 1.5 How the mk2 most likely does pipes (inferred)

The mk2 firmware isn't public; this follows from its documentation (luaext.html) and the
scripts that use pipes:
- **It is multi-context already:** "each preset slot has its own Lua state", and a pinned
  preset "keeps its own parameter map and Lua state". So several presets live in memory at
  once (option B below), on an MCU with far more RAM than the mk1's Teensy 3.6.
- **Threads:** an application thread runs main chunks, MIDI/timer callbacks and "data pipe
  subscriptions"; a display thread runs only paint callbacks (under a lock, 20 ms timeout).
- **A plausible pipe implementation there:** a static pool of pipe slots (owner bank/slot,
  name, latest value, a sequence number). `acquire` takes a free slot or raises (Send LFO's
  "No free data pipe"). `send` overwrites the value and bumps the counter, a few
  instructions. The application thread checks subscriptions each pass and, on a changed
  counter, calls the subscriber's function in the subscriber preset's own Lua state, a
  `lua_State` switch on one thread, with no locking and no re-entry.
- **Latest-value semantics, probably not queues:** Euclidean's comments say a pipe carries
  "a plain 32-bit float", there is no "sender went away" signal, and its callback "only
  stores the value". Our pipes queue up to 64 samples per subscription, which is a superset
  (a store-only callback ends in the same state). Switching to latest-value delivery (one
  slot per pipe, delivered on change) is cheap if mk2 parity matters.
- **The mk1 couldn't have had them:** one preset in RAM and one global Lua state, so no other
  preset to pipe to. That is why the public mk1 firmware lists `pipe.*` as not implemented.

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

### E. A sequencer runtime, with the existing sequencer presets ported to it

The owner's direction (2026-11-23): since there are only a few sequencer presets, port them
to an architecture made for running several at once, instead of making the firmware run any
number of unmodified presets (B/C).

- **The split.** Each sequencer preset becomes two parts:
  1. the **sequencer part**: the pattern logic that runs per clock pulse (step advance, note
     generation, gate lengths, modulation), as a script in a shared **sequencer runtime** on
     the sequencer thread;
  2. the **UI part**: the preset's controls and pages, an ordinary preset on the firmware
     thread, which needs to run only while it is shown.

  They are connected by parameters (the UI part's controls write the sequencer's
  parameters) and by state coming back for display (step position, the pattern grid), e.g.
  through pipes or a small shared-state table the UI part reads when it paints.
- **The runtime.** One Lua state per sequencer, all on the sequencer thread (or one state with
  a sandboxed environment per sequencer), with a narrow API made for this:
  - clock callbacks from one shared transport (pulse, start, stop, continue, position);
  - timed note and MIDI output (`midi.at`-like, sample-accurate against the clock);
  - its parameters (declared by the script, with ranges and defaults, persisted);
  - pipes in and out (modulation from Send LFO and friends);
  - no UI calls at all.

  The firmware's single-preset globals stay as they are: the runtime does not use them. The
  UI part is an ordinary preset, so nothing in the firmware has to become multi-context.
- **What it gives:** several sequencers playing in sync while any preset is on screen; timing
  independent of repaints and of the foreground's Lua; a shared transport by construction;
  switching presets never stops a pattern (the sequencer part keeps running; its UI part is
  just not shown). A "running sequencers" list (start, stop, show) on top.
- **The porting work:** per preset, separating its pattern logic from its UI code, by hand
  (Euclidean, Cartesian, Acid Machine, and any others found). The scripts are large
  (Euclidean and Cartesian about 230 KB of Lua each, much of it UI), so the split is real
  work, but bounded and testable: the ported version must produce the same MIDI as the
  original for the same settings (a regression check per preset against the original
  running in the emulator today).
- **Licensing:** the community presets are third-party. Ported versions are derived work:
  keep them local, or offer them to their authors, unless their licence allows
  redistribution. Check each preset's licence before committing a port.
- **Compatibility:** the original presets keep working as they do today (one at a time); the
  ported ones are an addition, not a replacement.

### D. Native sequencer engine

Replace Lua sequencers by a C++ engine with presets as parameter sets. Not considered: the
whole point is to run the community presets as they are.

## 4. Decision (2026-11-23)

The owner chose **option B: per-preset contexts**, with data pipes built on top of them, in
one process. Option E (the sequencer runtime, E0 started and stopped) and the
process-per-pinned-preset approach (`--pin`) are dropped; `pinned.cpp` and the peer link
are removed with S2 (done; `--pin SLOT` now pins in process, §1a). The detailed analysis, inventory and step plan are in
`docs/per-preset-contexts.md`; the steps S0–S2 (and S4 for the pinning UI) are the work. The
recommendation below is history.

## 4a. Earlier recommendation (superseded)

Short term: A, finishing what's there (MIDI and clock for pinned instances, the clean preset
switch). It makes one or two background sequencers usable now, with unmodified presets.

Then E, given the owner's direction to port the few existing sequencers: it avoids the broad
multi-context restructuring of the firmware (B/C), keeps the original presets working, and
puts the sequencers where their timing is best. B/C (steps S0–S4 below) stay the path for
running arbitrary unmodified presets in the background, if that is wanted later.

Steps for E:

| Step | Change | Done when |
| --- | --- | --- |
| E0 | The sequencer runtime: a thread, one shared transport, Lua states with the narrow API (clock, timed MIDI out, parameters, pipes), started and stopped from the control port | a small test sequencer script plays in time while the foreground preset repaints and runs Lua; timing.sh bounds hold for it |
| E1 | The UI link: a preset's controls bound to a runtime sequencer's parameters; state for display coming back (step position, grid) | a fixture preset (UI part) drives a fixture sequencer and shows its step |
| E2 | Port the first sequencer (Euclidean: its pattern logic into the runtime, its UI as a preset) | the same MIDI as the original for the same settings; it keeps playing after switching to another preset |
| E3 | Port the others (Cartesian, Acid Machine, …); a running-sequencers list (UI, SysEx, control port) | several sequencers in sync, switching presets freely |

Steps for B/C (only if unmodified presets must run in the background):

| Step | Change | Done when |
| --- | --- | --- |
| S0 | Bindings reach their preset through a context pointer in the Lua state's extra space; still one context. A pure refactor | all suites pass unchanged |
| S1 | Contexts as objects: model, parameter map, Lua state, timers, schedule, pipes per context; still one at a time | a preset switch destroys one context and creates another; suites pass |
| S2 | Background contexts without UI, on the firmware thread; a preset switch can keep the old context running | Euclidean keeps playing after switching to another preset |
| S3 | The sequencer thread: background contexts move to it; one shared transport; MIDI fan-out and merge by queues | two sequencers in sync while the foreground repaints |
| S4 | The foreground question; a running-presets list | users can start, stop and show running presets |

Open questions:
- How the mk2 decides what keeps running (only pinned? a limit?), for parity of the UI.
- Whether background presets' MIDI should go out as the foreground's would (their devices'
  ports) or be routable separately.
- Memory/CPU limits worth imposing (a maximum number of running presets).
- What `controls`/`pages` calls should do in a background context: no-op, or act on the
  model only (so a background sequencer can still update its own values and the change shows
  when it is brought to the foreground). The latter is what B/C need.
