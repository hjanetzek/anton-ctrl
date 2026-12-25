# Plan: MPE and per-note expression in Anton

Status: plan (2026-12-23), approved by the owner; phase A built (API 22, branch `wip/mpe-a`: "As built (phase A)" below); phase B built (API 24, branch `wip/mpe-b`: "As built (phase B)" below); per-note modulation and the expression target made ahead built (API 26, branch `wip/per-note-mod`: "As built (per-note modulation)" below). Parents followed in the audio thread, one note on per id and MPE Arp on the engine's arp built (API 27, branch `wip/arp-follow`: "As built (parents followed)" below). Related: docs/note-ids-plan.md (N1/N2), docs/native-timing-plan.md (T1/T2, the timed output this builds on); zynmpe is zynthian-ui `zynlibs/zynmpe`, extracted from zynmod by electra-engine.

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
- ~~The API number for phase A~~ (22).
- The standalone's default encoding for presets that send expression (mpe or plain): **plain**
  until the owner decides otherwise (phase B: `--mpe-out` turns MPE on per port).
- ~~The bend range per zone~~: decided with phase B (below, "The bend ranges").
- ~~A per-voice envelope in Anton for the standalone (no zynmod there)~~: built (API 26, "As
  built (per-note modulation)" below).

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
- ~~The modulation's expression target is sent at the tick, not made ahead to the MIDI
  horizon~~: made ahead (API 26, below).
- The arp generator's and held-note patterns' parents: built with N2 (API 23,
  docs/note-ids-plan.md "As built (N2)": the held notes keep their ids, `arp`'s steps and a
  pattern's `parent`).
- ~~Expressions over the ring (N3: zynthian's expression record kind)~~: built (API 28,
  docs/note-ids-plan.md "As built (N3)").
- The standalone's input ids are given at the firmware's delivery (its JACK client hands bytes
  to the board's ports), the library's in the audio thread.

## As built (phase B, API 24; 2026-12-23)

**B1, zynmpe vendored.** `third_party/zynmpe/` holds zynthian-ui's `zynlibs/zynmpe/*.c|*.h` at
commit 67c70ced9 (`git show`, byte for byte; never edited here; first 8e79c5ba3, re-vendored for
zynmpe's fixes of the findings below), built into the board layer
(CMakeLists.txt `ZYNMPE_SOURCES`, `-w`). `tests/vendored_test.py` compares them with that commit
when the zynthian-ui checkout has it (else its working tree) and says so when the working tree has
moved on. The glue is `host/bsp/hostmpe.h` (`HostMpeDecoder`, `HostMpeEncoder`, the settings
packed in a word so that one atomic store hands them to the audio thread).

**B2, decoding.** Each input port (the board's five) has an `mpe_decoder` (`MPE_DEC_NOTES`, no
`MPE_DEC_STANDINS`: Anton gives the ids):

- **Where:** the library's sources (JACK client, host-I/O port: the tagged input) in the audio
  thread's input stage, in time order after the cycle's sort, so a router record and a port event
  of one port decode in their order; the standalone (and ALSA, the control port's cables: bytes
  without an id) at the firmware's delivery (`hostNoteIdsInput`, the firmware thread, one decoder
  per interface and port; TaskReadMidi now hands it bend and channel pressure too).
- **Ids:** every channel message goes in with the id the input stage gave it: a ring record's
  (N2: zynthian's) or the plain decoder's stand-in (origin 4, the input bit, Anton's counters), so
  zynmpe's note table keys the same ids Lua sees; **a record's id wins**, the decoder only adds the
  expression. The plain decoder's FIFO table stays the one that gives ids (and poly pressure).
- **Expression:** a member channel's pitch bend, channel pressure and CC 74 are an expression of
  the **newest** note sounding on that channel (the fixtures' model: a sender that reuses a
  channel without a note off has moved on to the new note), carried in the input record (`noteId`,
  `exprKind`, `exprValue`) to `midi.onNoteExpression` after the message's own callback (unchanged:
  `onPitchBend` etc. still get the bytes). Pitch is the bend in semitones over the channel's range;
  pressure and timbre value / 127. A **master** channel's stay the zone's: no note's expression,
  the message as it is (global per zone). Plain channels as before. A note's starting values (the
  channel's values before its note on, zynmpe's `on` events) are not delivered: one expression per
  input message (open, below).
- **Zones:** learned from the MCM by default (`learn`), or set per input: the port map's
  `"inputs".ID."mpe"`: `"learn"`, `"off"` (plain MIDI only), `"lower"` / `"upper"` (15 members),
  `"both"` (7 + 7), or `{"lower": n, "upper": n, "learn": bool, "bendRange": st,
  "masterBendRange": st}`; the standalone's `--mpe-in`. Without an MCM and with the default nothing
  changes. Since API 28 also from zynthian's router's marks on the note ring's records
  (`ZYNRING_MIDI_MPE`: a member channel's message, `ZYNRING_MIDI_MASTER`: a zone master's), which
  win over the port map where they say something (docs/note-ids-plan.md "As built: MPE zones from
  the router's marks").
- **zynmpe's readings, as they are** (since 67c70ced9; the glue's workarounds of 8e79c5ba3 are
  gone): RPN 0 on a member channel sets the bend range of every member channel of its zone (MPE
  1.0 §2.4; `mcm_changes.json`'s case), All Notes Off / All Sound Off on a member or plain channel
  end that channel's notes, on a zone's master the zone's (the decoder is fed them now), and the
  `zoneChanges` count is the decoder's `MPE_EV_ZONES` with `MPE_CC_ZONES` (no comparing the zones
  before and after). `tests/mpe.sim` checks a member's and the master's All Notes Off.
- **Tests:** `tests/mpe_test.py` (ctest, CI arch and alpine) feeds each `tests/fixtures/mpe/*.json`
  stream into Port 1 of `tests/fixtures/mpethru` through a host-I/O port, at its frames and at real
  time, and compares what Lua gets with the fixture: the notes (key, channel, velocity) in order,
  each its own stand-in id on and off, each note's expressions in order (within 0.0015), none
  stray, none from a master or plain channel; the input settings ("off", "lower" without an MCM, a
  24-semitone range, the refusals). `note_ring_in_test` (CI): a router record's note on a member
  channel and the member's bend and pressure (records and port copies): the router's id with its
  pitch and pressure, the master's bend no note's, a port-only note's stand-in with its CC 74.
  `tests/mpe.sim`: the standalone's decoding at the firmware's delivery (MPE Monitor: an MCM, two
  notes, their bend, pressure, timbre, the master's bend, RPN 0 on a member for the zone).

**B3, encoding.** The port map's `"encoding": "mpe"` is built: an `HostMpeEncoder` per output (the
board's five, the USB HOST ports, midi_out), in the audio thread **at placing**, so all of an
output's messages stay in frame order:

- **The zone:** `"outputs".ID."mpe"`: `{"zone": "lower"|"upper", "members": 1-15, "bendRange":
  0-96, "masterBendRange": 0-96, "sendBendRange": bool, "choke": bool, "release": ms}`, defaults
  lower, 15, 48, 2, true, false, 500; the standalone's `--mpe-out NAME[:SPEC]`. midi_out (the chain's)
  takes the settings of the lowest port encoded mpe. The upper zone is zynmpe's lower-zone encoding
  is zynmpe's (`mpe_encode_set_zone`: the MCM on 16, voice v on channel 15 - v; the master's
  messages through `mpe_pass_master` onto `mpe_encode_master`), no mirroring in the glue.
- **The setup:** at the first cycle an output encodes mpe (the encoding turned on, a client
  started) and after a change of zone, voices or bend ranges: the MCM and the null RPN, then RPN 0
  (semitones, cents, null RPN) on the master and each member channel, at frame 0, before the
  cycle's other messages (`mpe_encode_setup`, ~100 messages).
- **Notes:** zynmpe's poly allocator (`zm_alloc_*`, `members` voices, keyed by the notes' ids: the
  ids the sink gave each note, so two notes of one key stay two voices): a note on takes the oldest
  free voice, else the oldest releasing one, else steals the oldest note (its note off first,
  velocity 64; with `choke` CC 120 on the member channel before the new note, also for a voice
  taken while releasing). A released voice stays "releasing" for its **tail** (`release`, 500 ms)
  and is free after it (`zm_alloc_end` at the first cycle past it). The member channel is put at
  rest before a new note (bend centred, pressure 0, CC 74 64 when it was moved). Note offs by id
  (else the key's oldest). The sustain pedal (CC 64) holds the voices and goes to the master
  channel; All Notes Off / All Sound Off from the preset release that channel's notes' voices.
- **Expression, frame-accurate:** a note's pitch (semitones off its key) becomes its member
  channel's bend over the members' range (14 bits), pressure channel pressure, timbre CC 74, at
  the expression's frame (a pattern's stamped curve, a `midi.at` replay, the modulation's target);
  a value the channel has already is not sent again (zynmod's `last_sent`); an expression for a
  note without a voice (ended, stolen) is counted (`unmatched`). Poly pressure the preset sends is
  its note's member channel's pressure.
- **The rest:** other channel messages (CCs, program change, bend and pressure without a note) on
  the zone's master channel (`mpe_pass_master`, re-channelled); system messages and SysEx as they
  are. A message that finds no room in the cycle's buffer is dropped and counted (`dropped`): the
  encoder's state has moved on, so it is not retried.
- **A preset's end, suspend or reset:** the firmware sends its sounding notes' offs with their ids
  (patterns at suspend and stop, `midi.at`'s held note offs at the end: phase A's rules), and each
  releases its voice, free after its tail. The output leaving mpe (the port map), a new zone or
  voice count, or a System Reset the preset sends: every sounding note off on its member channel
  and every member's bend centred (`mpe_encode_end`), the allocator afresh, the setup again when
  mpe resumes. A source's client stopped: nothing more is sent (no cycle); started again: afresh,
  with the setup. A note a script started and never ends keeps its voice until it is stolen.
- **Stats** (anton_stats, each source's "jack" and "hostio"): `"mpe": {"in": {"expressions",
  "zoneChanges", "zones"}, "out": {"active", "notes", "steals", "setups", "expressions",
  "unmatched", "ends", "freed", "dropped"}}`; the settings under "ports"; "noteIds"
  `mpeExpressionsIn`, `mpeZoneChanges` (the firmware's decoding).

**The bend ranges (the plan's open point, decided):** members 48 semitones, the master 2 (MPE's
defaults) in and out. In: the device's RPN 0 overrides them (a member's for its zone, the
master's for the master), and the route can set them (`"inputs".ID."mpe"."bendRange"`,
`"masterBendRange"`). Out: the route's (`"outputs".ID."mpe"."bendRange"`, `"masterBendRange"`),
sent to the synth as RPN 0 after the MCM (`"sendBendRange": false` leaves the synth's own). A
preset does not set them.

**B4, tests.**

- **RT:** `note_ring_in_test`'s cycles now include MPE decoding (records and port events) and an
  output encoded mpe; no allocation and no lock inside the cycle (tests/rt_inside.h; CI arch).
  The decoder and encoder are fixed size (the events of one message on the stack, the encoder's
  messages in the client's array).
- **Round trips** (`tests/mpe_test.py`): each fixture's stream in, mpethru's thru out on an output
  encoded mpe, read back with the fixtures' reference model: the notes (key, velocity) in order,
  each on a member channel, each note's expressions as they came in (within 14-bit bend and 7-bit
  quantisation, repeats of what the channel had left out); the setup first; the zone settings
  (upper: MCM on 16, members 15 down, a 24-semitone range scaling the bends), steals (3 members,
  the fourth note: the oldest's off, CC 120, the new note), the tail (a voice taken while
  releasing chokes, after its tail not), the end (mpe -> plain: the notes off, the 15 bends
  centred).
- **The MPE presets encoded mpe** (`tests/mpe_test.py`, host-I/O, the host's transport): Expressive
  Steps' notes on member channels, each on the 1/16 grid (worst 0.00 frames), its glides, swells
  and timbre LFO as member bends, pressure and CC 74, no poly pressure, no member channel with two
  notes; Echo with an MPE note in: the note and its echoes each on its own member channel with the
  note's pressure replayed, the echoes 250 ms apart (12000 frames, within the script's cycle
  jitter: 11997-12001).
- **JACK, in the Arch VM** (`tests/mpe_jack_test.py --jack`, `tools/vm-test.sh mpe`):
an Arch VM of the zynthian image (arch-zynthian-20261222, 4 vCPUs, jackd2's dummy driver at
  48 kHz, 256 frames), the sources' own JACK clients, build/jacktest playing the streams into
  `Port 1 in` at their frames (`--play`) and reading `midi_out` with each event's frame and its
  time on the server's clock (`--times`), as T5:
  - every fixture through mpethru's client: Lua's notes, ids and expressions as the fixture's;
    out encoded mpe (the setup as the port map turns it on), every note on a member channel with
    its expressions; the thru's latency (in, the firmware thread, out) 16.4-18.9 ms, the
    firmware's, not the frame placing's;
  - Expressive Steps encoded mpe on the JACK transport (jacktest the timebase master, 120 BPM):
    14-16 note ons after the first beat, each on the 1/16 grid: **worst 0.00 frames** in four of
    five runs, 3.00 frames (62.5 us) in the one after the quick set's other suites (the master's
    BBT in ticks of 12.5 frames; pattern_test.py's bounds, 1 ms and a median of 0.1 ms, are the
    check); bends, pressure and CC 74 on the notes' member channels; `unmatched` ~12 % of its
    expressions (the timbre LFO's, sent at the tick to every note the host counts as sounding,
    which includes notes made ahead whose on or off is not at that frame: no voice there, not
    sent; the plan's open point on making that target ahead);
  - Echo encoded mpe, an MPE note in: the note and its three echoes on member channels 2-5, the
    note's pressure on each; the echoes' onsets **249.976 / 249.984 ms** apart on the server's
    clock (11999 frames each; within 0.04 ms of 250 in five runs: 249.965-250.005);
  - the standalone (`build/anton --midi jack --mpe-out port1`, mpethru): `lower_zone.json` in,
    decoded at the firmware's delivery, out on member channels 2 and 3 with each note's
    expressions;
  - **Surge XT** (the image's `surge-xt-lv2` 1.3.4 under zynthian's `jalv`, its audio recorded by
    build/jackrec): mpethru's MPE out with a 24-semitone member range plays A4 (**440.1 Hz**
    measured) and its member channel's bend of +12 semitones (input: +12 over 48) sounds an
    octave up (**879.7 Hz, 11.99 semitones**): Surge XT takes the MCM and the RPN 0 the setup
    sends (a plain synth would bend 1 semitone, one ignoring RPN 0 24); Expressive Steps and Echo
    sound each note on it (rms 0.079-0.082, silence before). No xrun, no MPE message without room.
  - The quick set's other suites (anton, anton-jack, modulation, pattern, timing, presets,
    widget, engine, jack, grid) pass in the same VM with this branch.

## Open (phase B)

- The standalone's default encoding for presets that send expression stays **plain** (the
  owner's to decide); `--mpe-out` turns MPE on per port.
- A note's starting expression (the member channel's bend, pressure and timbre sent before its
  note on, zynmpe's `on` events) is not delivered to Lua: the input record carries one expression
  per message. A sender that sends them after the note on (most do for pressure and timbre) is
  unaffected; a bend sent before the note on reaches Lua as the channel's `onPitchBend` only.
- The library's port map is per source; zynthian's chains reach Anton through Port 1 with the
  router's own MPE handling (fixed zones in a chain return, docs/note-ids-plan.md §1): MPE into an
  Anton chain decodes as above when the router passes the member channels unchanged; since API 28
  the router's marks on its ring records (MPE, MASTER) give the zones without a port-map
  setting.
- midi_out with two ports encoded mpe shares one encoder (one allocator, the lowest port's zone):
  two MPE streams merged onto one output.
- Expressions over the note ring: N3 (API 28, docs/note-ids-plan.md "As built (N3)"); MPE into
  zynthian's expander (phase C) unchanged.

## As built (per-note modulation, API 26; 2026-12-24)

The plan's open point "a per-voice envelope in Anton for the standalone" and phase A's "the
expression target made ahead": docs/modulation.md "Expression targets" and "Per-note
modulation", LUA-API.md, include/anton.h API 26.

- **Per-note modulation:** `modulation.envelope{ perNote = true, notes = "in" | "out" |
  "both", ... }` and `modulation.lfo{ perNote = true, ... }`: 16 voices a modulation keyed by
  note ids (the notes in, the thru keeping their ids since API 25; the notes the preset sends,
  told by the host as they reach the output, `modulation_noteOut`), each its note's own curve
  from its note on (velocity), released by its own off, freed after its release, the oldest
  released voice stolen first; the values only to its note (`hostNoteExpressionTo`, by id,
  through its release: the host keeps the notes ended lately), made ahead under the voice's own
  key (257-512), never before the note's on. `m:voices()`, `m:valueAt(ms, id)`.
- **The `{expression}` target made ahead** (mono): at each tick to the MIDI horizon, each value to
  the notes sounding at its time (the engine's note lines: each note's on and off as the host
  sent it, stamps included), revised by a note on or off at a time already made.
- **The encoder (B3), two rules:** an expression for a note without a voice yet waits for its
  note's on (at most 10 ms; then it is unmatched), the latest of each kind, and goes after it (a
  note on the host's transport is placed by its beat, a few frames, at the transport's start a
  cycle, after the time its expressions are placed by: `"mpe"` `"out"` `"waited"`); an
  expression for a note whose note on the cycle dropped (made ahead for a transport position
  left: a stop, a relocation) is dropped too (a source's `expressionOrphaned`). And a released
  voice in its tail takes its note's expressions (MPE: the channel is the note's through its
  release; a per-note envelope's release).
- **Expressive Steps' unmatched** (the figure in "As built (phase B)", ~12 % in the VM): through a
  host-I/O port, encoded mpe, 4 s rolling and a stop, three runs: API 25 66 of ~599 (11 %); the
  target made ahead 6 of ~569 (1.1 %, the step curves around the transport's start and stop);
  with the encoder's rules 0 of ~563. In the VM (JACK, the transport's master at 120 BPM): 0
  of 1152 (4 s rolling; 0 of 1860 over the whole suite, 4 of them waited for their note's on).
- **The example preset** Per-Note Envelope (presets/MPE): ADSR, Velocity, Follow (Thru: the notes
  in; Played: the preset plays them, the notes out), Target (timbre, pressure, pitch with Range),
  a per-note LFO; a Mini layout (the bank's first).
- **Tests:** `tests/pernote.sim` (the Lua API in the sim), `tests/mpe_test.py` (host-I/O,
  encoded mpe: per-note curves against the formula at frames, overlapping same-pitch notes,
  release by id, stealing, "out" at once and stamped, an LFO, pitch, plain; Expressive Steps
  every expression matched), `tests/pernote_rt_test.c` (no allocation or lock in the cycle,
  loads meanwhile), `tests/mpe_jack_test.py --jack` (the VM: two overlapping A4s on Per-Note
  Envelope's pitch, each its curve at frames, one latency, the 1 ms grid; Surge XT sounding each
  at its own sustain pitch).
- **The VM's figures** (`tools/vm-test.sh mpe`: Arch, arch-zynthian-20261222, 4 vCPUs, jackd2's
  dummy driver at 48 kHz, 256 frames): the two A4s' bends (216 each) within 0.005 semitones of
  the formula at their frames, the curve 781 frames after the note in for both (frame-exact:
  the thru's forward and the values made ahead), each bend on the 1 ms grid within 0.015 ms on
  the server's clock (its step fitted: 999.983 / 999.992 us, the dummy driver's drift); Surge XT
  (surge-xt-lv2 1.3.4 under zynthian's jalv): the first A4 (velocity 127) at **666.9 Hz** in its
  sustain (the formula: +7.2 semitones, 666.9), the second (velocity 64, the first released) at
  **601.3 Hz** (+5.4, 601.5); `pernote_rt_test`: no allocation or lock in 1804 cycles with 220
  loads, every value its voice's. The quick set's other suites (anton, anton-jack, modulation,
  pattern, timing, presets, widget, engine, jack, grid) pass in the same VM.

**Open (per-note):** a voice's LFO has no fade-in or delay; one pool for all the notes of a
modulation (no per-channel pools); an "in" voice's values wait for its note's forward (the thru
on: with the thru off and no note of that id out, none are sent, `voiceUnmatched` stays 0 as
nothing is sent); in zynthian per-note modulation stays zynmod's.

**For zynmpe (zynthian-ui `zynlibs/zynmpe`):** the four findings of phase B (a member's RPN 0
for its zone, CC 120 / 123 per channel, an upper-zone encoder, a "zones changed" result) are
zynmpe's since zynthian-ui 67c70ced9 (c0c552b07), vendored here; Anton's workarounds for them are
removed. Left as zynmpe has it (zynthian-ui docs/zynmpe.md "Later"): one sustain pedal for the
decoder, a member's CC 120 / 123 still passed onto the master (`MPE_PASS_MASTER`; Anton does not
use the decoder's pass).

## As built (parents followed, API 27; 2026-12-25)

docs/modulation.md "Parents followed", docs/note-ids-plan.md "As built: one note on per id" and
"As built: parents followed", docs/patterns.md ("Free running"), LUA-API.md, include/anton.h API 27.

- **Parents followed** (host/bsp/hostfollow.h `HostFollow`, in `MidiCycle::cycle`): the decoded
  expressions of a note that came in (an MPE member channel's bend, pressure, CC 74, poly
  pressure) passed on to the notes made from it with `follow` while both sound, at the parent's
  frames in the cycle they came in, through the output's encoder (this phase's B3: each child's
  member channel); a child's starting values (the parent's as they are at its note on) right
  after its note on; `amount`; pitch added to a child's own (a per-note envelope on the notes
  out, API 26), its own pressure and timbre winning. 16 parents, 16 children each, fixed. The
  arp's steps follow by default; patterns and Lua when asked; a REPLAY child never (Echo's
  replay stays in Lua). The library's sources (tagged input) only: the standalone's ids come
  from the firmware's delivery.
- **One note on per id** at every output encoded mpe (one voice per id) and the note ring's.
- **MPE Arp** on the engine: a free-running pattern (`rate`, steps a second) of
  `modulation.arp`'s steps, filled again by the script when the held notes change; the Lua
  ticker and the Lua forwarding of the held note's expressions are gone (they ran on the firmware
  thread: the arp notes' timing and the forwarded expressions a firmware period or more late and
  jittery). Its controls and layout as before; `midi.thru(false)`.
- **The cycle's cost** (`build/follow_rt_test`, this machine, MPE Arp at 32 steps a second over
  gliding chords, two copies of every arp note into one chain, encoded mpe, presets loading
  meanwhile): 4.6 us a cycle on average, 49 us at most (a 256-frame period is 5333 us); no
  allocation, no lock.
- **Tests:** `tests/mpe_test.py` (host-I/O: MPE Arp's notes under a gliding held note, every
  parent bend on the sounding child's member channel at the parent's frame, exact to the LSB,
  each child starting with the parent's bend and pressure; the Lua and pattern options, amount
  0.5 on pitch only, nothing by default and for a replay, a per-note pitch envelope adding (+12
  and +3: 15.000), its own pressure envelope winning, plain: pressure as poly pressure, pitch and
  timbre dropped and counted; the dedupe: one voice), `tests/thru_ids_test.c` (the ring: one
  record per note on, off and poly pressure), `tests/follow_rt_test.c`, `tests/follow.sim` (the
  Lua API), `tests/mpe.sim` (MPE Arp on the engine in the standalone), `tests/mpe_jack_test.py
  --jack` (the VM).
- **The VM's figures** (`tools/vm-test.sh`, the quick set: Arch, arch-zynthian-20261222, 4 vCPUs,
  jackd2's dummy driver at 48 kHz, 256 frames; every suite passed): MPE Arp encoded mpe over a
  held A4 gliding 4 semitones (a bend every 10 ms): 16 arp notes on member channels, 21 of the held
  note's bends on the arp notes sounding, each the parent's value exactly, every one the parent's
  frame + 256 (one latency for all: the JACK graph's period between jacktest's output and its
  input, the audio thread adding none), each arp note starting with the held note's bend (16 of
  16); Surge XT (surge-xt-lv2 1.3.4 under zynthian's jalv) played by MPE Arp over a held A4
  gliding an octave up (a 24-semitone member range): its notes at **440.0 / 440.1 Hz** before
  the glide and **879.7-879.8 Hz** after it; no xrun, no MPE message without room. The other
  figures as before (Expressive Steps worst 3.00 frames, Echo 250.001 / 249.978 ms, Per-Note
  Envelope 786 / 784 frames within the dummy driver's drift, Surge XT 666.9 / 601.3 Hz).

**Open (parents followed):**

- The standalone (its JACK client, ALSA) and the sims do not follow: their input ids are given
  at the firmware's delivery, which the audio thread does not see. The library's sources (JACK
  clients, host-I/O ports) do.
- ~~On the "ids" encoding the followed values are plain's~~: UMP expression records since N3
  (API 28).
- ~~A free-running pattern's step made within the lookahead (30 ms) before it stops has gone out:
  MPE Arp can play one note on and its off at one frame just after the last held note's release.~~
  Fixed (API 28, docs/note-ids-plan.md "As built: children after their parent's end"): the audio
  thread does not place a child whose note on comes at or after its parent's end (nor its note
  off); a child before the end gets the parent's starting values though the note off came in
  cycles before; the engine makes no more steps of an ended held note.
- MPE Arp's steps are filled again by its script when the held notes change (a millisecond or two
  after the note, on the firmware thread); the steps' times are the engine's. A pattern mode
  reading the held notes itself (the plan's live arpeggiator) is not built.
- ~~A zone master's bend, pressure and CC 74 (and a plain keyboard's channel bend) never reach the
  children: since API 28's marks a MASTER-flagged message is the zone's, no note's, and MPE Arp's
  `midi.thru(false)` forwards none.~~ Fixed (API 28, a user's test with a keygrid in channel mode
  under zynthian): **channel-wide expression follows too** (docs/modulation.md "Parents
  followed"). A parent's channel-wide part is its MPE zone's master bend, channel pressure and
  CC 74 (member notes and notes on the master channel itself: MPE 1.0's master messages apply to
  the whole zone), or its own plain channel's on an input not MPE there (decoding off too). Pitch:
  the master's or the channel's bend in semitones (zynmpe's `bend_range` of that channel: the port
  map's `masterBendRange`, 2 by default, RPN 0 on the channel setting its own) added to the
  parent's per-note pitch; pressure and timbre the parent's per-note value if it has one, else the
  channel-wide one; times `amount`, combined with the child's own as before; at its frame to every
  sounding child of every parent of the zone or channel, in the starting values too, through the
  same encoders (MPE the member channel; plain pressure as poly pressure, the rest dropped and
  counted; the ring UMP records). `midi.thru(false)` unchanged; per-note modulation's `"in"` voices
  unaffected. anton_stats "follow" `"wide"`, `"wideEvicted"`. Tests: `tests/follow_wide_test.c`
  (ctest), `tests/follow_unit_test.cpp`.

