# Surface link: a generic 6×6 page surface between controllers

Status: design (2026-11-22), nothing built. Context: a Maschine JAM (or any controller with a
grid and encoders) running DrivenByMoss should be able to switch from its own DAW modes to
being the control surface for the Electra pages. The Electra (the emulator here, or a real
unit) can be connected to the same DAW through the DrivenByMoss Electra controller at the
same time. Of the options discussed (A: a link between two controller instances, B: the
surface drives the emulator directly, C: shared page definitions without a link), the owner
chose **A**, made **generic**: nothing in the link knows "Electra" or "JAM".

## 1. Roles

- **Provider:** owns a page model and executes input. First instance: the DrivenByMoss
  Electra controller (its mixer, sends, devices, EQ, transport and session pages). Later
  any controller with pages, and possibly the emulator itself (§7).
- **Surface:** renders the model and sends input back. First instance: a JAM mode; then
  any controller with at least a 6×6 grid and some encoders (Launchpad plus encoders,
  Push, APC, …).
- One provider, any number of surfaces. A provider without surfaces works as today. A
  surface without a provider shows "no provider" and keeps its own DAW modes.

## 2. Model (provider → surfaces)

Sent as a snapshot when a surface attaches and on page switches, then as changes.

| Field | Meaning |
| --- | --- |
| `page` | index, name |
| `pages` | count and names (for a page selector) |
| `slots[36]` | the 6×6 grid, row-major, stable ids within a page |
| `slot.type` | `fader`, `list`, `pad`, `relative`, `empty` |
| `slot.name`, `slot.color` | label; RGB (the surface maps it to its palette) |
| `slot.value`, `slot.valueText` | normalised 0..1; the text as the provider formats it |
| `slot.steps`, `slot.on` | discrete types: number of steps; pad state |
| `slot.enabled` | greyed out or not |
| `rows` | 6 rows, grouped as 3 control sets (rows 1/2, 3/4, 5/6) |
| `activeRow`, `selectedSlot` | which row the encoders drive; which slot the main encoder fine-tunes |
| `extras` (optional) | provider-defined values for encoders beyond 6 (e.g. selected track volume, master) |

## 3. Input (surface → provider)

| Message | Meaning |
| --- | --- |
| `slot.turn(id, delta, fine)` | turn a slot's value; delta in provider steps (the provider applies range and acceleration, so every surface behaves the same) |
| `slot.press(id)`, `slot.release(id)` | pads, list cycling, "select this slot" |
| `slot.touch(id, on)` | encoder touch (for touch-sensitive encoders) |
| `row.select(r)` | make row r (1–6) the active row |
| `page.select(n)`, `page.next()`, `page.prev()` | page navigation |
| `selected.turn(delta, fine)`, `selected.reset()` | the main/fine encoder on the selected slot |
| `extra.turn(i, delta, fine)` | encoders 7, 8, … if the provider offers extras |

The surface decides the gesture mapping. A suggestion for a JAM:
- grid centre 6×6 = the slots (press selects, shows the colour and value);
- the outer columns = row selectors and page switching;
- strips 1–6 = the encoders of the active row, strips 7–8 = extras or a value meter;
- the main encoder = `selected.turn`.

## 4. Capabilities (surface → provider, on attach)

- grid size (at least 6×6);
- number of encoders, and whether they're touch-sensitive;
- whether there's a main/fine encoder;
- colour depth (RGB, a fixed palette, mono).

The provider may adapt: no row selection needed with 36 encoders, extras only if
encoders > 6.

## 5. Mechanics (in the DrivenByMoss core)

- **A process-wide registry:** `surface_link.provide(name, provider)` and
  `surface_link.attach(name, surface)`. Bitwig loads the controllers into one JVM, with the
  same native library; the Python hosts and Zynthian run several controllers in one
  process anyway, so the instances can find each other.
- **Two queues, one per direction.** Each side drains its queue on its own tick, under its
  own lock. Neither side ever calls into the other instance directly, which avoids
  deadlocks between the two hosts' threads.
- **Explicit states:** provider missing, attached, detached (provider or surface unloaded,
  or a restart). Either side may start first. A detach makes the surface fall back to its
  own modes.
- **Versioning:** a protocol version in the attach handshake. Unknown fields are ignored.

## 6. What the Electra side needs

Values, names and colours already reach the Electra through the DrivenByMoss preset and its
SysEx/Lua path. New are the row and the selection:

1. **The active row, settable from outside.** In the emulator's compact panel
   (`--panel compact`, `host/linux/panelmux.cpp`) the odd/even half within a control set is
   host-only state today. When a surface sends `row.select(r)`, the provider has to tell
   the Electra. Proposal: a small Lua/SysEx extension, e.g. `rows.setActive(r)` / a SysEx
   command, that the provider sends (or the DrivenByMoss preset's Lua calls). The emulator
   applies it to the firmware (the control set) and to the host's half (the encoder mux,
   the row marker and the lit row button). A real Electra applies the control set and
   ignores the half. Alternative: make "active row" a firmware concept (control set plus
   half).
2. **The selected slot shown.** A per-slot highlight for the slot the main encoder
   fine-tunes, set the same way (Lua/SysEx). Drawn by the front end, like the row marker
   (`--rows marker`), or as a firmware highlight.
3. **Reporting back** (optional): when the user changes the row or page on the emulator
   itself, the provider should learn about it, so the surfaces follow. The firmware
   already sends page and control-set events (`events subscribe`). The half would need a
   new event or a Lua callback.

## 7. Later: the emulator as a provider (goal 2)

The same model could be exported by the emulator itself: the loaded preset's current page
as 36 slots, from the firmware's own objects. That would go through the control port or the
planned frame/event socket (`TODO.md`, "Later"), with the input messages mapped to `pot`,
`potTouch`, `touch` and row selection. Then any preset, not only DrivenByMoss's, would be
playable from a JAM, through the same interface with a different provider. It works only
with the emulator: a real Electra has no API for "turn knob 3" from outside.

## 8. Open questions

- Transport of the link outside one process (e.g. the emulator as a provider, or a JAM on
  another host): OSC or a small UDP protocol with the same messages?
- Who owns acceleration and fine mode: the provider (proposed, so that surfaces behave the
  same) or the surface (it knows its encoders best)?
- Whether the provider also publishes the 12-encoder layout (two rows per control set) for
  surfaces with 12+ encoders.
- Mini presets (4×2 per page and their own row model).
