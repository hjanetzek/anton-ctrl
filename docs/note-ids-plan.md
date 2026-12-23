# Plan: note ids in Anton (zynthian's zynring v2, origin 4)

Status: plan (2026-12-23); N1 built with docs/mpe-plan.md phase A (API 22: its "As built";
the output ring, ids and parents, FIFO note offs, REPLAY, flag 0x20, in zynring.h since
zynthian-ui dd089e48e). N2-N4 open. The zynthian side: zynthian-stuff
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
  then Anton sends none per note (or MPE, §5).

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
