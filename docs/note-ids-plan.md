# Plan: note ids in Anton (zynthian's zynring v2, origin 4)

Status: plan (2026-12-23); N1 built with docs/mpe-plan.md phase A (API 22: its "As built";
the output ring, ids and parents, FIFO note offs, REPLAY, flag 0x20, in zynring.h since
zynthian-ui dd089e48e). N2 built (API 23, branch `wip/note-ids-n2`: "As built (N2)" below). N3
built (API 28: "As built (N3)" below, a note's expression as a UMP record). N4 open. One note on per id and parents followed in Anton's audio thread: API 27 ("As built: one
note on per id", "As built: parents followed" below). The zynthian side: zynthian-stuff
`research/2026-12-22-note-ids-design.md` (its Q10: Anton, origin 4) and its phase 3 (branch
`note-ids-phase3`, not on dev yet; zynthian-ui docs/architecture.md "Chain-to-chain MIDI" once it
lands). Builds on docs/native-timing-plan.md T1/T2 (stamped messages placed at frames by the audio
thread). zynthian is the main target.

## 1. Why

zynthian now gives every note a 32-bit id (CLAP-style, `origin << 28 | counter`, bit 31 = 0)
carried in 32-byte zynring v2 records next to the MIDI bytes (`id`, `parent`, frame, source zmip
and zmop, source channel and key). Same-pitch notes stay apart, and per-note modulation (zynmod's
expander, ZM/Lanes) follows each note. A note derived from another (an arpeggiator's) can carry its
**parent**, so it can play the parent's lanes.

Anton is a MIDI 1.0 stage there today (the design's inventory, row 13):
- a MIDI chain feeding others: its notes go through a chain return stage (phase 3's Q8), which
  gives them router ids flagged STANDIN, without a parent;
- an instrument chain whose expander reads its zmop ring: Anton's port notes were ignored (a
  phase 2 gap, being fixed on zynthian's side);
- MPE from Anton through a chain return collapses to the destination's channel (no all-channels
  route for returns yet; fixed zones apply, MCM learning doesn't).

A parent can't be inferred downstream: a delay's echo starts after its source note ended, and a
member channel (MPE) or a key is reused by then. Only the producer knows the relation; zynthian
dropped heuristic parents for this reason (the owner, 2026-12-23). So Anton writes its own ids.

## 2. The design (agreed with electra-engine, 2026-12-23)

- **Output: one zynring v2 ring per source**, origin 4 (`ZYNRING_ID_ANTON`). zynthian hands
  libanton the ring and registers it with `zmip_set_chain_ring(src_zmop, ring)` (the path zynmod's
  ZM Arp uses): the router's input `ZMIP_CHAIN0 + Anton's chain zmop`, through the destination's
  return stage; in an instrument chain the expander can read it directly. The JACK `midi_out` edge
  stays (ordering, and hosts without rings). Nobody else reads Anton's ring.
- **Input: a cursor on Anton's chain's zmop output ring** (up to 4 cursors per ring;
  `zynring_resume` at each cycle start, the producer's watchdog detaches a cursor idle for 1 s).
  The router runs before Anton, so the cycle's records are there when Anton's cycle runs; the ring
  replaces the port for the events it carries (port events without a record keep id 0).
- **Who writes:** the audio thread, in `MidiCycle::cycle`, as it places each stamped message at its
  frame (T1/T2): one record per message, the id and parent carried in the timed ring's record from
  the firmware thread. RT-safe (a ring write; no allocation).

## 3. Ids and parents inside Anton

- **Assignment** (the firmware thread, per source, counter per source in its thread):
  - pattern notes (S1/S2): a new id per note on (each ratchet, each pass), its note off the same;
    a tie extends the note (no new id);
  - modulation-driven and `midi.at`/`midi.send*` notes: a new id per note on; a note off takes the
    **oldest sounding** id of its (port, channel, key) (FIFO, zynthian's rule), 0 if none;
  - poly pressure: the newest sounding id of its key; channel messages: 0.
  - Notes still sounding at a suspend, reset or stop get their note offs with their ids.
- **Parents** (only where Anton knows the relation exactly):
  - the `arp` generator and patterns transposed or triggered by held notes: the held note's id;
  - T4's transforms (native-timing-plan): the input note's id (a transposer's or a chord's notes);
  - Lua: `midi.parent(id)`, a mode like `midi.at`: the sends after it carry that parent until
    `midi.parent()`; and the received id as a trailing argument of `midi.onNoteOn/onNoteOff/
    onAfterTouchPoly(...)` (extra arguments are harmless to mk2 scripts). `midi.sendNoteOn`
    answers the note's id (it answered nothing).
- **The firmware's MIDI path** gains the id beside the message (host builds only): delivery from
  the input ring, `schedule_onMidiMessage`, `modulation_onMidi`, `pattern_onMidi`, the output
  stamping and the timed ring's records.
- **Expression:** poly pressure carries its note's id now. Bend, pressure and CC74 per note need
  zynthian's planned id-addressed "expression" record kind (the record's UMP payload flag); until
  then Anton sends none per note (or MPE, §5). Built: N3 (API 28), "As built (N3)".

## 4. API

- `anton_source_note_rings(rt, slot, void *out_ring, void *in_ring)`: the rings zynthian made
  (NULL: none, today's behaviour); attached and detached in the cycle, the call itself not on the
  audio thread.
- A copy of zynthian's header-only `zynring.h` in the tree (versioned; a test compares it with
  zynthian-ui's `zynlibs/zynring.h` when that checkout is present, else skips).
- anton_stats per source: ids assigned, parents set, records written and dropped, cursor resumes
  and detaches.
- Lua (LUA-API.md "Anton extensions"): `midi.parent`, the trailing id argument, the answered id.
- The API number at the merge (the next free one).

## 5. Not covered, and the LV2 plugin

- **anton.lv2** runs in jalv's process: no zynthian ring pointers, and LV2 MIDI atoms carry no
  ids. Its notes get stand-ins (no parents). Later: a jalv extension carrying the id beside each
  MIDI atom, or MPE output.
- **MPE output** (a per-source mode: MCM, a member channel per note, per-note bend, pressure and
  CC74) is the fallback for external devices and the plugin; zynthian prefers ids plus expression
  records. Only if needed.
- **Per-voice native modulation keyed by id** (per-note envelopes in Anton): zynmod does it; not
  planned.

## 6. Steps

| Step | What | Who |
| --- | --- | --- |
| N1 | the output ring: ids for Anton's own notes (patterns, sends, `midi.at`), FIFO note offs, the API call, the header copy, stats; tests with a fake ring reader (no zynthian) | anton-ctrl, after T1/T2 |
| N1z | zynthian: make and register the ring per source (`zmip_set_chain_ring`), the instrument-chain expander reading it | electra-engine |
| N2 | the input cursor: received ids into the firmware and Lua, parents for the arp generator, held-note patterns and `midi.parent` | anton-ctrl |
| N3 | per-note expression as id-addressed records, once zynthian has the record kind | both |
| N4 | T4's transforms with parents (when T4 is built) | anton-ctrl |

## 7. Delays (the owner's model, 2026-12-23, via electra-engine)

A derived note takes its parent's modulation in one of two ways, chosen by the producer per note
(a record flag beside DERIVED; none: the first):
1. **during the parent's life** (an arp step): the parent voice's current values. Works for live
   (MPE) parents too, no history needed. Anton's patterns and arp generator.
2. **from the parent's start** (a delay or echo): the parent's modulation replayed from its start,
   shifted to the child's start. Anton's delay/echo stages (T4) and Lua's
   `midi.parent(id, { replay = true })`.

The chain's "follow" option stays the on/off switch. Decided (the owner, 2026-12-23): for a
**live** parent in mode 2 the expander keeps a short expression history per voice, up to the
chain's max delay, so an echo repeats the parent's movement. zynthian's side, planned with N1.

zynthian's phase 3 (zynthian-ui 291ae38b3) already plays Anton's port notes in an instrument
chain whose expander reads its ring (stand-in ids); exact ids and parents still need N1.

## As built (N2, API 23; 2026-12-23)

**The input cursor** (host/linux/midicycle.cpp `takeRingIn`, the audio thread). The in ring of
`anton_source_note_rings` is the router's output ring of Anton's chain (zyncore
`zmop_get_out_ring`), which zynthian feeds through the JACK edge to Anton's first input, Port 1
in: the records stand for Port 1. At each cycle's start, under a flag the cycle takes with one
exchange (`inRingBusy`; `setNoteRings` and `stop` take it to change the ring, the cycle never
waits: finding it taken it reads no records that cycle):

- **claim** at the first cycle with the ring (`zynring_claim`, a CAS: lock-free), live from then
  on, so that cycle's records (written before it) are behind it and the next cycle's are its own;
  every cursor taken: it tries again each cycle (`refused` counted once);
- **resume** (`zynring_resume`) at each later cycle: a cursor the producer's watchdog evicted
  (Anton's audio thread stalled a second) is live again at the write index, from the next cycle
  on (`resumes`); a read the watchdog cut short (`zynring_cursor_live` false after it) is dropped;
- **detach and replace** in `setNoteRings` (not the audio thread): under the flag, the old cursor
  given back (`zynring_unclaim`) before it returns, so the caller may free the ring at once
  (`detaches`); `MidiCycle::stop` gives it back too;
- **the cycle's records**: [the cursor's read index, the first record of a later cycle), as
  zynmod's `ring_cycle_end`: a record before the cycle at frame 0 (`stale`); records of 0 or more
  than 3 bytes, UMP, SysEx and data bytes as status skipped (`skipped`); at most 512 a cycle (the
  rest the next); copied out (`RingIn`: frame, id, bytes, flags) and released at once. No
  allocation and no lock (the fixed arrays are the client's).

**The duplicate rule** (zynmod's ring-input rule, `x_ring_input`, zynthian-ui 291ae38b3, so both
sides tell the router's copies on a port from other events alike):

- each record is a message on Port 1 at its frame, with its id; the records are the events;
- a Port 1 event of the same frame and bytes as a record is that record's copy: dropped
  (`duplicates`); each record takes one event, the first not taken, in the port's order (two
  equal events at one frame and one record: one dropped, one plays);
- Port 1's other events come as before, with the input stage's stand-ins (`portOnly`: channel
  messages without a record while the cursor reads): another source into the port (a manual
  JACK connection, a chain's MIDI the router did not route), the clock, SysEx (the ring has none);
- a record without a port event plays (the ring is the event, not the port);
- at one frame the ring's messages come first (they are added before the port's, the cycle's
  sort is stable);
- a record with id 0 (a note off the router had no note for) takes the stand-in table's id of
  its key, as a port event would; a record's poly pressure is a pressure expression for its id.

The stand-in table (the plain decoder, `HostNoteTable` per input port) keeps only the notes that
came without a record. Not passed on: a record's parent, zmip, zmop and flags (the ids keep two
sources' notes of one key apart; nothing in the firmware needs the source yet).

**Into the firmware.** Unchanged from phase A: the input record's id reaches
`midiFromOutsideTagged`, `MidiMessageTransport::noteId` and processMidi's `MidiInNoteScope`, so
Lua's trailing id (midi.onNoteOn, onNoteOff, onAfterTouchPoly), `midi.onNoteExpression` and
`schedule_onMidiMessage`/`modulation_onMidi`/`pattern_onMidi` get zynthian's ids. New readers of
`midiInNoteId`:

- **the held notes** (`HeldNotes::Note::id`, the firmware's `HeldNotes`, each context's on the
  host): a note keeps its id; two notes of one key with different ids are held both; a note off
  with an id releases that note, one without (or with an id none has) the key's oldest (FIFO);
  the unit (id 0) as before. `schedule.whenNotes`' held notes have `id` (one per number: the
  newest press's);
- **the note-triggered envelopes** (`Modulation::heldNoteId`): without legato only the note that
  triggered last releases it;
- **the patterns' parents** (below).

**Exact parents** ("during the parent's life": the record has no REPLAY flag):

- **the arp generator**: `modulation.arp`'s steps from the held notes carry `parent`, the held
  note's id; its octaves' steps the same. **Rule for the ambiguous case:** a number held by two
  notes (two sources, or overlapping notes of one key) is one step, as before, made from its
  **first press** still held (whose velocity it already took); when that note ends, the next
  `arp` fill gives the other one. A step's note on carries its step's parent.
- **patterns triggered or transposed by held notes**: the engine has no built-in trigger, the
  script does it (`p:set{transpose = key - 60, parent = id}` in midi.onNoteOn, or from a
  `whenNotes` trigger's held notes): a pattern option `parent` and a step field `parent` (a
  note's id; `false` none), the step's first. Each note on (each ratchet, each pass) carries it.
- **ends with the parent**: `pattern_parentEnded` (from `schedule_onMidiMessage`, before the
  held notes take the message): a note off's id; All Sound Off, All Notes Off and the mode
  messages: the ids held on that channel of the input; System Reset: the input's. The patterns'
  and steps' parents of that id go to 0, and the events made from it and not yet sent carry
  none; a pattern that plays on after its parent ended makes notes without a parent (there is no
  parent life to follow). Since "As built: children after their parent's end" (API 28): a step
  whose own parent ended is a rest until it is set again, and the note ons made from it and not
  sent are dropped; the pattern's own parent as here.
- Note offs, FIFO and the output's ids unchanged (N1).

**Stats** (anton_stats): each source's "jack" and "hostio" `"ringIn": {attached, live, records,
stale, duplicates, portOnly, skipped, resumes, refused, detaches}`; "modulation" `parents`,
`parentsEnded` (modulation.stats() the same).

**API 23** (additive): the in ring read (anton_source_note_rings' semantics for in_ring), the
Lua fields: a pattern's and a step's `parent`, `arp`'s steps' `parent`, `render`'s `parent`, the
held notes' `id` (whenNotes); anton.py's `ANTON_API_VERSION` 23.

**Tests.**

- `build/note_ring_in_test` (ctest, CI arch and alpine; tests/note_ring_in_test.c with
  tests/fixtures/noteids): a fake router (a zynring v2 producer before each of Anton's cycles,
  the same events on Port 1, its watchdog each cycle) and a fake reader of Anton's ring, through a
  host-I/O port:
  - end to end: the router's id into midi.onNoteOn, the thru note's parent in Anton's ring, poly
    pressure's id (onAfterTouchPoly, onNoteExpression), the off's;
  - the duplicate rule: a copy dropped, a port event alone a stand-in, a record alone played, two
    copies and one record, a stale record;
  - two sources on one key: their ids, their thru notes' parents, the offs by id (not FIFO);
  - the arp's notes on the MIDI clock made from their held notes; a transposed pattern made from
    its note while it sounds, without a parent after;
  - the watchdog evicting Anton's cursor while its cycles stall, the resume, the ids again;
  - detach (the cursor given back before the call returns, stand-ins again), attach again;
  - no allocation and no lock inside the cycle (tests/rt_inside.h, shared with
    timing_rt_test).
- `tests/noteids.sim` (tests/run.sh): the Lua-visible parts with the standalone's ids: the arp's
  parents (a key held twice, its first note ended), the `parent` option and step field (get,
  render, errors, the step's first), a parent ended with its note, the envelope released by its
  own note, whenNotes' ids.

**For zynthian's side.**

- Anton reads its chain's zmop ring with one of its four cursors (an expander and zynsmf may
  hold others) and only as Port 1 (`Port 1 in`, the first input autoconnect connects); the
  router must run before Anton (the JACK edge `ch*_out -> anton:Port 1 in`), else its records
  arrive a cycle late (played at frame 0, counted stale) and their port copies don't pair.
- The pairing is by frame and bytes, so the router's record and its JACK event must be the same
  bytes at the same frame (after channel translation and transposition), as zynmod relies on too.
- Anton's cursor is claimed in its audio thread at its first cycle with the ring and after a
  resume it reads from the next cycle: the router's records of that one cycle are not read (their
  port copies play with stand-ins); a note whose on came that way and whose off comes as a record
  gets the router's id on its off (Lua sees two ids for it), the held notes end the key's oldest.
- Anton passes no record's parent, zmip or flags into the firmware; a received note's own parent
  (an upstream MIDI tool's) is not followed onto Anton's notes.

**Open (N2).**

- A per-source view in Lua (a received note's zmip, its source channel and key, its parent).
- The modulation's `{expression = kind}` target for the children of a note-triggered envelope's
  note only (today: every note the context sounds).
- A built-in "follow held notes" mode for patterns (the plan's live arpeggiator); the parents of
  such a mode would come from the held notes directly.
- The JACK path is the same code (`MidiCycle::cycle`) but tested only through the host-I/O port
  here; a JACK test with zynthian's real router waits for N1z in the VM.


## As built: the thru (API 25; 2026-12-24)

**The finding** (zynthian's tests with the real router): an Anton chain got every input note
twice, ~33 frames apart. The firmware's MIDI router (firmware-mk1/apps/controller/src/Midi/
MidiRouter.h: USB DEV, MIDI IO and USB HOST input forwarded to each other as the unit's settings
say; Port 1 in to MIDI 1 and USB HOST 1 by default) sent the input note through the normal send
path, so the host's output gave it a new Anton id with no parent: a second note beside the
preset's own (Echo's dry note), not the input's.

**The thru's ids.** A message the router forwards is the input's on the way out:

- the id is given at reading, before the router (`hostInputNoteId`, TaskReadMidi.cpp; the tagged
  input in hostmiditag.cpp, the standalone's ports in readMidi): the input stage's (a ring
  record's: zynthian's id; else the audio thread's stand-in) or, where the bytes came another
  way, the firmware's plain and MPE decoders' (once: `MidiMessageTransport::noteDecoded`; the
  delivery no longer decodes it again);
- the router forwards under `MidiInNoteScope` and `MidiSendNoteScope(id)`: a note on, its note
  off and its poly pressure are noted pending (`midiNoteSentHook`) and met again past the port's
  buffer (hostmidi.cpp `noteMetaOut`, poly pressure now too), so each carries the input's id,
  no parent and no flags; one note on per id on each output (an output's table keys the id);
- in the note ring the forwarded note is one record per note on with the input's id; on an
  output encoded mpe it is one voice (zynmpe's allocator keys the id).

**`midi.thru([on])`** (Lua, LUA-API.md "Anton extensions"; `PresetContext::midiThru`): false
stops the router's thru of the **channel messages** meant for the context (notes, poly pressure,
control and program changes, pitch bend, channel pressure: a preset that plays the notes itself
also handles their expression, and a member channel's bend passed unchanged would bend its notes;
it forwards what else it wants). **System messages** (the clock, Start, Stop, Song Position) and
SysEx still pass, so a device after it keeps time. The context is the message's tag (the
source's, libanton); the untagged input (the standalone's ports) the foreground's. A suspended
context thrus as by default; the setting goes back to true when the context's Lua state closes
(an unload, a reload). Answers the setting it had. Echo and MPE Arp (presets/MPE) turn it off in
`preset.onReady`: the chain gets Echo's dry note (parent = the input, during its life) and its
echoes (REPLAY), the arp's notes with their parents, not the input's besides.

**Tests.** `build/thru_ids_test` (ctest; tests/thru_ids_test.c): two host-I/O chains with a fake
router and a fake reader of Anton's ring, midi1 to the chain: a thru-only preset
(tests/fixtures/thruids) - a port-only note one note on with the stand-in, a router note one note
on with the router's id (its poly pressure and off the same), thru off none of note, poly
pressure or CC, on again the id, encoded mpe one voice; Echo - four note ons of the key (the dry
note and three echoes, each its own id, made from the input), no fifth. Without the change it
counts five for Echo and new ids for the thru. `tests/noteids.sim` (the standalone: the thru on
din1, off, the clock still, the error, a load turns it on), `tests/mpe.sim` (Echo and MPE Arp
with the thru off, din1 has Echo's note once).

**Not covered:** the router's SysEx thru (unchanged); per-port-map-output note rings.

## As built: one note on per id (API 27; 2026-12-25)

**The finding** (zynthian's contract: one note on per id per stream): one input note the
firmware's router forwards to two outputs that both feed one chain (a port map routing `usbhost1`
to `"chain"` as well as `midi1`, `"merge": true`) reached the chain twice with the input's id (the
thru keeps it, API 25): two note ons of one id in the note ring, two voices on an MPE output. A
preset's sends on all interfaces of a port (a device's default, the patterns' too) that reach two
such outputs did the same with its own ids.

**The rule** (host/bsp/hostnotes.h `HostIdDedupe`, per output, the audio thread's, at placing):
on an output that keeps one note on per id - midi_out writing the note ring (encoded `"ids"`, or
the default with a ring attached), midi_out encoded `"ids"` without one, any output encoded
`"mpe"` (one voice per id) -

- a note on whose id the output has already is a copy: not placed (`"dedupe"` `"ons"`); nor are
  the note offs of that id after the first (the copy's: `"offs"`), so the first note off ends the
  note;
- an expression (a firmware expression record or poly pressure) the same (id, kind, value) as the
  last placed for that id and kind within a millisecond is the copy's (`"expressions"`), so each
  id's expressions go once a frame;
- messages without an id pass; the bytes are not placed either (the router pairs the ring's
  records with the JACK edge's events by frame and bytes, so a copy left on the port would come
  in as a stand-in);
- a table of 256 ids an output, kept after their off (a late copy's on and off still dropped)
  until reused: the oldest done one first, else the oldest (`"evicted"`).

Plain outputs are left as they are (a MIDI 1.0 stream: two note ons of a key are the receiver's
to handle). anton_stats: each source's "jack" and "hostio" `"dedupe": {"ons", "offs",
"expressions", "evicted"}`.

**Tests:** `build/thru_ids_test` (ctest): the thru-only preset with `midi1` and `usbhost1` both to
the chain: one record per note on with the router's id, one note off, one poly pressure, the
copies counted; `tests/mpe_test.py`: the same encoded mpe, one voice (one note on, one off),
plain both copies; `build/follow_rt_test`: MPE Arp's notes on all interfaces of port 1, two of
them to the chain encoded mpe, every copy dropped, no member channel with two notes.

## As built: parents followed (API 27; 2026-12-25)

§7's mode 1 ("during the parent's life") in Anton itself, for its own outputs (MPE, plain): the
source's audio thread passes a parent's expressions (a note that came in: its MPE member
channel's bend, pressure, CC 74, its poly pressure) on to the notes made from it that ask for it
(`follow`), at the parent's frames, and gives each such note its parent's values right after its
note on. docs/modulation.md "Parents followed" (the table: 16 parents, 16 children each; the
combining rules with a child's own per-note expression), docs/patterns.md (the arp's and the
patterns' `follow`, free-running patterns), LUA-API.md (`midi.parent(id, {follow = ...})`). A
REPLAY child (mode 2, an echo) does not follow live: Echo keeps its Lua replay.

**For zynthian's side:** the ring's records are unchanged (the parent and the REPLAY flag as
before); the followed values go out as expressions through the encodings ("ids": since N3, API
28, UMP expression records of the child's id, "As built (N3)"). In an instrument
chain whose expander follows parents itself, a preset can leave `follow` off (patterns and Lua do
by default; the arp's steps: `modulation.arp{follow = false}`).

## As built (N3, API 28; 2026-12-25)

zynthian's N3 (agreed with zynthian; zynring.h "Per-note expression", zyncoder f8159a4 =
zynthian-ui dev 4a9bb4695, landed 2026-12-25): no new record layout. A
zynring v2 record with `ZYNRING_MIDI_UMP` carries one 64-bit MIDI 2.0 UMP message in `data`
(size 8, two native-order words, group and channel 0), addressed by the record's `id`; `src_key`
and the UMP's note number are the sounding key. The kinds: **pitch** a per-note pitch bend, ±48
semitones linear (`ZYNRING_UMP_BEND_SEMITONES`, centre 0x80000000), the offset from the note's own
key, absolute (0 at the note on); **pressure** a UMP poly pressure; **timbre** registered per-note
controller 74; each 0..1 over 32 bits. An id's expression records follow its note-on record; a
consumer drops one for an id it does not know. Pressure goes as UMP only (no poly pressure
records for a note's expression). A zone master's expression stays a channel message (MIDI 1.0,
`ZYNRING_MIDI_MASTER`). Vendored: third_party/zynring/zynring.h and zynmpe's new `mpe_ump.[ch]`
(third_party/zynmpe, the other eight files unchanged since 67c70ced9); `tests/vendored_test.py`
pins both READMEs' commits.

**Out** (host/linux/midicycle.cpp `placeExpression`, `ringExpression`; host/bsp/hostringexpr.h).
On the note ring's output (midi_out encoded `"ids"`, or the default with a ring attached) every
expression the audio thread places for a note with an id becomes a UMP record of that id at its
frame (`zynring_ump_expr_encode`, the kinds mapped 1:1): Lua's `midi.sendExpression`, a pattern
step's values and curves, the `{expression}` targets (mono and per-note, API 26), a followed
parent's values passed on to its children (API 27), and the poly pressure a preset sends or the
thru forwards for a note (its 7 bits as 0..1). The rules:

- **After its note on:** the output keeps the ids whose note-on record it wrote (256, an ended
  one's slot reused first, else the oldest). An expression for an id the ring has no note on for
  yet waits (32 ids, the latest value of each kind) and goes right after the note on, at its
  frame (`"waited"`); one whose note on does not come within 10 ms is dropped (`"unmatched"`).
  An expression for a note whose note off the ring has is not written (`"ended"`: a per-note
  envelope's release, which MPE keeps in the voice's tail, is not sent over the ring, as a
  consumer would drop it).
- **Frame-ordered:** records go out in the output's placing order (frames never go back), a
  note on's waiting expressions at its frame after it.
- **The clamp:** pitch beyond ±48 (Lua allows ±96) is written as ±48 and counted (`"clamped"`);
  pressure and timbre are 0..1 already.
- **The dedupe** (API 27) applies as before, before the ring: the same (id, kind, value) within a
  millisecond is a copy's and not written.
- **The JACK port** keeps MIDI 1.0 as today: pressure as poly aftertouch, pitch and timbre no
  bytes. A poly pressure with no id stays a MIDI 1.0 record.
- **The counters:** pitch and timbre on "ids" with a ring are no longer `expressionDropped`; they
  are ring records (`"ring"` `"records"`, of them `"expressions"`). Without a ring ("ids" alone,
  plain) they are dropped and counted as before.

**In** (`takeRingIn`, N2's cursor). A UMP record of the router's ring (`zynring_ump_expr_decode`)
is an expression of its id:

- **known ids only:** the cursor keeps the ids whose note-on record it read (their channel and
  key; ended by their note off, All Notes Off / All Sound Off on the channel, System Reset). A
  record for an id not sounding there is dropped (`"ringIn"` `"unknown"`); another UMP message,
  a reserved controller (#1, #7, #10, #11), `ZYNRING_MIDI_PARAM`: skipped (`"skipped"`);
- **a pressure with its port copy:** the router's JACK edge carries a note's pressure as poly
  pressure. A pressure record pairs with the port's poly pressure of its frame, its note's channel
  and key (each record once; the values' resolutions differ, so not by bytes): the port event is
  dropped as the record's copy (`"duplicates"`), the message comes as that poly pressure with
  the router's id and the record's value (`onAfterTouchPoly`, then `onNoteExpression`, the thru
  forwarding the poly pressure as before);
- **the rest** (pitch, timbre, a pressure without a port copy) is an expression without a
  message (length 0 in the input record, the note's channel and key with it): the firmware's
  tagged input queues it in its place among the source's messages (`hostMidiInTaggedExpression`,
  a message of no type, `MidiMessage::InvalidType`), processMidi hands it to
  `midi.onNoteExpression` only (`midiNoteExpressionIn`), and the router's thru passes it on where
  its note went (`hostNoteExpressionTo`: the thru's note keeps the input's id) unless the context
  turned the thru off (`midi.thru(false)`);
- **the follow table** (API 27) takes each of them as its parent's expression at its frame
  (`inputExpression`), so a child made from a router note follows the router's per-note pitch,
  pressure and timbre;
- **per-note modulation "in"** (API 26) keys its voices by the notes in, which N2's records give;
  the voices' values for such a note go out as above. A voice takes no expression in (there is no
  such source), unchanged.

**Stats** (anton_stats, a source's "jack" and "hostio"): `"ring"` `"expressions"`, `"clamped"`,
`"waited"`, `"unmatched"`, `"ended"`; `"ringIn"` `"expressions"`, `"unknown"`.

**API 28** (additive): the records above, the stats' members, anton.py's `ANTON_API_VERSION` 28.
Behaviour: on the ring a note's pressure is a UMP record, no longer a poly pressure record; a
note's pitch and timbre are written (they were dropped).

**Tests.**

- `build/note_expr_test` (ctest; tests/note_expr_test.c with tests/fixtures/noteexpr): a fake
  zynthian on both sides with zynthian's own code (the router's expression records made by
  zynmpe's `mpe_note_expr_to_ump`, Anton's decoded by `mpe_ump_to_note_expr`), through a host-I/O
  port:
  - in: a router note and its pitch 2.5, timbre 0.6, pressure 0.4 (with its port poly pressure)
    and 0.3 (without) into `midi.onNoteExpression` with the router's id and the records' values,
    one `onAfterTouchPoly`; an id never on and one ended: dropped, `"unknown"` 2, Lua none;
  - the round trip: the thru's note on Anton's ring with the router's id and its four
    expressions as UMP records after it (the poly pressure's 51/127);
  - follow: the router's pitch record passed on as its child's record (the child's id);
  - out: Lua's pitch 3.5, pressure 0.25, timbre 0.75, pitch 60, poly pressure 32 as five records
    byte for byte `zynring_ump_expr_encode`'s, after the note on, flags UMP only, the note's
    channel and key; the copy dropped (dedupe); the clamp counted; `expressionDropped`
    unchanged; no poly pressure record; the port's poly pressure, no bend or CC 74;
  - a free-running pattern's glide (0 -> 12) and pressure on each note, after its on, none after
    its off; a per-note pitch envelope's values after its note's on, none after its off (the
    release counted `"ended"`);
  - every record in frame order; no allocation and no lock inside the cycle.
- `build/ringexpr_unit_test` (ctest): hostringexpr.h's tables alone (the waiting expressions'
  latest value, their order at the note on, the deadline, the table full).
- `note_ring_test`, `thru_ids_test`: a note's pressure now a UMP record after its note on (Echo's
  and the thru's); nothing else changed in them. `note_ring_in_test` unchanged (MIDI 1.0 poly
  pressure records in still read: a router before N3).

**For zynthian's side.**

- Anton writes pitch, pressure and timbre for every note with an id on its ring, at frames, after
  the note on; nothing after the note off (a per-note envelope's release tail is not sent).
- Anton reads the router's expression records for the notes it read the note on of; a pressure
  record pairs with the JACK edge's poly pressure by frame, channel and key (the router should
  keep sending that poly pressure at the record's frame, or none: both work).
- The thru passes a router note's expression records on as Anton's records of the router's id.
- `ZYNRING_MIDI_PARAM` is not written and is skipped in.

**Open (N3).** A pitch, timbre or pressure-only expression into the standalone or the sims (no
ring there: no change); the expander's REPLAY history for Anton's records is zynthian's.

## As built: children after their parent's end (API 28; 2026-12-25)

**The finding** (zynthian's end-to-end tests of master 444d61f, scenario 101): when the key MPE
Arp holds is released, an arp step at or just after the release still went out, either as a note
on and its note off at one frame (a new id, the held note its parent: a synth still strikes it),
or as a short note without the held note's pitch. The cause: a free-running pattern's steps go to
the host up to 30 ms ahead (the timed output's lookahead), so the steps made before the firmware
took the note off were the audio thread's already; the pattern's stop then sent their note offs
at once, stamped no earlier than the last stamp (the step's own time: one frame). And the follow
table let an ended parent go at the end of the cycle its note off came in, while the children the
firmware had made before that note off reach the outputs a firmware path later (two periods and
the firmware's own delay, ~530-650 frames at 256): they found no parent and started without its
values.

**The rule** (the audio thread, at placing; host/bsp/hostfollow.h `HostFollow::afterEnd`,
host/linux/midicycle.cpp `afterParentEnd`):

- **The parent's end** is its note off's time on the firmware's timeline, the time the input stage
  gives the message (`inputNoteOff(id, timeUs)`), mapped onto the cycle the child is placed in as
  the outputs map what the firmware sends (`hostFollowFrameOf`: frame 0 at cycleStart - latency):
  the frame a message the firmware sent at the note off's time lands on.
- **Not placed:** a note on with a parent and the "during the parent's life" mode (no REPLAY
  flag) whose own frame (its time's, before any clamping to the output's last frame) is **at or
  after** its parent's end. Its paired note off and any poly pressure of its id on that output are
  not placed either, nor its expressions (as a note on dropped for a transport position left, API
  26: `expressionOrphaned`). Each output decides for itself (the same answer: the same times).
  Before the dedupe, so a dropped child takes no id there.
- **Exempt:** a REPLAY child (an echo: made to play after its parent), a note without a parent,
  a child of a parent the source has not seen end (any parent that is not a note that came in on
  its tagged input: the standalone's and the sims' notes, a note the preset sent).
- **Alive before its end** (b): an ended parent's slot (its latest values) stays in the table
  until the outputs' time has passed its end by `hostFollowHoldUs` (20 ms) and it has no children,
  so a child placed before the end gets the parent's starting values even when the note off was
  taken cycles before (or in the same cycle). The ends of the latest 64 ended parents are kept
  apart from the slots (a ring), for the rule above after a slot went; a note on of the same id
  again un-ends it.
- **The firmware's side** (c; firmware-mk1/apps/controller/src/Lua/luaPattern.cpp
  `pattern_parentEnded`): a step whose **own** parent ended (the arp's steps) is a rest
  (`Step::parentGone`) until it is set again (`fill`, `step`: MPE Arp's script fills the steps
  again a millisecond later), and the note ons made from it and not sent yet are dropped; a
  pattern's own `parent` (a transposed pattern) plays on without one, as before. What the firmware
  handed to the host ahead before it took the note off is the audio thread's to drop.

**Stats:** anton_stats, a source's "jack" and "hostio" `"follow"` `"afterEnd"` (note ons not
placed, an output each), `"afterEndOffs"` (their note offs); "modulation" (and
`modulation.stats()`) `"afterParent"` (steps not made and note ons not sent, their step's parent
ended).

**API 28** (unreleased; no new number): the stats' members above. Behaviour: such children are
not placed (they were, as on-off pairs at one frame or without the parent's values).

**Tests.**

- `build/follow_unit_test` (ctest; tests/follow_unit_test.cpp): `HostFollow` alone, frame by
  frame: a note off at cycle 10 frame 100, its end at cycle 12 frame 100 on the outputs; a child
  one frame before it plays and starts at the parent's pitch (the note off taken two cycles
  before), one exactly at it and one a frame after are not placed, a later cycle's neither; a
  REPLAY child, a note without a parent, a parent not ended: placed; the slot let go 20 ms past
  the end; the end still known after; the id again not ended; a second note off keeps the first.
- `build/follow_rt_test` (ctest): after the stress, MPE Arp (32 steps a second, encoded mpe, two
  outputs into the chain) over one held note gliding to +2 semitones, released after 36 holds
  that sweep the release across the step: no arp note with its note on and off at one frame,
  every arp note's bend right after its note on the held note's (8533), no note off without its
  note on, the dropped ones counted with their offs, "afterParent" reported. Without the change:
  18 on-off pairs at one frame and 36 notes without the pitch.
- `build/note_expr_test` (ctest): the same through the note ring: a free-running pattern
  (tests/fixtures/noteexpr, channel 6: one step an octave up made from the router note, following
  it, started at its note on and stopped at its off) over 24 router notes with a pitch record
  2.0, the holds sweeping the step: no child with its note on and off record at one frame, every
  child's pitch record 2.0 at its note on's frame, a note off for each, the dropped ones counted
  (none of their records on the ring). Without the change: 9 pairs at one frame, 22 children
  without the pitch.

## As built: MPE zones from the router's marks (API 28; 2026-12-25)

zynthian's router marks the note ring's records of an MPE device: `ZYNRING_MIDI_MPE` (the source
is an MPE device: a member channel's message) and `ZYNRING_MIDI_MASTER` (a zone's master
channel's: it applies to all its notes). Anton's input decoder (host/bsp/hostmpe.h
`HostMpeDecoder`, the audio thread's input stage) takes them, so an MPE device behind zynthian's
router decodes with no port-map zone setting and no MCM:

- a record flagged **MASTER** (with MPE or alone) on channel 1 or 16: its zone becomes known
  (zynmpe's `mpe_zones_mark`: 15 members, or what the other zone leaves); its bend, pressure and
  CCs are the zone's, no note's (the message as it is, as for any zone master);
- a record flagged **MPE** (not MASTER): its channel becomes a member channel (the members' bend
  range, 48 semitones by default), before the message is decoded; its note ons are member notes,
  its bend, channel pressure and CC 74 the expression of the channel's newest note (that note's id:
  the record's);
- the marks are taken before the message decodes, from the record whose port copy pairs with the
  JACK event (N2's duplicate rule) or the record alone; a port event without a record carries none.

**Which wins:** the router's marks, where they say something (the router knows its device): a
marked channel takes its role on top of the port map's zones (`"inputs".ID."mpe"`) or a learned
MCM, and even with the port map's decoding `"off"`. Unmarked messages follow the zones as they
are then (a channel keeps the role a mark gave it); a change of the port map's settings sets the
zones afresh.

**The master's messages followed** (API 28, after a user's test: a keygrid in channel mode, every
note and its bend on channel 1, all flagged MASTER): a master's bend, channel pressure and CC 74 are
no note's, so the follow table takes them as the zone's **channel-wide** values (host/bsp/
hostmpe.h `HostMpeWide`, hostfollow.h `inputWide`): every parent of the zone (its member notes and
the notes played on the master channel) passes them on to its children, pitch added to the
parent's own per-note pitch, pressure and timbre where the parent has none of its own. A plain
channel's (an input not MPE there) likewise, that channel's parents only. The bend's range is the
channel's in zynmpe (`bend_range`: the master's from the port map's `masterBendRange`, 2 by
default, until RPN 0 on the channel). docs/modulation.md "Parents followed".

**Stats:** anton_stats, a source's "jack" and "hostio" `"mpe"` `"in"` `"marked"` (the channels
whose role a mark set); `"follow"` `"wide"` (channel-wide values taken in), `"wideEvicted"`.

**Tests:** `build/note_ring_in_test` (ctest), before any zone is set or learned: an unmarked
member-channel bend no note's expression; marked MPE, a note on channel 8 with the router's id and
its bend (+6 over 48), channel pressure and CC 74 the note's pitch, pressure, timbre in
`midi.onNoteExpression`; a bend marked MASTER on channel 1 no note's, the lower zone known from it
(`"zones"` 15, `"marked"` 2); with the port map's `"mpe": "off"`, a marked note's bend still its
pitch (+12). `build/follow_wide_test` (ctest): MPE Arp fed as zynthian feeds it in channel mode (RPN 0 of
2, the held note and its bends on channel 1, every record MASTER-flagged): every arp note at
exactly the master's semitones (+1, -0.5, +1.5), through the ring's UMP records and encoded mpe.

**For zynthian's side:** mark every record of an MPE device (MPE on its member channels' records,
MASTER on its master's): Anton needs no zone in its port map for a chain fed by the router.
