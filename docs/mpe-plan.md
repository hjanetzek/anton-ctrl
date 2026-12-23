# Plan: MPE and per-note expression in Anton

Status: plan (2026-12-23), approved by the owner; phase A started (API 22, branch `wip/mpe-a`). Related: docs/note-ids-plan.md (N1/N2), docs/native-timing-plan.md (T1/T2, the timed output this builds on); zynmpe is zynthian-ui `zynlibs/zynmpe`, extracted from zynmod by electra-engine.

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
