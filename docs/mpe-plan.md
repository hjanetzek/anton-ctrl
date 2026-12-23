# Plan: MPE and per-note expression in Anton

Status: plan (2026-12-23), approved by the owner; phase A built (API 22, branch `wip/mpe-a`: "As built (phase A)" below). Related: docs/note-ids-plan.md (N1/N2), docs/native-timing-plan.md (T1/T2, the timed output this builds on); zynmpe is zynthian-ui `zynlibs/zynmpe`, extracted from zynmod by electra-engine.

One note model for the standalone and zynthian. zynmpe (zones, decode, alloc, encode) is vendored when electra-engine has a first API; everything in phase A is built against interfaces and doesn't wait for it.

## Phase A: buildable now, without zynmpe
- **A1. Note events through MidiCycle:**
  - the in/out ring records gain a note id and an expression record kind (id, pitch/pressure/timbre, value);
  - the firmware's MIDI path carries them (host builds only): `schedule_onMidiMessage`, `modulation_onMidi`, `pattern_onMidi`, the stamping;
  - RT-safe, fixed size.
- **A2. Ids:**
  - outputs get ids on the firmware thread at the send (Lua needs the id at once), with a per-source table and FIFO note offs (oldest sounding of the key);
  - inputs get ids in the audio thread (stand-ins until N2);
  - the plain decoder maps poly aftertouch to pressure expression now.
- **A3. Lua API** (additions, mk2 scripts unchanged; LUA-API.md "Anton extensions"):
  - `midi.onNoteOn/Off(..., id)`, `midi.onNoteExpression(id, kind, value)`;
  - `midi.sendNoteOn` answers an id; `midi.sendExpression(id, kind, value)`;
  - `midi.parent(id [, {replay = true}])`.
- **A4. An encoder interface per output, chosen in the audio thread:**
  - "plain" now: notes as is, pressure as poly aftertouch, other expression dropped and counted;
  - "zynring" (N1) slots in next to it;
  - "mpe" from zynmpe in B3.
- **A5. Port map:** a route attribute `encoding = plain | mpe | ids`, stored and shown (mpe falls back to plain until B3, ids until N1z).
- **A6. Patterns and modulation:**
  - per-step expression values and curves (bend, pressure, timbre) sent with the step's note id;
  - a modulation target `{ expression = kind }` for the notes a pattern plays.
- **A7. Example presets** (presets/MPE/, tools/make_presets.py), built now and tested in the sim with the plain encoder:
  - MPE Monitor (notes, ids, expression received);
  - Expressive Steps;
  - MPE Arp ("during the parent's life");
  - Echo ("from the parent's start").
- **A8. Groundwork for B:**
  - a `third_party/zynmpe` slot and a byte-identity test (skipped without a zynthian-ui checkout);
  - generated MPE test streams as fixtures: zones, MCM, glides, same-pitch notes, overflow beyond 15 voices.
- **N1 (note-ids-plan)** fits here too: the zynring writer is one more encoder (A4); N2 is the input cursor.

## Phase B: with zynmpe
- **B1.** Vendor it; CMake; the identity test live.
- **B2.** Decoding in the audio thread's input stage: zones per port, set or learned from MCM, master channel global, expression to the note's id.
- **B3.** Encoding in the audio thread at placing (all of an output's messages in frame order): MCM, RPN 0 bend range, the allocator (15 voices, release tails, stealing).
- **B4.** VM tests (Arch, jackd2): an MPE stream in → MPE Monitor; Expressive Steps and Echo → Surge XT (CLAP/MPE); timing on the frame grid as T5.

## Phase C: zynthian
- N1z (electra-engine registers the ring), N2 (received ids, exact parents).
- Expression records once zynthian has the kind; until then expression to zynthian as MPE into an expander set to "MPE controller input".

## Open
- The API number for phase A (the next free one at merge; tell zynthian-host).
- The standalone's default encoding for presets that send expression (mpe or plain).
- The bend range per zone: from RPN 0 sent by the device, or a preset or route setting.
- A per-voice envelope in Anton for the standalone (no zynmod there): in scope or not.

## As built (phase A, API 22; 2026-12-23)

**The ids** (host/bsp/hostnotes.h, hostmidi.cpp). zynthian's form, origin 4; the counter's
bit 27 tells the two producers apart, so neither locks against the other: clear for the notes
the firmware sends (`hostNoteIdOut`, firmware thread), set for the input stage's stand-ins
(`hostNoteIdIn`, an atomic: the audio threads and the firmware's delivery). `HostNoteTable`
(fixed size, one thread each): the notes sounding per (group, channel, key), a note off the
oldest (FIFO), poly pressure the newest, All Notes Off / All Sound Off end the channel's. The
**plain decoder** (`hostNoteDecodePlain`): a note on a new id, an off its key's oldest, poly
pressure the newest's id and a pressure expression (value / 127).

**Out** (A2). A sender that knows the note's id says so around its send
(`MidiSendNoteScope`, MidiOwner.h `midiSendNote`: id, parent, flags): midi.sendNoteOn (the id
answered at once, the context's `midi.parent` with it), a pattern's note on and off, a held
midi.at message (its meta kept with it). Stamped sends reach the sink at once (`sendAt`) and
take it there; sends through the firmware's port buffers (USB, the UARTs) are noted when they
leave MidiOutput (`midiNoteSentHook`, one entry per note, its sink ports together, 200 ms) and
met again as their bytes come out of each port (`noteMetaOut`). Every note on reaching the sink
gets an id (the sender's, else a new one), recorded per source and sink port; its off and poly
pressure find theirs. The sink reads it (`hostMidiOutputNote`), and so does
`MidiCycle::sendRouted` (the record's `noteId`, `parent`, `noteFlags`).

**Expressions** (A1, A3). `hostNoteExpression(tag, id, kind, value, time)`: to every sink port
the note sounds on (the note's channel and key with it), through the expression sink
(`hostMidiSetExpressionSink`: host/linux/midi.cpp, which hands it to the standalone's JACK client
and to the taps that take expressions, the library's `expressionTap`, routed by the port map as
the note's output, and in the plain encoding to those that take bytes only: ALSA, the control
port's log, the sims). A note still in the port buffers is let out first (a flush); one not out
yet (a busy DIN line) gets it when it comes, within a second; a note neither sounding nor on its
way: false. Stamped (a pattern's, a held midi.at's) it goes to the made-ahead ring (key 0, never
revised), at once otherwise. `hostNoteExpressionAll`: every note a context sounds (the
modulation's target).

**In** (A1, A2). MidiCycle's input stage (the audio thread) runs the plain decoder per port and
carries the id and expression in the input record; the delivery thread passes them to the
tagged input (`hostMidiInTaggedNote`), the firmware's `MidiMessageTransport` (`noteId`,
`exprKind`, `exprValue`) and processMidi's `MidiInNoteScope` (`midiInNoteId`,
`midiInExprKind`, `midiInExprValue`), which the dispatch reads: the trailing id of
midi.onNoteOn/Off/onAfterTouchPoly, `midi.onNoteExpression` after the message's own callback
(poly pressure; bend, channel pressure and CC dispatch it too, for B2's decoder), and
`schedule_onMidiMessage`, `modulation_onMidi`, `pattern_onMidi` beside them (the globals: no
signature changed). What arrives without an id (the standalone's input, ALSA, the control
port's virtual cables: bytes through the USB packets) gets one from the same decoder at
processMidi (`hostNoteIdsInput`, the firmware thread's table), so the sims see ids too.

**The encoders** (A4, A5, N1; host/linux/midicycle.cpp). Each output's encoding
(`MidiCycle::setEncoding`, from the port map's `encoding`: 0 default, 1 plain, 2 mpe, 3 ids),
applied by the audio thread as it places each record at its frame: an expression record
(`exprKind`, no bytes) as poly pressure on the note's channel and key (plain, mpe, ids), pitch
and timbre dropped and counted (`expressionDropped`); for midi_out (the chain's, the host-I/O
port's one output) and an output encoded ids (or the default with a ring), each placed message
also into the note ring (`zynring_midi_push`: its frame, id, parent, flags; zmip, zmop 0xFF; the
source channel and key; only while a cursor is live; `zynring_watchdog` once a cycle). The ring
is taken at each cycle's start (`setNoteRings` waits until no cycle uses the old one, at most a
second). anton_source_note_rings checks it (zynring_check: version 2, 32-byte records).

**Patterns and modulation** (A6). A step's `pitch` (`bend`), `pressure`, `timbre`: a value or a
2-4 point curve over the note (docs/patterns.md "Note ids and expression"); the modulation target
`{ expression = kind [, range] [, rate] }` (docs/modulation.md "Expression targets").

**The presets** (A7): presets/MPE (tools/make_presets.py, tools/presets/mpe*.lua, echo.lua,
expressive_steps.lua; presets/README.md "MPE"). MPE Arp and Echo do in Lua what a host
following parents would do with plain MIDI (the held note's expression onto its arp notes, the
note's replayed onto its echoes; Echo by midi.at, so 32 schedule slots do not limit it).

**Groundwork for B** (A8): third_party/zynmpe (a README; filled from zynthian-ui), the
identity test `tests/vendored_test.py` (zynring.h now, zynmpe's files once there; a skip
without a zynthian-ui checkout), the MPE streams `tests/fixtures/mpe` with their expected
notes and expressions (`tools/make_mpe_fixtures.py`, ctest `mpe_fixtures_test`).

**Tests.** `tests/mpe.sim` (the four presets in the sim: ids in, FIFO offs, poly pressure to the
newest, Thru's parents, midi.sendExpression's answers, a pattern step's curve through p:render
and on MIDI clock, the arp's parents and forwarded pressure, the echoes and their replayed
pressure); `build/note_ring_test` (ctest; CI arch and alpine: Echo through a host-I/O port, a
fake zynring reader: a record per message on the chain's output at its frame, the ids,
parents, REPLAY, the offs' and poly pressures' ids; plain and mpe write none, ids again; the
detach; a stalled cursor evicted; the stats); the rest of the suites unchanged.

**Constants zynthian's zynring.h does not have yet:** `ZYNRING_MIDI_REPLAY 0x20` (a record
flag beside DERIVED: the derived note takes its parent's modulation from the parent's start;
none: during its life). Anton defines it in host/linux/midicycle.cpp when zynring.h does not,
and exports it as `ANTON_ZYNRING_MIDI_REPLAY` (include/anton.h). `ZYNRING_ID_ANTON` (4) is
there.

**Open (phase A).**
- The default encoding with a ring attached is "ids" (an attached ring is written without a
  port map saying so); the standalone's default without one stays plain (the plan's open point
  2 for MPE).
- The modulation's expression target is sent at the tick, not made ahead to the MIDI horizon.
- The arp generator's and held-note patterns' parents: built with N2 (API 23,
  docs/note-ids-plan.md "As built (N2)": the held notes keep their ids, `arp`'s steps and a
  pattern's `parent`).
- Expressions over the ring (N3: zynthian's expression record kind); until then pitch and
  timbre reach zynthian only through MPE (B3).
- The standalone's input ids are given at the firmware's delivery (its JACK client hands bytes
  to the board's ports), the library's in the audio thread.
