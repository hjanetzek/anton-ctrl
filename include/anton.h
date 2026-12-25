/*
 * anton.h - the Electra One runtime as a library (libanton.so):
 * the firmware of the Electra One running inside the caller's process, its
 * presets as "sources", driven by calls instead of the control port
 * (docs/zynthian-inprocess-plan.md; README.md "The library").
 *
 * Versions (API 19): ANTON_API_VERSION counts **additions** only (functions,
 * constants, enum values, struct fields appended to structs the library
 * allocates or takes a size for); a caller built for API N works with any
 * library of API >= N. ANTON_ABI_VERSION counts **breaking** changes (a
 * changed signature or struct layout, a struct the caller allocates growing,
 * a removed call, changed semantics); a caller requires it exactly. The
 * caller-allocated arrays anton_value_event, anton_view_event, anton_log_line,
 * anton_lane_sample and anton_lane_slim are fixed: growing one is an ABI
 * change. A library without anton_abi_version (API <= 18) is ABI 1.
 *
 * API 28 (this version; ABI 1: additive only): N3, a note's expression as
 * its own record in the note rings (docs/note-ids-plan.md "As built (N3)";
 * zynring.h "Per-note expression", vendored from zyncoder f8159a4 /
 * zynthian-ui n3 1b31ade16). A zynring v2 record with ZYNRING_MIDI_UMP
 * carries one 64-bit MIDI 2.0 UMP message (size 8) addressed by its id:
 * pitch a per-note pitch bend over +-48 semitones (ZYNRING_UMP_BEND_SEMITONES,
 * the offset from the note's key), pressure a UMP poly pressure, timbre
 * registered per-note controller 74. Out: on the note ring's output every
 * expression for a note with an id (Lua's midi.sendExpression and poly
 * pressure, a pattern's step expression, the {expression} targets mono and
 * per note, a followed parent's values) is such a record at its frame,
 * after its note's on (one that comes before it waits, 10 ms at most), none
 * after its note's off; pitch clamped to +-48 (counted); the API 27 dedupe
 * first; no poly pressure records for a note's pressure any more; the JACK
 * port MIDI 1.0 as before (pressure as poly pressure). In: the router's
 * expression records for a note whose note on the ring read gave (else
 * dropped, counted) reach midi.onNoteExpression with the router's id, the
 * follow table's parents and the thru (passed on where the note went); a
 * pressure record pairs with the port's poly pressure of its frame, channel
 * and key (that message with the router's id and the record's value).
 * anton_stats: a source's "jack" and "hostio" "ring" {"expressions",
 * "clamped","waited","unmatched","ended"}, "ringIn" {"expressions",
 * "unknown"}. Behaviour: on the ring a note's pressure is a UMP record, its
 * pitch and timbre are written (they were dropped and counted in
 * "expressionDropped"). Wrappers: anton.py's ANTON_API_VERSION.
 * Also in API 28 (docs/note-ids-plan.md "As built: children after their
 * parent's end", "As built: MPE zones from the router's marks"): a note
 * made "during the parent's life" (a parent, no REPLAY flag) whose note
 * on comes at or after its parent's end (the frame its note off's time
 * lands on at the outputs) is not placed, nor its note off, poly pressure
 * or expressions (MPE Arp's step made ahead past the release, which went
 * out as a note on and off at one frame); a child placed before the end
 * gets the parent's starting values though the note off came in cycles
 * before; the engine makes no more steps of an ended step parent. The
 * router's marks on the in ring's records (ZYNRING_MIDI_MPE: a member
 * channel's message; ZYNRING_MIDI_MASTER: a zone master's, the zone
 * known) set the channel's MPE role before it decodes, with no port-map
 * zone; they win over the port map's "inputs".ID."mpe" (even "off") where
 * they say something. anton_stats: a source's "jack" and "hostio"
 * "follow" {"afterEnd","afterEndOffs"} (note ons and their note offs not
 * placed, an output each), "mpe" "in" "marked" (channels whose role a mark
 * set); "modulation" "afterParent" (steps not made, notes made and not
 * sent dropped: their step's parent ended). Channel-wide expression
 * followed (docs/modulation.md "Parents followed"): a parent's zone
 * master's bend, channel pressure and CC 74 (its input decoding MPE: a
 * member note or one on the master channel; MPE 1.0, the whole zone's;
 * the router's MASTER-flagged records) or, the input not MPE there, its
 * own plain channel's pass on to its children with its per-note ones:
 * pitch the bend in semitones (the channel's range: the port map's
 * "masterBendRange", 2 by default, or RPN 0 on the channel) added to the
 * parent's per-note pitch, pressure and timbre the parent's per-note value
 * if it has one, else the channel-wide one; times the amount, in the
 * starting values too, to every sounding child of every parent of the zone
 * or channel at its frame, through the same encoders. anton_stats: a
 * source's "jack" and "hostio" "follow" {"wide" (channel-wide values taken
 * in), "wideEvicted" (zones or channels let go, the table of 16 full)}.
 * Behaviour: a keygrid in channel mode under zynthian and a plain
 * keyboard's pitch wheel bend MPE Arp's notes; midi.thru(false) as before.
 *
 * API 27 (ABI 1: additive only): parents followed, one note
 * on per id, MPE Arp on the engine's arp (docs/modulation.md "Parents
 * followed", docs/note-ids-plan.md "As built: one note on per id",
 * docs/mpe-plan.md "As built (parents followed)"). A note a source sends
 * made from a note that came in, with a follow option, takes that note's
 * expressions (an MPE member channel's bend, pressure and CC 74 decoded,
 * poly pressure) while both sound: passed on by the source's audio thread
 * (JACK client, host-I/O port) at the parent's frames, the parent's values
 * right after the note's on, by an amount (0-1); with the note's own
 * per-note expression pitch adds, its own pressure and timbre win; through
 * the output's encoding (MPE: the note's member channel; plain: pressure as
 * poly pressure, the rest dropped and counted; "ids": as plain). A table of
 * 16 parents with 16 children each per source. Lua (firmware-mk1/LUA-API.md
 * "Anton extensions"): midi.parent(id, {follow = true | {kinds}, amount =
 * a}) (not with replay), modulation.arp{follow, amount} (its steps follow
 * all three by default), a pattern's and a step's follow and amount, a
 * pattern's rate (free running: steps a second, no transport). One note on
 * per id: an output writing the note ring, encoded "ids" on midi_out or
 * encoded MPE drops a note on whose id it has already (one input note the
 * router forwards to two outputs that both feed the chain), each later note
 * off of that id, and an expression the same as the last of its id and
 * kind within a millisecond (poly pressure too). anton_stats: a source's
 * "jack" and "hostio" "dedupe" {"ons","offs","expressions","evicted"},
 * "follow" {"parents","evicted","children","full","starts","passed",
 * "overflow","sounding","soundingChildren"}. Behaviour: a note made from a
 * note in with follow gets its expressions (MPE Arp's notes by default:
 * the preset no longer forwards them from Lua); copies of one id into one
 * chain's note ring or MPE encoder are dropped; nothing else changes.
 * presets/MPE MPE_Arp.eproj rebuilt (free-running pattern, its controls as
 * they were). Wrappers: anton.py's ANTON_API_VERSION.
 *
 * API 26 (ABI 1: additive only): per-note modulation and
 * the expression targets made ahead (docs/modulation.md "Per-note
 * modulation", docs/mpe-plan.md "As built (per-note modulation)"). Lua
 * (firmware-mk1/LUA-API.md "Anton extensions"): modulation.envelope{
 * perNote = true, notes = "in" | "out" | "both", ... } and
 * modulation.lfo{ perNote = true, ... }: a voice for each note (16 a
 * modulation, 16 such modulations in all), its {expression = kind} values
 * to that note only; m:voices(), m:valueAt(ms, id), m:trigger(velocity,
 * id), m:release(id). The {expression = kind} target is made ahead to the
 * MIDI horizon on a timed output (as the parameter targets, API 21) and
 * placed at frames, each value to the notes sounding at its time. The MPE
 * encoder: an expression that comes before its note's on waits for it (10
 * ms at most), one for a note whose on the cycle dropped (made for a
 * transport position left) is dropped too, and a released voice in its
 * tail takes its note's expressions. anton_stats: "modulation" "exprAhead",
 * "exprRevisions", "voices" {"started","released","stolen","freed",
 * "values","unmatched","revisions"}; a source's "jack" and "hostio"
 * "expressionOrphaned", "mpe" "out" "waited". Behaviour: an expression
 * target's values go out stamped at their frames on a timed output (at the
 * tick before), and an MPE output sends a note's expression during its
 * release tail; nothing else changes. The preset presets/MPE
 * Per_Note_Envelope.eproj. Wrappers: anton.py's ANTON_API_VERSION.
 *
 * API 25 (ABI 1: additive only): the router's thru and
 * note ids (docs/note-ids-plan.md "The thru"). A message the firmware's
 * MIDI router forwards (USB DEV, MIDI IO and USB HOST input to each other,
 * as the unit's settings say) is the input's note on the way out: its
 * note on, note off and poly pressure keep the input message's id (the
 * router's record's, else the input stage's stand-in), no id of their own
 * and no parent ("Note ids" below). Lua: midi.thru([on]) (firmware-mk1/
 * LUA-API.md "Anton extensions"): false stops the router's thru of the
 * channel messages meant for the preset's context (a preset that plays the
 * notes itself: presets/MPE Echo and MPE Arp do), the clock, the other
 * system messages and SysEx still pass; true (the default) as before; back
 * to true when the script ends. Behaviour: a forwarded note carries the
 * input's id rather than a new one; nothing else changes for a preset
 * that does not call midi.thru. zynmpe re-vendored (zynthian-ui
 * 67c70ced9): a member's RPN 0 for its zone, CC 120 / 123 on a zone's
 * master end the zone's notes (on another channel that channel's).
 * Wrappers: anton.py's ANTON_API_VERSION.
 *
 * API 24 (ABI 1: additive only): MPE in and out
 * (docs/mpe-plan.md phase B, "As built (phase B)"), on zynthian's zynmpe
 * (third_party/zynmpe, vendored byte for byte). Decoding: a source's input
 * stage (its JACK client's, its host-I/O port's audio thread) decodes each
 * input port's MPE: its zones learned from the device's MCM (the default)
 * or set by the port map's "inputs".ID."mpe" ("learn", "off", "lower",
 * "upper", "both", or {"lower": n, "upper": n, "learn": bool, "bendRange":
 * st, "masterBendRange": st}; the board's five inputs); a member
 * channel's pitch bend, channel pressure and CC 74 are an expression of
 * the newest note sounding on that channel (pitch in semitones over the
 * channel's bend range: 48 by default, RPN 0 on a member for its zone;
 * pressure, timbre 0..1), with the note's id (a router record's,
 * else Anton's stand-in), for midi.onNoteExpression; a master channel's
 * stay the zone's (no note's). Encoding: the port map's "encoding":
 * "mpe" is built (below): the output's notes on the member channels of a
 * zone (zynmpe's allocator: 15 voices, release tails, stealing), the MCM
 * and RPN 0 first, each note's expressions as its member channel's bend,
 * pressure and CC 74, at their frames; "outputs".ID."mpe" {"zone":
 * "lower"|"upper", "members": 1-15, "bendRange": st, "masterBendRange":
 * st, "sendBendRange": bool, "choke": bool, "release": ms}. anton_stats:
 * each source's "jack" and "hostio" "mpe" {"in": {"expressions",
 * "zoneChanges","zones": [5 ports: lower | upper << 8]}, "out": {"active"
 * (bit per output, 128 midi_out),"notes","steals","setups","expressions",
 * "unmatched","ends","freed","dropped"}}; "ports" "outputs"[ID]."mpe" and
 * "inputs"[ID]."mpe" (the settings); "noteIds" "mpeExpressionsIn",
 * "mpeZoneChanges" (the firmware's decoding of what came without an id:
 * the standalone's). Behaviour: an MPE device's member-channel bend,
 * pressure and CC 74 now reach midi.onNoteExpression after the message's
 * own callback (which is unchanged); nothing changes for an output not
 * encoded "mpe". Wrappers: anton.py's ANTON_API_VERSION.
 *
 * API 23 (ABI 1: additive only): received note ids and
 * exact parents (docs/note-ids-plan.md N2, "As built (N2)"). The in_ring
 * of anton_source_note_rings is read now: the slot's audio thread claims a
 * cursor on zynthian's router output ring of the source's chain and takes
 * each cycle's records as what came in on Port 1, with zynthian's ids (a
 * port event of the same frame and bytes as a record is its copy,
 * dropped; the port's other events keep stand-ins: zynmod's ring-input
 * rule). Lua's trailing ids and midi.onNoteExpression get zynthian's ids;
 * the held notes keep each note's id (schedule.whenNotes' held notes
 * `id`); modulation.arp's steps carry the held note's id as `parent`, a
 * pattern and a step take `parent = id` (p:get, p:render show it), each
 * note on from them carries it ("during the parent's life": no flag) until
 * that note ends on the source's input; a note-triggered envelope is
 * released only by the note that triggered it (firmware-mk1/LUA-API.md).
 * anton_stats: each source's "jack" and "hostio" "ringIn" {"attached",
 * "live","records","stale","duplicates","portOnly","skipped","resumes",
 * "refused","detaches"}; "modulation" "parents", "parentsEnded".
 * Behaviour: none for a caller that attaches no in_ring, but that two
 * notes of one key with different ids are held both (the arp, whenNotes:
 * each number once as before) and an envelope's note off must be its
 * note's. Wrappers: anton.py's ANTON_API_VERSION.
 *
 * API 22 (ABI 1: additive only): note ids and per-note
 * expression (docs/mpe-plan.md phase A, docs/note-ids-plan.md N1; see
 * "Note ids" below). Every note a source sends or hears has an id
 * (zynthian's: origin 4 << 28 | counter); Lua gets and gives them
 * (midi.sendNoteOn's answer, midi.onNoteOn's trailing id,
 * midi.sendExpression, midi.onNoteExpression, midi.parent; patterns'
 * per-step expression, the modulation's {expression = kind} target;
 * firmware-mk1/LUA-API.md "Anton extensions"). anton_source_note_rings:
 * zynthian's note ring (zynring v2) per source, written by the audio
 * thread with each note's id and parent. The port map's per-output
 * "encoding" ("plain", "mpe", "ids"; anton_stats "sources"[]."ports"
 * ."outputs"[ID]."encoding"). anton_stats "noteIds" {"idsOut",
 * "notesOut","parents","pendingExpired","idsIn","expressionSent",
 * "expressionOut","expressionLate","expressionUnmatched","evicted",
 * "sounding","plainDropped"}; each source's "jack" and "hostio" "idsIn",
 * "expressionPlaced", "expressionDropped", "ring" {"attached","records",
 * "dropped","noReader","evicted"}. Behaviour: none for a caller that sets
 * no encoding and attaches no ring, but that poly pressure a preset sends
 * for a note now follows the note's id. Wrappers: anton.py's
 * source_note_rings.
 *
 * API 21 (ABI 1: additive only): MIDI in frames
 * (docs/native-timing-plan.md T0-T2). No Lua call decides when a message
 * leaves: midi.at's held messages and the modulation engine's parameter
 * targets (CC 7 and 14 bit, NRPN, RPN, pitch bend, aftertouch) go to a
 * source's timed output (its JACK client, its host-I/O port) ahead of
 * their time, stamped, and the audio thread places each at its time's
 * frame (see "MIDI in frames" below). anton_options.midi_horizon_us (the
 * struct appended to: an older caller's struct_size leaves the default);
 * anton_stats "midiAt" {"held","ahead","aheadLate","byTimer",
 * "horizonOption"}, "rtGuard", each source's "jack" and "hostio"
 * "aheadPlaced", "aheadLate", "aheadDropped", "modulation" "aheadSent",
 * "aheadRevisions". The real-time guard: in builds with it (every build
 * but Release) Lua and the calls that wait for the firmware thread abort
 * on a thread that runs a cycle (a JACK process callback, inside
 * anton_hostio_cycle). Behaviour: with a timed output a held midi.at
 * message leaves the hold (midi.getPending) up to the horizon before its
 * time; a preset ending after that gets its note off after the note
 * rather than the note dropped (LUA-API.md). Wrappers: a ctypes mirror of
 * anton_options appends midi_horizon_us (int).
 *
 * API 20 (ABI 1: additive only, the structs' sizes unchanged): lane lookahead
 * (docs/lane-lookahead-plan.md). The modulation engine publishes its lane
 * samples ahead of their time, up to the largest horizon of the open
 * readers (at most 100 ms), and revises them when an event changes them: a
 * revision marker (ANTON_LANE_MARKER) in the stream, then the samples
 * again from its time. Each reader's horizon (anton_options
 * .lane_lookahead_us the default reader's at the start;
 * anton_lane_horizon, anton_lane_reader_horizon); each sample's revision
 * (rev, in the structs' former reserved field) and ANTON_LANE_AHEAD,
 * ANTON_LANE_LIVE; anton_lane_reader_try_read, real-time safe (a JACK
 * process callback). See "Lane lookahead" below. Wrappers: a ctypes (or
 * other) mirror of anton_lane_slim or anton_lane_stamped that names the
 * last int field "reserved" names it rev now (uint32; the layout is
 * unchanged).
 *
 * API 20 also (ABI 1, additive): anton.lv2's
 * CV outputs (docs/lv2-plugin-plan.md P3). anton_lane_info (a lane's slot
 * and name by its id, real-time safe); anton_lanes "label" (the name a
 * modulation's {output = N, name = ...} target gives its lane, null
 * without); anton_hostio_cycle_args' results start_us and us_per_frame (the
 * cycle's frame 0 and the frames' rate on CLOCK_MONOTONIC, anton_hostio.h).
 * The firmware's modulation target {output = N} (N 1-4): in a slot with a
 * host-I/O port when the modulation is made (anton.lv2), the lane "outN" of
 * its slot, its values in the output's range; elsewhere inert (no lane; a
 * modulation with only output targets has one ordinary lane named after
 * its output's name instead). LUA-API.md.
 *
 * API 19: anton_abi_version() and the rule above.
 *
 * API 18: anton_hostio.h (the host-I/O backend):
 * include/anton_hostio.h, a slot's MIDI exchanged
 * with the caller's audio cycle instead of a JACK client (anton_hostio_open,
 * anton_hostio_cycle: MIDI in and out at frames, the transport from the
 * caller's position; real-time safe), for an LV2 plugin's run()
 * (docs/lv2-plugin-plan.md P1); ANTON_TRANSPORT_HOST (= ANTON_TRANSPORT_JACK:
 * the host's transport, JACK's or the host-I/O ports'); anton_stats
 * "hostio" (the ports' shared cycle) and each source's "hostio"; and S2's
 * anton_stats "jack" "placed", "placedLate", "placeDropped".
 *
 * API 17: push-based view events:
 * ANTON_VIEW_CHANGED pushed right after the firmware pass a change ran in,
 * no longer up to 100 ms later: a hook in the setters (a control's colour,
 * variant, name, visibility, bounds, inputs, page, control set; a group's;
 * the active value by a script or anton_set_active_value) marks the page,
 * and the library looks at a marked source between two passes (1 kHz and
 * more): CHANGED for each page whose view changed (CONTROLS_CHANGED for the
 * structure), typically 0.1-1 ms after the script's call, for every source,
 * on screen and in the background. At most one per page per
 * view_coalesce_ms (anton_options, default 5: at most 200 a second per
 * page; the last change always reported, at the end of its window). The
 * ten-a-second poll stays as the catch-all (SysEx, the window, anything
 * without a hook) and sends nothing the hook already reported. A value set
 * by anton_set_value (step, reset) runs its value function at the next
 * pass instead of the map pass's up to 25 ms later: a pad pressed through
 * it lights (CHANGED for its page) about 1 ms after the call.
 * anton_stats' "view": "hookLooks", "hookEvents", "coalesceMs".
 *
 * API 16: view events for every page: ANTON_VIEW_CHANGED for a
 * change of what the page view of any page shows, not only the current
 * page's: a control's colour or variant on any page (a script's
 * setColor on its Steps page while another is current), in the background
 * its active value too; for every source, on screen and in the background,
 * from the ten-a-second poll (at most 100 ms), at most one per page per
 * poll. No CHANGED for a load or a state restore (their CONTROLS_CHANGED,
 * now also for a reload of the same preset, says it all).
 *
 * API 15: detail pages and the long press
 * (docs/native-sequencer-plan.md §8). A preset marks a page as a detail
 * page (the page field "detail": true); a script shows it as a framed panel
 * over the dimmed current page (pages.showDetail(pageId), closeDetail,
 * getDetail, the callback pages.onDetailChange). The page view's
 * "overlay" (the detail shown: its page, bounds, cells, control set;
 * null) and the page list's "detail" flag
 * (anton_page_view, anton_pages); a view event ANTON_VIEW_OVERLAY (page,
 * arg 1 opened, 0 closed); while a detail shows the knobs are its
 * controls' (anton_turn_pot, anton_switch_pot, the hardware knobs, the page
 * view's "knobs"); anton_detail_close (a host's back button);
 * ANTON_TOUCH_LONG (the name of 4, ANTON_TOUCH_LONG_HOLD), Lua's LONG.
 *
 * API 14: the timestamped lanes slimmer for a host that
 * reads them often (zynthian's modulation manager): anton_lane_rules, the
 * reader's choice of lanes (by id, or by slot and name) and a decimation
 * per lane (at most max_rate_hz, the samples nearest an even time grid),
 * applied in the library as the ring is read, before any sample is
 * converted; each sample's lane_seq (its number in its lane) and
 * ANTON_LANE_LOST (samples of that lane lost before it), so an overflow's
 * lanes are known; anton_read_lane_samples_slim, the samples without the
 * name (anton_lane_slim, 48 bytes: names from anton_lanes by lane_id).
 * anton_read_lane_samples (API 13) is unchanged but for the rules and
 * ANTON_LANE_LOST in its flags; readers of their own (anton_lane_reader_open:
 * up to 4 beside the default one, each with its own position in the ring,
 * its own rules and its own overflow; one falling behind loses only its
 * own samples); jack_frames' basis documented. See "Timestamped lanes".
 *
 * API 13: timestamped lanes, anton_read_lane_samples: every
 * sample of every lane (data pipe) with its time (CLOCK_MONOTONIC us, the
 * sender's own stamp: a native modulation's exact 1 ms grid) and, when a
 * JACK client runs, its JACK frame time, from one ring for all lanes
 * (8192 samples; the oldest dropped when it is not read); anton_lanes
 * "id", each sample's lane_id; anton_stats "rings" "lanes" "samples".
 * anton_read_lanes (the latest value per lane) is unchanged.
 *
 * API 12: anton_switch_control, a knob push to a control by
 * its id on any page (anton_switch_pot reaches the current page's only);
 * ANTON_VIEW_PAGE_SWITCHED's semantics pinned down (see the view events):
 * exactly one per change of a source's current page, whoever made it (a
 * script's pages.display, commands.run("switchPage"...), on screen or in
 * the background), across the source's moves on and off the screen; a
 * script's commands.run of the page and control-set commands acts on its
 * own source (it acted on the source on screen), switchPageNext and
 * switchPagePrev also in the background.
 *
 * API 11: the Electra One Mini's presets (docs/mini-plan.md):
 * a project's layout chosen per slot before the load (anton_source_layout:
 * "auto", "mk2", "mini"); a Mini preset keeps the Mini's pot numbers and its
 * page view reports the Mini's 4 x 2 grid ("grid", "buttons": its context
 * buttons, a control's "button"); every page view says its "grid" (mk2:
 * 6 x 6) and anton_pages its "device"; knob pushes (anton_switch_pot) to
 * the scripts' control:setSwitchCallback, the page view's
 * "hasSwitchCallback".
 *
 * API 10: the port map (anton_source_ports, "The port map"
 * below; docs/port-map-plan.md P1-P2): per source, what each of the
 * unit's outputs is (the chain's midi_out, a JACK port of its own, or
 * dropped) and its label; the default from the preset's devices' port; the
 * USB HOST interface's ports as JACK outputs (usbhost1, usbhost2); M3's
 * outputs also by the map's ids (JACK aliases CLIENT:usbdev1 ...);
 * anton_stats "sources"[]."ports"; the overlays in the unit's port
 * vocabulary shown with the map's labels; Lua's midi.portName and
 * midi.portRoute. Also: anton_lanes "declared", the range a modulation
 * declares for its lane, reported from the start.
 *
 * API 9: the native modulation engine (anton_stats "modulation",
 * anton_lanes "timing"; docs/modulation.md).
 *
 * API 8: API 7 under the name Anton (docs/rename-plan.md):
 * the prefix anton_/ANTON_ (was ze_/ZE_), the library libanton.so.1
 * (was libzynelectra.so), this header anton.h (was zynelectra.h); no call
 * or struct changed. A wrapper of API 7 fails on the version check.
 *
 * API 7: the Lua watchdog on by default (anton_options .lua_watchdog_ms).
 *
 * API 6: API 5 and the leftovers of L2-L4 (docs/zynthian-
 * inprocess-plan.md §17): ANTON_POT_KNOB_STEPS (anton_turn_pot scaled as the
 * unit's knob on a source off screen too, "Knob steps"); SysEx in per
 * source like the other messages ("MIDI"); held notes per source
 * (schedule.whenNotes); group:set* checked by the paint purity check;
 * anton_stats "firmware" "longestStallMs", "lastLoadBlockMs",
 * "longestLoadBlockMs", "loadsMeasured" and "midiIn" "sysex",
 * "sysexDropped"; the transport's phase from a master's JackBBTFrameOffset.
 *
 * API 5: API 4 and the paint purity check (anton_options .paint_purity,
 * anton_stats "widgets" "impure"; "Paint purity" below).
 *
 * API 4: several sources in one runtime (up to 16, the
 * firmware's limit of presets in memory), each a pinned preset context
 * with its own JACK client (L2); Lua widgets (Custom controls with a paint
 * callback) recorded as display lists, with their touch and knob input
 * (L3, "Lua widgets" below; docs/display-list.md); the fixes from
 * zynthian's engine (L4 feedback): anton_alive, ANTON_EDEAD from the rings,
 * anton_destroy closing a dead runtime's JACK clients, the join at a bar, the
 * firmware's own SysEx dropped on the sources' inputs, ANTON_LOG_DEBUG, the
 * page view's hasPotCallback/hasTouchCallback, ANTON_POT_TURN and the knob
 * step scale ("Knob steps"). Since then, without a new version (an added
 * key, no new call or event): the page view's "groups", CONTROLS_CHANGED
 * for group changes.
 *
 * Sources and slots
 *   A source is a preset in a slot of the runtime's card, 0-71 (bank
 *   slot / 12 + 1, slot within the bank slot % 12 + 1), loaded with
 *   anton_source_load. Every call that names a slot acts on that source's
 *   preset context alone: its page views, its values, its knobs, its
 *   lanes, its state. The sources run side by side in the background
 *   (pinned): their scripts, timers, clocks and data pipes run, their
 *   pipes reach each other. The firmware's screen (invisible here) shows
 *   an empty slot unless anton_source_foreground puts a source on it; the
 *   one on screen has the window's row and selection (ANTON_VIEW_ROW_CHANGED,
 *   ANTON_VIEW_SELECTION) and its Lua sees the screen. A load into the slot on
 *   screen moves the screen to another empty slot first. The card starts
 *   empty at anton_create: sources are loaded each time.
 *
 * MIDI
 *   Each source's JACK client (jackname, exactly that name) has M3's ports
 *   in M3's order. Its outputs carry only what that source's context sent
 *   (its script, its values, its clock, its value events on CTRL out);
 *   what the firmware sends for no source goes out of the client of the
 *   source on screen, if any. What comes in on its inputs reaches only
 *   that source's context (its map, its midi.onX, its clock, the notes its
 *   schedule.whenNotes sees held), SysEx too (API 6: midi.onSysex,
 *   midi.onMessage, its devices' patch responses; a long one split over
 *   several JACK events is put together first, up to 256 KiB; anton_stats
 *   "midiIn" "sysex", "sysexDropped"). CTRL in is not read (the SysEx API
 *   would act on the whole runtime; the calls here replace it). SysEx for
 *   the firmware itself (F0 00 21 45 ...) on
 *   Port 1 in or Port 2 in is dropped: the firmware hands any such message
 *   there to its SysEx API, never to a preset, and every command of it acts
 *   on the whole runtime (reboot and update mode stop it for good, uploads,
 *   removals, Lua run in the screen's context, the logger, switches); one
 *   log line a second at most says so (anton_stats "midiIn" "sysexIgnored").
 *   On MIDI 1 in and MIDI 2 in it is a preset's SysEx like any other.
 *
 * The port map (API 10; anton_source_ports)
 *   The unit's outputs, as the map names them: midi1, midi2 (MIDI_IO, the
 *   DIN jacks), usbdev1, usbdev2 (USB_DEV, the computer), usbhost1,
 *   usbhost2 (USB_HOST, devices plugged into the unit), ctrl (USB_DEV's
 *   PORT_CTRL). A preset's device is a port and a channel: the unit sends
 *   its messages on that port of every interface at once (midi1, usbdev1
 *   and usbhost1 for port 1); a script's midi.send* names one. Each output
 *   goes, per source, to
 *     "chain"  midi_out (the chain's MIDI, merged with the other outputs
 *              that go there) and its own port;
 *     "port"   its own JACK port only, which the host connects where it
 *              wants;
 *     null     nowhere: dropped, counted in anton_stats "sources"[].
 *              "ports"."dropped".
 *   Its own JACK port, by output: midi1 "MIDI 1 out", midi2 "MIDI 2 out",
 *   usbdev1 "Port 1 out", usbdev2 "Port 2 out", ctrl "CTRL out" (M3's
 *   names, kept: midi_out stays the first output and Port 1 in the first
 *   input, zynthian's autoconnect; each also gets the alias CLIENT:ID,
 *   e.g. "anton-03:midi1", where the server keeps aliases: jackd2 does and
 *   finds a port by one, pipewire-jack 1.6 keeps none - connect by the
 *   names), usbhost1
 *   "usbhost1", usbhost2 "usbhost2" (new in API 10, after M3's ports; on the
 *   unit USB_HOST output reaches only a device plugged in, here these ports
 *   carry it whether or not one is). anton_stats "sources"[]."ports"
 *   ."outputs"[ID]."jackPort" has each one's full name.
 *   The default (no anton_source_ports, or after one with NULL): jack_out's
 *   interface family (MIDI_IO for ANTON_PORT_DIN1/DIN2, USB_DEV for
 *   ANTON_PORT_PORT1/PORT2) on the port the preset's devices use, when they
 *   all use one, goes to the chain (Acid Machine's device on port 2 with
 *   jack_out ANTON_PORT_DIN1: midi2); devices on both ports or none:
 *   jack_out's port as before API 10 (midi1 for ANTON_PORT_DIN1);
 *   ANTON_PORT_CTRL: ctrl; ANTON_JACK_OUT_MERGE: usbdev1, usbdev2, midi1 and
 *   midi2 (M3's merge). Every other output to its own port. It follows the
 *   devices (a script's device:setPort) within 100 ms. A map given wins
 *   over jack_out until it is replaced.
 *   The map is the host's configuration, not the preset's: not in the
 *   electra-state; kept across anton_state_set and loads into the same slot
 *   (anton_source_load) until replaced; gone with anton_source_unload.
 *   Labels: per source, at most 10 characters (cut there, never inside a
 *   UTF-8 sequence; control characters as spaces). The unit draws only
 *   ASCII (other bytes as spaces), and the page view's JSON keeps only
 *   7-bit text, as with any of a preset's texts. Shown
 *     - in the overlays in the unit's port vocabulary: an overlay whose
 *       items are all port names - "Port 1"/"Port 2", "USB DEV 1"/2,
 *       "USB HOST 1"/2, "MIDI IO 1"/2, "MIDI 1"/"MIDI 2", "CTRL" (case and
 *       spaces aside) - with "Off", "None", "All", "Any", "ALL PORT 1"
 *       and the like beside them (kept), shows the labels on the screen,
 *       in the page view's items, a value event's text and a widget's
 *       list: "Port N" the label of port N's output that goes to the chain
 *       (MIDI IO, then USB DEV, then USB HOST), else MIDI IO N's; an item
 *       whose output has no label keeps its text. Values, the preset file
 *       and the state are unchanged; a script reading the overlay
 *       (overlay:getLabel) gets the preset's own text. Relabelled at each
 *       load and map change, and when a script changes the overlays (an
 *       ANTON_VIEW_CONTROLS_CHANGED follows a relabelling);
 *     - in the firmware's own windows (the USB host ports, the status bar)
 *       for the source on screen;
 *     - to the preset's Lua: midi.portName(interface, port) (the label, else
 *       the unit's name: "MIDI IO 1", "USB DEV 2", "USB HOST 1", "CTRL") and
 *       midi.portRoute(interface, port) ("chain", "port" or nil): Anton
 *       extensions (firmware-mk1/LUA-API.md).
 *   Not from the host: text a script draws itself (Key Zones' destination
 *   names are a table in its Lua) keeps the unit's names.
 *
 * Note ids (API 22, 23, 28; docs/mpe-plan.md phase A, docs/note-ids-plan.md N1-N3)
 *   Every note a source sends or hears has an id, zynthian's form (zynring.h:
 *   origin << 28 | counter, bit 31 clear, counter not 0), Anton's origin 4
 *   (ANTON_NOTE_ID_ORIGIN). The notes a source sends get theirs on the
 *   firmware thread at the send (a script's midi.sendNoteOn answers it, a
 *   pattern's at each note on; counter bit 27 clear); the notes that come
 *   in get stand-ins in the audio thread's input stage (bit 27 set; the
 *   firmware's delivery gives them where the bytes came another way: the
 *   standalone, ALSA). A note off ends its key's oldest sounding note
 *   (FIFO, per source, port and channel); poly pressure belongs to the
 *   newest. A note made from another (midi.parent) carries its parent, and
 *   with REPLAY the parent's modulation from its start.
 *   The thru (API 25): what the firmware's MIDI router forwards from an
 *   input to the other interfaces (Port 1 in to MIDI 1 and USB HOST 1, as
 *   the unit's router settings say) is the input's note, not a new one:
 *   its note on, note off and poly pressure carry the input message's id
 *   (a router record's on Port 1, else the input stage's stand-in), no
 *   parent, one note on per id on each output it reaches. A preset that
 *   plays the notes itself turns the thru off for its context
 *   (midi.thru(false): none of its channel messages forwarded; the clock
 *   and the other system messages still), so that the chain gets only the
 *   preset's notes (Echo's dry note, made from the input, and its echoes).
 *   Expressions (pitch in semitones, pressure and timbre 0..1) go with a
 *   note's id to each output it sounds on, where the output's encoding
 *   (the port map's "encoding", anton_source_ports) makes them what it
 *   can: plain MIDI a note's pressure as poly pressure, its pitch and
 *   timbre dropped (counted); the note ring (API 28) each a UMP
 *   expression record of the note's id (below), the JACK port as plain's;
 *   MPE (API 24) its member channel's bend, pressure and CC 74. What comes
 *   in: poly pressure is that note's pressure (the plain decoder); an MPE
 *   member channel's bend, pressure and CC 74 its newest note's (API 24,
 *   the input's zones: the port map's "inputs".ID."mpe"); the ring read's
 *   UMP expression records their notes' (API 28).
 *   The note ring (anton_source_note_rings): the audio thread writes a
 *   record for each message it places on midi_out (the chain's) from an
 *   output encoded "ids" (the default with a ring), at the message's frame
 *   (jack_last_frame_time / the host-I/O cycle's frame counter + its
 *   offset), the JACK port getting the same message as before; only while a
 *   cursor is live; zynring_watchdog once a cycle. Records: frame, id
 *   (0: channel messages, a note off with none sounding), parent, zmip and
 *   zmop ZYNRING_MIDI_NO_ZMIP/NO_ZMOP, flags (ANTON_ZYNRING_MIDI_REPLAY),
 *   size and data (1-3 bytes; no SysEx), src_chan and src_key the
 *   message's. A note's expression (API 28, N3; zynring.h "Per-note
 *   expression") is a record of its own: flags ZYNRING_MIDI_UMP, size 8,
 *   one MIDI 2.0 UMP message in two native-order words
 *   (zynring_ump_expr_encode: pitch a per-note pitch bend over +-48
 *   semitones, the offset from the note's key; pressure UMP poly pressure;
 *   timbre registered per-note controller 74; 0..1 over 32 bits), the
 *   note's id, parent 0, src_chan and src_key the note's channel and key;
 *   after the note's on in the ring and at its frame or later (an
 *   expression that comes before its note's on is held for it, 10 ms at
 *   most, the latest value of each kind, then written right after it at
 *   its frame: "waited"; else "unmatched"), none for a note whose off the
 *   ring has ("ended"); pitch beyond +-48 written as +-48 ("clamped"). A
 *   note's pressure is never a poly pressure record (a poly pressure
 *   without an id is, as a channel message).
 *   The ring read (in_ring, API 23: zynthian's router output ring of the
 *   source's chain, zmop_get_out_ring): the audio thread claims a cursor at
 *   its first cycle with the ring (live from then on; ZYNRING_READERS per
 *   ring: all taken, it tries again each cycle, counted once refused),
 *   calls zynring_resume at each cycle's start (a cursor the producer's
 *   watchdog evicted, this thread having stalled, is live again from the
 *   next cycle: counted) and takes the cycle's records ([its read index,
 *   the first record of a later cycle); one before the cycle at frame 0,
 *   counted stale; at most 512 a cycle, the rest the next) as Port 1's
 *   messages at their frames, with their ids, and releases them. A port
 *   event on Port 1 of the same frame and bytes as a record is that
 *   record's copy (each record once, the first not taken) and is dropped;
 *   Port 1's other events (another source into the port: a manual JACK
 *   connection, a chain's MIDI that the router did not route; SysEx) come
 *   as before, with stand-ins: zynmod's ring-input rule (zynthian-ui
 *   291ae38b3), so both sides tell the router's copies apart alike. At one
 *   frame the ring's messages come first. A record with id 0 (a note off
 *   none sounded for) takes the stand-in table's id of its key, as a port
 *   event would. Records of 0 or more than 3 bytes, SysEx, a UMP message
 *   other than N3's three kinds, ZYNRING_MIDI_PARAM: skipped (counted). A
 *   UMP expression record (API 28) is its id's expression when the ring
 *   read has given that id's note on and not its off (else dropped,
 *   "unknown"): a pressure record with the port's poly pressure of its
 *   frame, its note's channel and key as that message (the port's copy
 *   dropped) with the router's id and the record's value; the rest as an
 *   expression without a message, to midi.onNoteExpression in its place
 *   among the source's messages, and passed on by the router's thru where
 *   its note went (unless midi.thru(false)); every one the follow table's
 *   parent expression at its frame. The parent, zmip and flags of a record are not passed on
 *   (the ids keep two sources' notes of one key apart). Detached or
 *   replaced (anton_source_note_rings, not the audio thread): the cursor
 *   is given back before the call returns.
 *   anton_stats "noteIds": idsOut (the ids given to the notes sent),
 *   notesOut (note ons out with an id), parents (of them with a parent),
 *   pendingExpired (a note with an id its port never let out), idsIn (the
 *   firmware's stand-ins), expressionSent, expressionOut (to an output),
 *   expressionLate (out after its note on came out), expressionUnmatched
 *   (for no note sounding), evicted (sounding notes forgotten: 1024 kept),
 *   sounding (now), plainDropped (an expression an output of bytes only,
 *   ALSA or the control port, could not take); each source's "jack" and
 *   "hostio": idsIn (the input stage's), expressionPlaced (as poly
 *   pressure), expressionDropped, "ring" {attached, records, dropped (the
 *   ring full), noReader (none live: not written), evicted (cursors its
 *   watchdog evicted; API 28: expressions (UMP records written, among the
 *   records), clamped, waited, unmatched, ended)}, "ringIn" {attached,
 *   live (the cursor claimed and live), records (taken), stale, duplicates
 *   (port events dropped as a record's copy), portOnly (Port 1's channel
 *   messages without a record while it reads: stand-ins), skipped,
 *   resumes, refused, detaches; API 28: expressions (UMP records taken),
 *   unknown (for an id without a note on there: dropped)}. anton.lv2 attaches no ring (LV2's MIDI carries no
 *   ids): its notes' ids stay inside Anton.
 *
 * Transport (ANTON_TRANSPORT_JACK)
 *   One JACK transport follower for the runtime, run in one of the sources'
 *   clients (handed to another when that one goes): Start, Stop, Continue,
 *   Song Position and the clock (24 a quarter note, phase-locked to the
 *   bar) reach every context on clock_port; the tempo is every preset's
 *   transport.getTempo()/getBpm(). A roll that starts at a bar (or less
 *   than a pulse or a JACK cycle after it) is Start, the bar's downbeat
 *   Clock the first after it (MIDI: the first Clock after Start is the
 *   downbeat). A source that runs its onReady while the transport rolls (a
 *   load, a state restore) gets Song Position and Continue for itself
 *   alone, just before the downbeat Clock of the next bar: a preset that
 *   ignores Song Position (Euclidean: its patterns start at step 0) then
 *   plays the same step as the sources that started at a bar, for patterns
 *   of whole bars, on the same pulses. A timebase master whose tick does
 *   not advance within a beat (stock zynseq) is followed from the frames at
 *   its tempo until its BBT moves again. Where in the beat a roll starts
 *   comes from the master's JackBBTFrameOffset when it sets one (bbt_offset:
 *   its BBT was that many frames ago; exact after tempo changes, API 6),
 *   else from the frames at the tempo when they fall into the beat its BBT
 *   names (right for a constant tempo since frame 0), else the beat's start
 *   (put right at the next beat, one relocation).
 *
 * Threads and waiting
 *   Every call is thread-safe. Calls that touch the firmware queue a
 *   command to the firmware thread; those that wait for its answer take
 *   timeout_ms:
 *     > 0  wait at most that long: ANTON_ETIMEDOUT when the answer did not come
 *          (the command still runs later; its answer is dropped);
 *     = 0  do not wait: ANTON_OK once queued (the answer is dropped; a failure
 *          is logged). Not for the calls that hand back data;
 *     < 0  wait as long as it takes.
 *   ANTON_EBUSY: another call that may not overlap (a load, an unload, a state
 *   restore, of any slot) is under way. Nothing calls back into the caller:
 *   events come through rings, read with the anton_read_* calls
 *   (non-blocking). anton_source_load and anton_state_set check and write the
 *   preset's files on the caller's thread before they queue (also with
 *   timeout_ms 0): in-process, a few milliseconds (no child process, no
 *   python3).
 *
 * Strings are UTF-8 (the firmware's own texts are 7-bit). JSON results are
 * returned in buffers the caller frees with anton_free().
 *
 * Numbers: the library formats and parses numbers in the C locale regardless
 * of the host's. A host under LC_NUMERIC=de_DE (Qt's setlocale(LC_ALL, ""))
 * still gets "0.5" in the JSON (anton_stats, the page views, the lanes, the
 * state), the value texts, anton.lv2's shared memory and a preset's Lua
 * (tostring, tonumber, string.format; string comparison by bytes). It never
 * calls setlocale(): its threads, and the calls for their duration, run in
 * a C locale object of their own (uselocale), the caller's put back.
 *
 * Errors are negative ANTON_E* codes; anton_last_error() tells the calling
 * thread's last failure in words.
 *
 * Nothing is written to stdout or stderr: the log goes to a ring
 * (anton_read_log).
 */
#ifndef ANTON_H
#define ANTON_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ANTON_API_VERSION 28
#define ANTON_ABI_VERSION 1

/* --- error codes --- */
#define ANTON_OK 0
#define ANTON_EINVAL (-1)      /* an argument out of range, a null pointer */
#define ANTON_ENOMEM (-2)
#define ANTON_EBUSY (-3)       /* a call that may not overlap is under way; 16
                               sources run already; a runtime exists */
#define ANTON_ETIMEDOUT (-4)   /* the answer did not come within timeout_ms */
#define ANTON_ENOSOURCE (-5)   /* no source in that slot */
#define ANTON_EREFUSED (-6)    /* the firmware said no: no such control, value
                               or page, or the change means nothing to it */
#define ANTON_EIO (-7)         /* a file could not be read or written; a preset
                               or state could not be loaded */
#define ANTON_ENOTIMPL (-8)    /* not in this version */
#define ANTON_EDEAD (-9)       /* the firmware thread has stopped (destroyed,
                               or the firmware asked for a reset): every
                               call but anton_read_log, anton_alive and
                               anton_destroy answers it (the rings once they
                               are drained); anton_alive says 0 */
#define ANTON_EJACK (-10)      /* no JACK server, or the client name is taken
                               (by another source too) */

/* --- the runtime --- */

typedef struct anton_runtime anton_runtime;

/* where the presets' external clock comes from */
#define ANTON_TRANSPORT_INTERNAL 0 /* none: the presets' own clocks; MIDI clock
                                   arriving on the inputs is dropped */
#define ANTON_TRANSPORT_JACK 1     /* JACK transport (one follower in the
                                   sources' clients, as M3; MIDI clock
                                   arriving on the inputs is dropped) */
#define ANTON_TRANSPORT_MIDI 2     /* MIDI clock arriving on the inputs */

/* the unit's MIDI ports, for clock_port and jack_out (the port map's
 * usbdev1, usbdev2, ctrl, midi1, midi2) */
#define ANTON_PORT_PORT1 0 /* USB device cable 1 (where presets send by default) */
#define ANTON_PORT_PORT2 1
#define ANTON_PORT_CTRL 2
#define ANTON_PORT_DIN1 3 /* MIDI IO port 1 */
#define ANTON_PORT_DIN2 4
/* API 18: outputs only (anton_hostio_event.port of what a preset sent; the
 * JACK clients' usbhost1, usbhost2): the USB HOST interface's PORT_1, PORT_2 */
#define ANTON_PORT_USBHOST1 5
#define ANTON_PORT_USBHOST2 6
#define ANTON_JACK_OUT_MERGE (-1) /* jack_out: Port 1, Port 2, MIDI 1, MIDI 2 */

typedef struct {
    int struct_size;       /* sizeof(anton_options): set by anton_options_init */
    const char *dir;       /* the instance directory: the card DIR/card and
                              the EEPROM DIR/card.eeprom; created; nothing is
                              written outside it */
    int transport;         /* ANTON_TRANSPORT_*, default JACK */
    int lane_rate;         /* lane samples published per second and lane
                              (1-2000), default 200; 0: the default */
    const char *model;     /* "mk2" (default) or "mk1" (the info reply and
                              Lua's controller.getModel only) */
    int clock_port;        /* the input JACK transport's clock arrives on,
                              ANTON_PORT_*, default ANTON_PORT_DIN1 */
    int timeout_ms;        /* anton_create's wait for the boot, default 30000 */
    const char *tools_dir; /* ignored (optional, NULL): the library used to
                              run tools/load_preset.py and state_tool.py
                              with python3 from here; it does their work
                              in-process now and needs neither python3
                              nor the tools (kept for the struct's
                              layout) */
    int log_trace;         /* 1: the firmware's trace lines into the log ring
                              too (many: they push the others out); default
                              0 */
    /* L3 (API 3; an older caller's struct_size leaves the defaults) */
    int widget_op_cap;     /* drawing calls a widget frame may have before it
                              is recorded as one 1x bitmap instead (per-pixel
                              drawing), default 4096; 0: the default, -1: no
                              cap */
    int widget_rate;       /* re-recordings of a watched widget per second at
                              most (1-240), default 30; 0: the default */
    /* API 5 (an older caller's struct_size leaves the default) */
    int paint_purity;      /* ANTON_PAINT_PURITY_*: what a call with a side
                              effect made from a paint callback gets ("Paint
                              purity" below), default ANTON_PAINT_PURITY_WARN */
    /* API 7 (an older caller's struct_size leaves the default) */
    int lua_watchdog_ms;   /* the Lua watchdog: a main-loop pass that spends
                              longer than this in a preset's Lua gets a Lua
                              error in the call that ran over (an endless
                              loop no longer stops every source); logged as
                              a warning naming the slot and the function,
                              counted in anton_stats "luaWatchdog". Default
                              250; -1: off; 0: the default */
    /* API 17 (push-based view events; an older caller's struct_size
     * leaves the default) */
    int view_coalesce_ms;  /* the view events a setter's change pushes: at
                              most one look at a source per this many ms
                              (the last change always reported, at the
                              end of the window), default 5 (at most 200
                              ANTON_VIEW_CHANGED per page per second);
                              -1: none (every pass); 0: the default */
    /* API 20 (lane lookahead; an older caller's struct_size leaves the
     * default) */
    int lane_lookahead_us; /* the default reader's horizon at the start
                              (anton_lane_horizon changes it): its samples
                              up to this far ahead of their time, 0-100000
                              us, default 0 (none: API 19's behaviour). A
                              host rendering at frames sets about one
                              period plus 2 ms (8000 at 256 frames, 48
                              kHz). See "Lane lookahead" */
    /* API 21 (MIDI in frames; an older caller's struct_size leaves the
     * default) */
    int midi_horizon_us;   /* how far ahead of its time a message of
                              midi.at, or of a modulation's parameter target
                              (CC, NRPN...), goes to a source's timed output
                              (its JACK client, its host-I/O port), stamped
                              and placed at its time's frame: 0 (the
                              default) the output's period and 2 ms, -1
                              none (the firmware's output timer sends them
                              when due, API 20's behaviour), else
                              1000-100000 us. See "MIDI in frames" */
} anton_options;

/* anton_options.paint_purity */
#define ANTON_PAINT_PURITY_OFF 0    /* nothing checked */
#define ANTON_PAINT_PURITY_WARN 1   /* counted and logged, the call goes ahead */
#define ANTON_PAINT_PURITY_REFUSE 2 /* counted and logged, the call skipped */

/* the defaults into *options */
void anton_options_init(anton_options *options);

/* ANTON_API_VERSION of the library: a caller needs at least its own */
int anton_api_version(void);
/* API 19: ANTON_ABI_VERSION of the library: a caller needs exactly its own
 * (absent before API 19: ABI 1) */
int anton_abi_version(void);
/* "0.1.0" and the build's description */
const char *anton_version(void);

/* The runtime: starts the firmware thread and waits until the firmware is
 * in its main loop (options->timeout_ms). One per process, created once:
 * the firmware is one instance of global state, so a second anton_create, or
 * one after anton_destroy, fails (ANTON_EBUSY in anton_last_error). NULL on failure;
 * anton_last_error(NULL, ...) says why. */
anton_runtime *anton_create(const anton_options *options);
/* Stops the sources' JACK clients and the firmware thread (it ends at its
 * next main loop pass; the firmware's static state is not torn down) and
 * frees the runtime. A dead runtime (ANTON_EDEAD) too: its JACK clients are
 * closed, its parked firmware thread is left (and the runtime's memory with
 * it). The library stays loaded and must not be used again in this
 * process. */
void anton_destroy(anton_runtime *rt);
/* 1 while the runtime runs, 0 once it is dead (the firmware asked for a
 * reset: anton_read_log tells why; then anton_destroy); ANTON_EINVAL when rt is not
 * the runtime. Lock-free, for every tick (API 4). */
int anton_alive(anton_runtime *rt);

/* the calling thread's last failure in words into buf (len bytes,
 * terminated); the message's length. rt may be NULL. */
int anton_last_error(anton_runtime *rt, char *buf, int len);
/* frees what a call handed back (the JSON results) */
void anton_free(void *p);

/* --- sources --- */

/* A preset as the source in slot: epr_path an .epr (lua_path its script, or
 * NULL for the .lua beside it) or an .eproj; checked and written
 * (as tools/load_preset.py does, in-process on the caller's thread), then
 * its JACK client made
 * (jackname, of exactly that name, registered before the preset starts;
 * ports as M3: midi_out, Port 1 in, Port 1 out, Port 2 in/out, CTRL in/out,
 * MIDI 1 in/out, MIDI 2 in/out, then (API 10) usbhost1, usbhost2; NULL for
 * none), the slot's old preset ended
 * and the new one loaded as a pinned context. Waits until it has run its
 * onReady (or timeout_ms). jack_out: what midi_out carries (ANTON_PORT_* or
 * ANTON_JACK_OUT_MERGE): the default port map's interface family and its
 * fallback port ("The port map" above; a map given wins). Loading into the slot of a source replaces it (its
 * JACK client is made again when the name or jack_out changed); the other
 * sources run on. A failed load leaves no source in the slot. */
int anton_source_load(anton_runtime *rt, int slot, const char *epr_path, const char *lua_path,
                   const char *jackname, int jack_out, int timeout_ms);
/* API 11: which layout of an editor project (.eproj) the next
 * anton_source_load into slot (0-71) places: "auto" (or NULL; the default)
 * its mk2 layout when that has controls, else its mini one; "mk2"; "mini"
 * (a project without that layout then fails to load, ANTON_EIO). The
 * choice stays with the slot until it is set again (unload and load keep
 * it); an .epr, which is placed already, ignores it, and so does the older
 * project format (schemaVersion 2), which has one placement. A project's
 * mini layout makes a Mini preset (targetDevice "mini", docs/mini-plan.md):
 * on the firmware's screen scaled from the Mini's 800 x 480, its pots the
 * Mini's (1-4 the upper row of knobs, 5-8 the lower, 9-12 the context
 * buttons), its page view in the Mini's 4 x 2 grid. Projects with both
 * layouts: Euclidean, HARP, CARTESIAN. No source needed; ANTON_EINVAL for
 * another name. Lock-free, any thread. */
int anton_source_layout(anton_runtime *rt, int slot, const char *layout);
/* The source ends (onExit; the notes it left sounding ended): its files
 * leave the card, then its JACK client closes (its port map goes too). The
 * others run on. */
int anton_source_unload(anton_runtime *rt, int slot, int timeout_ms);
/* The source on the firmware's screen (slot; -1: none, an empty slot): it
 * gets onEnter, the one it replaces onLeave (both keep running). Only the
 * row and selection events and the screen's Lua (window.*, the pot touch
 * events) depend on it. */
int anton_source_foreground(anton_runtime *rt, int slot, int timeout_ms);
/* API 10: the port map of the source in slot ("The port map" above): json
 *   {"outputs": {"<id>": {"label": "Chain", "to": "chain" | "port" | null},
 *                ...},
 *    "inputs":  {"<id>": {"label": "Keys"}, ...},
 *    "merge": false}
 * ids midi1, midi2, usbdev1, usbdev2, usbhost1, usbhost2, ctrl (inputs:
 * labels only; zynthian routes the inputs). Every key is optional; an
 * output not named, or without "to", goes to its own port ("port"; also
 * "port:<its id>"), with no label. The call replaces the whole map; json
 * NULL, "" or "null": back to the default. Refused, the map unchanged, with
 * the reason in anton_last_error and a log line:
 *   ANTON_EINVAL    not JSON, an unknown key, id or "to";
 *   ANTON_EREFUSED  two outputs of one port number (midi1, usbdev1,
 *                   usbhost1; or the 2s) both to the chain without "merge":
 *                   true: a device sends on every interface of its port at
 *                   once, the chain would hear it twice. "merge": true for
 *                   a preset that addresses the interfaces one by one (Key
 *                   Zones).
 * ANTON_ENOSOURCE without a source. The routes apply from the next message
 * on; the overlays are relabelled before the answer. */
int anton_source_ports(anton_runtime *rt, int slot, const char *json, int timeout_ms);
/* API 22: the port map's outputs also take "encoding": what the output
 * makes of its notes' ids and expressions ("Note ids" below):
 *   "plain"  the notes as they are; a note's pressure as poly pressure,
 *            its pitch and timbre dropped (counted: anton_stats
 *            "expressionDropped");
 *   "mpe"    MPE (API 24, docs/mpe-plan.md B3, zynmpe): the notes on the
 *            member channels of a zone (a voice each: zynmpe's allocator,
 *            15 voices by default, a released voice's tail, stealing the
 *            oldest), the MCM and RPN 0 (the bend ranges) before the
 *            output's first message and after a change, each note's
 *            pitch, pressure and timbre as its member channel's pitch
 *            bend (semitones over the members' range), channel pressure
 *            and CC 74 at their frames, the other channel messages on the
 *            zone's master channel; leaving "mpe" (or a new zone): every
 *            sounding note off, the bends centred. "outputs".ID."mpe" (API
 *            24): {"zone": "lower" (master 1, members 2..) | "upper"
 *            (master 16, members 15 down), "members": 1-15 (15),
 *            "bendRange": 0-96 (48), "masterBendRange": 0-96 (2),
 *            "sendBendRange": true (RPN 0 after the MCM), "choke": false
 *            (CC 120 on a voice taken while it sounds or releases),
 *            "release": 0-60000 ms (500: how long a released voice is
 *            kept for its sound)}; true or null: the defaults. midi_out
 *            takes the settings of the lowest output encoded "mpe";
 *   "ids"    plain, and what goes to the chain (midi_out) also into the
 *            source's note ring with each note's id and parent
 *            (anton_source_note_rings), each note's pitch, pressure and
 *            timbre a UMP expression record of its id there (API 28, N3;
 *            the JACK port plain's); plain without a ring;
 *   null     the default: "ids" when a note ring is attached, else plain.
 * (ANTON_EINVAL for another value.) */

/* API 22: zynthian's note rings for the source in slot (0-71; no source
 * needed: the slot's, kept across loads until replaced): out_ring a
 * zynring v2 ring (zynlibs/zynring.h: magic, version 2, records of
 * zynring_midi, 32 bytes, a capacity a power of 2) Anton writes, in_ring
 * one it reads (API 23, N2: the router's output ring of the source's
 * chain; "Note ids" above); NULL none (today's
 * behaviour). The audio thread of the slot's JACK client or host-I/O
 * port writes one record per message it places on midi_out from an
 * output encoded "ids" (or the default), at its frame (jack_last_frame_time
 * + offset), only while a cursor is live: the note's id (0 for channel
 * messages and stray note offs), its parent (midi.parent), the flags
 * (0x20, ANTON_ZYNRING_MIDI_REPLAY, zynring.h's ZYNRING_MIDI_REPLAY: the
 * parent's modulation from its start), zmip and zmop 0xFF, the
 * source channel and key; a note's pressure as a poly pressure record,
 * its pitch and timbre not yet (no record kind). Once a cycle it calls
 * zynring_watchdog. Not from the audio thread: it returns when no cycle
 * uses the old ring any more (the caller may free it then; the in ring's
 * cursor given back). The rings are the slot's, not the source's:
 * anton_source_unload and anton_source_load keep them (a host-I/O port
 * goes on writing and reading them), until they are replaced; detach with
 * NULLs before freeing them. ANTON_EINVAL:
 * not such a ring, a slot out of range. */
#define ANTON_ZYNRING_MIDI_REPLAY 0x20
#define ANTON_NOTE_ID_ORIGIN 4
int anton_source_note_rings(anton_runtime *rt, int slot, void *out_ring, void *in_ring);

/* --- page views and input (docs/surface-link.md 6c: 02 52, 14 53-14 56) --- */

/* The page view, 01 52's JSON document, of page (1-based; 0: the current
 * one) into *json (anton_free):
 *   {"version":1,"projectId","page":{"id","name"},"controlSetId","row",
 *    "selectedControlId","pages":[{"id","name","hidden"[,"detail":true]}],
 *    "controls":[{"id","type","variant","mode","name","color","visible",
 *      "controlSetId","bounds":[x,y,w,h],"cell":{"row","column"},
 *      "span":{"columns","rows"},"inputs":[{"potId","valueId"}],
 *      "activeValueId","values":[{"id","min","max","default","value",
 *      "midiValue","text","message":{...},"items":[{"value","label"}]}],
 *      "custom":bool,"hasPaint":bool,"hasPotCallback":bool,
 *      "hasTouchCallback":bool,"hasSwitchCallback":bool,"button":n}],
 *    "groups":[{"id","name","color","variant","visible","bounds":[x,y,w,h],
 *      "cell":{"row","column"},"span":{"columns","rows"}}],
 *    "knobs":[{"potId","controlId","valueId"} x 12],
 *    "grid":{"columns","rows","device"},
 *    "buttons":[{"slot","controlId","potId"}],
 *    "overlay":null | {"page","name","bounds":[x,y,w,h],"cell":{"row","column"},
 *      "span":{"columns","rows"},"controlSetId"}}
 * grid (API 11): the grid "cell" and "span" count in, the preset's device's:
 * {"columns":6,"rows":6,"device":"mk2"}, or for a Mini preset (its
 * targetDevice "mini": a project's mini layout, anton_source_layout)
 * {"columns":4,"rows":2,"device":"mini"}. A Mini preset's cells are the
 * Mini's (read back from the scaled bounds, so a script's setBounds shows),
 * 1-based as the mk2's; its context buttons are row 3, below the grid, a
 * control there has "button" 1-4 (every other control 0), and "buttons"
 * lists the four (slot 1-4, the control in it or null, a shown one before
 * a hidden one, and its switch-only pot 9-12); an mk2 preset's "buttons" is
 * []. A Mini preset's pots are the Mini's: "inputs" and "knobs" 1-4 the
 * upper row of knobs, 5-8 the lower, 9-12 the context buttons (switches
 * only: anton_switch_pot reaches them, anton_turn_pot and anton_touch_pot
 * do nothing there); one control set. A group's cell and span as a
 * control's (in a Mini preset the label band over the context buttons is
 * row 3). hasSwitchCallback (API 11): its script set setSwitchCallback
 * (anton_switch_pot reaches it).
 * bounds are Electra One pixels (1024 x 600 screen); custom: a Custom control;
 * hasPaint: it has a Lua paint callback (a widget, L3); hasPotCallback:
 * its script set setPotCallback or setPotTouchCallback (anton_pot_control
 * reaches it); hasTouchCallback: setTouchCallback (anton_touch_control) (API
 * 4). Every control of
 * the page, hidden ones included.
 * groups: the page's groups (the labelled frames and label bars around
 * controls), in id order, hidden ones included, from the firmware's live
 * group objects: a script's group:setLabel, setColor, setVisible,
 * setBounds, setSlot, setHorizontalSpan, setVerticalSpan and setVariant
 * show (the preset file does not have them). name is the label (a group
 * whose label Lua empties is hidden, as on the unit); color RGB hex;
 * variant "default", "highlighted" or "buttonlike" (the preset's names);
 * cell and span as a control's (the cell the top left corner is nearest:
 * a frame is in the row of the controls it holds, a label bar, 16 pixels
 * high, in the row of the controls under it; a span at least 1). A change
 * to a group gives CONTROLS_CHANGED (below). For a page other than the current one
 * "knobs" names no controls. ANTON_EREFUSED: no such page.
 * A source not on screen: its current page and control set are the ones
 * its script chose; "row" 1, "selectedControlId" 0; a knob is the first
 * shown control of the page and set with an input on it; the active value
 * of a control is the one anton_set_active_value chose, else its first
 * input's.
 * Detail pages (API 15, S1b-1): a page the preset marks "detail": true
 * (the .epr's page field; an .eproj's page entry passes it through) is no
 * page of its own in the navigation (the page selection, next, previous)
 * and is listed with "detail":true in "pages" (and anton_pages). A script
 * shows one over its current page with pages.showDetail(pageId): a framed
 * panel over the dimmed page, as the unit's detail windows. One at a time
 * per source; it closes with pages.closeDetail(), anton_detail_close, a
 * touch outside the panel (Anton's window), a switch of the current page,
 * an unload, a reload or a state restore (a pinned source moved off the
 * screen and back keeps it). "overlay" says which shows (null: none) in
 * every page view of the source: "bounds" the panel (Electra One pixels:
 * the detail page's shown controls and groups together, with a 10 pixel
 * margin), "cell" and "span" the cells of the page's grid (6 x 6, the
 * Mini's 4 x 2) its shown controls cover: the panel's grid is the page's,
 * and its controls' cells in anton_page_view(slot, detailPage) are on
 * that grid as any page's. "controlSetId" the control set (1-3) whose
 * knobs its controls take: the lowest any of its shown controls with an
 * input is in. While a detail shows the knobs go to it: "knobs" names
 * controls in the detail page's view and none in the current page's,
 * anton_turn_pot, anton_touch_pot and anton_switch_pot reach its controls,
 * as do the hardware knobs on screen, and anton_set_active_value and
 * anton_step_active_value take its controls as well as the page's; when it
 * closes the knobs return to the page. Touches: on screen the panel's
 * controls take the touches on it; anton_touch_control reaches any
 * control by id. */
int anton_page_view(anton_runtime *rt, int slot, int page, char **json, int timeout_ms);
/* The pages: {"current":N,"device":"mk2"|"mini","pages":[{"id":N,"name":"...",
 * "hidden":false}]}; device (API 11): the preset's (the page view's
 * "grid"), so a host can lay a source's pages out before it asks for one;
 * a detail page has "detail":true (API 15, S1b-1) */
int anton_pages(anton_runtime *rt, int slot, char **json, int timeout_ms);
/* API 15 (S1b-1): the detail page shown over the source's current page
 * closed, as its script's pages.closeDetail() does (a host's back button);
 * an ANTON_VIEW_OVERLAY close follows. ANTON_EREFUSED: none was shown (a
 * caller that queues, timeout_ms 0, learns nothing of that: the page view's
 * "overlay" says beforehand). */
int anton_detail_close(anton_runtime *rt, int slot, int timeout_ms);

/* 14 55: value value_id (NULL: the control's active value) of control set to
 * a display value (rounded; a list's: an overlay item's value), as a fader
 * on the surface: the MIDI goes out, the value's function and callbacks
 * run, a value event follows. API 17: the value's function runs at the
 * firmware's next pass (not at the map pass, up to 25 ms later), so what it
 * recolours is reported (ANTON_VIEW_CHANGED) about 1 ms after the call. A
 * script's parameterMap.set and .apply do the same (since 2026-12-15, still
 * API 17): a change a value function makes in turn (Step Seq's tap toggling
 * its step on the release) is reported about 1 ms later, not 25 ms. */
int anton_set_value(anton_runtime *rt, int slot, int control, const char *value_id,
                 double display_value, int timeout_ms);
/* the same by steps (a relative value takes only steps) */
int anton_step_value(anton_runtime *rt, int slot, int control, const char *value_id, int steps,
                  int timeout_ms);
/* the same to the value's default */
int anton_reset_value(anton_runtime *rt, int slot, int control, const char *value_id,
                   int timeout_ms);

/* Knob steps. The unit's knobs are endless 360-degree potentiometers
 * without detents, read as 8192 counts a turn (src/Hardware/Pot.h). This
 * firmware applies no velocity acceleration: a turn is scaled by what it
 * drives alone (src/Events/ChangeAccumulator.h, whose comment tells why the
 * old acceleration tables, up to 500x, were dropped; the mk2 documents
 * none): a proportional value (a fader, a knob, a long range) spans its
 * whole range in 300 degrees, whatever its resolution; a discrete one (a
 * list, a pad, a range so short that a value would cost more than 45
 * degrees, or no value at all) moves one entry per 45 degrees, encoder
 * fashion. Fractions are banked until the next turn and forgotten at the
 * knob's touch end. A value's "sensitivity" in the preset scales both.
 *
 * One knob step of the API is 1/64 turn (5.6 degrees, 128 counts; with
 * ANTON_POT_FINE or ANTON_POT_TURN_FINE 1/512 turn): a proportional value spans
 * its range in 53.3 steps (a 0-127 value: 2.4 values a step; the span,
 * max - min, counts), a discrete
 * one moves an entry per 8 steps.
 *   - anton_turn_pot on the source on screen: exactly that, through the same
 *     scaling as the knob (14 53). On a source not on screen (every library
 *     source unless anton_source_foreground put it on screen) the same with
 *     ANTON_POT_KNOB_STEPS (API 6): the knob's value (page view "knobs")
 *     scaled as the unit scales it (a list or pad an entry per 8 steps, a
 *     proportional value its span in 53.3), the fractions banked per slot,
 *     knob and control until anton_touch_pot(on 0) or ANTON_POT_WITH_TOUCH's end;
 *     a Custom control's turn to its knob callback as ANTON_POT_TURN. Without
 *     the flag (the default, kept for API 5 callers) it is a plain value
 *     step per delta (ANTON_POT_FINE: delta / 8, at least one), as
 *     anton_step_value: no scaling, nothing banked. A list's knob on screen
 *     steps from the index its component shows, which the repaint pass
 *     brings up to date within 25 ms (the unit's ListControl::stepIndex):
 *     turns of a list faster than that may start from a stale index there,
 *     not off screen.
 *   - anton_pot_control with ANTON_POT_CHANGE hands delta to the script's knob
 *     callback as event.delta unchanged. On the unit event.delta is the
 *     scaled change above for the value on that knob, so delta 1 there is
 *     one value of it: 1.5 degrees of the unit's knob for Euclidean's
 *     quick values (-100..100: a span of 200 in 300 degrees, 3.75 a knob
 *     step),
 *     which its script divides by 6 again - one pulse per 6 deltas, 9
 *     degrees on the unit. With ANTON_POT_TURN
 *     (ANTON_POT_TURN_FINE) delta is knob steps, scaled as the unit scales its
 *     knob for that value (banked per slot, control and knob, forgotten at
 *     ANTON_POT_TOUCH_UP); the callback hears ANTON_POT_CHANGE with the whole
 *     change, nothing while it is below one.
 *
 * Recommendation for a host encoder with detents (24 a turn, 15 degrees
 * each, as zynthian's): anton_pot_control(ANTON_POT_TURN) with 3 steps a detent,
 * 16.9 degrees of the unit's knob, so a widget moves as far per degree as
 * it does on the unit (ANTON_POT_TURN_FINE with 3 for fine); anton_turn_pot on a
 * source on screen likewise 3 a detent. ANTON_POT_CHANGE with 3 a detent (1
 * fine) also works, but its speed depends on each value's range. */
#define ANTON_POT_FINE 1       /* steps of 1/512 turn instead of 1/64 */
#define ANTON_POT_WITH_TOUCH 2 /* a touch begin before the turn, an end after */
#define ANTON_POT_KNOB_STEPS 4 /* API 6: delta is knob steps on a source off screen
                               too, scaled as the unit's knob (see "Knob
                               steps"); on screen it changes nothing */
/* 14 53: knob pot (1-12, of the current control set) turned by delta steps
 * of 1/64 turn, as the hardware does it (the firmware does the value
 * math). A source not on screen: with ANTON_POT_KNOB_STEPS the same scaling
 * (above); without it the knob's value (page view "knobs") stepped by delta
 * (ANTON_POT_FINE: delta / 8), as anton_step_value */
int anton_turn_pot(anton_runtime *rt, int slot, int pot, int delta, int flags, int timeout_ms);
/* 14 54: knob pot touched (on 1) or let go (0); for a source not on
 * screen only the end means something: it forgets the knob steps banked
 * towards the next value (ANTON_POT_KNOB_STEPS), as the unit's touch end does */
int anton_touch_pot(anton_runtime *rt, int slot, int pot, int on, int timeout_ms);
/* API 11: knob pot (1-12, the page view's "knobs" numbering) pushed (down 1)
 * or let go (0), as the Mini's push encoders and context buttons (pots
 * 9-12 of a Mini preset) are: the control the knob turns now (the page
 * view's "knobs"; on screen or not) hears it in the callback its script
 * gave control:setSwitchCallback, called with the control and the knob
 * events' table (LUA-API.md): {type = 1 pressed or 3 released, id = pot - 1,
 * valueId = that input's value, delta = 0}. Nothing else happens: no value
 * changes (a pad on a context button is pressed through anton_set_value as
 * any pad). ANTON_OK also when no control with a switch callback is on the
 * knob (the page view's "hasSwitchCallback" says beforehand). */
int anton_switch_pot(anton_runtime *rt, int slot, int pot, int down, int timeout_ms);
/* 14 56: the value a control's knob turns (its handle); a control of the
 * current page (not on screen: any value of a multi-value control) */
int anton_set_active_value(anton_runtime *rt, int slot, int control, const char *value_id,
                        int timeout_ms);
/* the next (direction > 0) or previous handle */
int anton_step_active_value(anton_runtime *rt, int slot, int control, int direction,
                         int timeout_ms);

/* --- rings (non-blocking; each returns the number of entries read, or an
 * error; *overflow, when not NULL, gets 1 if entries were lost since the
 * last read, and the flag is cleared). A dead runtime's values, lanes and
 * view rings hand out what is left, then answer ANTON_EDEAD; anton_read_log keeps
 * working, so the cause can be read (API 4). Each ring drains on its own:
 * one poll may still get entries from one ring while another already
 * answers ANTON_EDEAD (use anton_alive for the runtime's state). --- */

/* the origin of a value change (7E 63's "origin") */
#define ANTON_ORIGIN_INTERNAL 0 /* the panel, the surface calls */
#define ANTON_ORIGIN_MIDI 1
#define ANTON_ORIGIN_LUA 2
#define ANTON_ORIGIN_MODULATION 3
#define ANTON_ORIGIN_FILE 4

/* a value of a source changed (7E 63, every source's, slot its own; at
 * most one per value every 20 ms, the last always) */
typedef struct {
    int32_t slot;
    int32_t control;
    double value;       /* the display value (a list's: the index) */
    int32_t midi_value; /* -1: not set */
    int32_t origin;     /* ANTON_ORIGIN_* */
    char value_id[32];
    char text[48];      /* what the screen shows (formatter, overlay label) */
} anton_value_event;
/* 1024 entries */
int anton_read_values(anton_runtime *rt, anton_value_event *events, int max, int *overflow);

/* a data pipe's latest sample (pipe.send): the lanes are a table of up to
 * 64, each with the number of samples published so far (seq). A lane is
 * read when its seq has grown since the last anton_read_lanes; *overflow: a
 * 65th lane was not kept. */
typedef struct {
    uint64_t seq;
    int32_t slot;
    float value; /* the raw float the script sent (anton_lanes: the range) */
    char name[64];
} anton_lane_sample;
int anton_read_lanes(anton_runtime *rt, anton_lane_sample *lanes, int max, int *overflow);
/* the lanes of slot (-1: all) as JSON (anton_free): [{"slot","bank","bankSlot",
 * "name","samples","min","max","range":"0..1"|"-1..1"|"raw"|"unknown",
 * "declared","timing"}], every pipe the presets acquired; min and max are what
 * has been seen (null before the first sample). "declared" (API 10, null when
 * none): the range the sender declared, "0..1" or "-1..1" (a native
 * modulation's pipe target: its output's range, docs/modulation.md); the
 * range is the declared one from the start, else what has been seen.
 * "timing" (API 9; null without two samples) is of the samples sent since the
 * previous anton_lanes call that listed the lane, before the lane_rate throttle: {"intervals",
 * "meanMs","sdMs","maxMs"} between their arrivals (when the firmware sent
 * them, host clock), {"stampMeanMs","stampSdMs","stampMaxMs"} between their
 * own time stamps (a native modulation stamps each sample with its exact
 * time on the engine's grid), "maxStep" the largest change between two.
 * "id" (API 13; null before the lane's first sample): the lane's id in the
 * timestamped samples (anton_read_lane_samples), 1, 2, ... in the order
 * the lanes appear, never given to another lane in the runtime (a source
 * loaded again gets new ids for its lanes).
 * "label" (API 20; null when none): a name for people the sender gave the
 * lane (a modulation's {output = N, name = ...} target: anton.lv2 shows it
 * as its CV output's name) */
int anton_lanes(anton_runtime *rt, int slot, char **json, int timeout_ms);

/* Timestamped lanes (API 13): every sample a data pipe carries, with its
 * time, not only the latest (anton_read_lanes keeps working beside it,
 * lane_rate throttles only that table).
 *
 * One ring for all lanes of all sources, 8192 samples (8 lanes at 1 kHz
 * for a second: a 100 ms read interval has ten times the room). Filled on
 * the firmware thread as each sample is sent (pipe.send; a native
 * modulation's pipe target, from the 1 kHz tick in the timer interrupt):
 * the producer is lock-free and never blocks on a reader. A reader that
 * falls more than 8192 samples behind loses the oldest: *overflow is set
 * and the seq numbers jump (the number lost is the gap). *overflow is
 * also set when a sample of a lane the table had no room for (a 65th)
 * was not kept. Read from one thread or several (the reads are
 * serialised: each sample is handed out once).
 *
 * time_us: CLOCK_MONOTONIC in microseconds (clock_gettime; Python's
 * time.monotonic_ns() // 1000), the sender's stamp: a native modulation's
 * sample the exact time on the engine's 1 ms grid it was computed for
 * (consecutive samples of a lane exactly 1000 apart, unless the engine
 * missed a tick: anton_stats "modulation" "missed"; and but for the
 * mapping's refinement: the firmware stamps in micros(), which the library
 * maps to CLOCK_MONOTONIC by the smallest difference of paired readings it
 * has seen, so a later, better reading moves every later stamp once, by a
 * few us on a machine, some tens of us in a VM), a script's
 * pipe.send the time of the call. JACK's own clock (jack_get_time) is not
 * always CLOCK_MONOTONIC: pipewire-jack's is, jackd2's on Linux is
 * CLOCK_MONOTONIC_RAW, apart from it by what NTP has slewed since the boot
 * (a second in a VM minutes after its boot). A host mapping time_us itself
 * adds the offset, jack_get_time() minus CLOCK_MONOTONIC read together, as
 * the library does for jack_frames.
 * jack_frames (flags & ANTON_LANE_JACK_FRAMES): time_us as a JACK frame
 * time (jack_time_to_frames of one of the runtime's running JACK clients,
 * mapped at the read with the offset of JACK's clock taken then; wraps at 2^32 as jack_nframes_t does); none without
 * a JACK client. A sample's frame minus the jack_last_frame_time() of a
 * process cycle is its offset into that cycle (negative: in the past).
 *
 * seq: the sample's number in the ring (all lanes), consecutive; a gap
 * means samples not handed out (overflow, a lane gone, API 14: the rules). lane_id and
 * name: the lane's (anton_lanes "id" maps it to the range); slot: the
 * sender's. The samples of a lane gone (its source unloaded, or another
 * preset loaded or a state restored into its slot) are dropped from the
 * ring, also those not yet read. Values are the raw floats sent
 * (anton_lanes "range").
 *
 * API 14:
 *
 * lane_seq (anton_lane_slim): the sample's number in its lane, 0, 1, 2 ...
 * from the lane's first sample, given as it is sent (anton_lanes "samples"
 * counts them; API 20: lane_seq counts the lane's records in the ring,
 * its markers too, and anton_lanes "samples" the latest-value table's,
 * the same without a lookahead); consecutive per lane but where samples of
 * the lane were lost in the ring, or left out by a rule (below), or (API
 * next) held by the reader and revised by a marker (the gap ends at it). ANTON_LANE_LOST in
 * flags (both calls): samples of this lane were lost in the ring (an
 * overflow) since the lane's last sample handed out, not those a rule left
 * out: a reader restarts that lane only (its ramp from this sample). The
 * ring's seq stays as it was (all lanes; *overflow as before).
 *
 * jack_frames' basis (API 14, documented; unchanged since API 13): the
 * frame time of the JACK server the runtime's own clients run on (the
 * sources' clients, anton_source_load's jackname: the server the host
 * uses too), by jack_time_to_frames of the first of them running, so
 * against that server's frame clock, as the host's own client sees it.
 * JACK's clock (jack_get_time) is CLOCK_MONOTONIC_RAW with jackd2 and
 * CLOCK_MONOTONIC with pipewire-jack (apart by NTP's slewing since the
 * boot: up to seconds), so time_us is not passed as it is: the library
 * measures the offset between the two clocks (CLOCK_MONOTONIC, then
 * jack_get_time, back to back) at every read call that maps frames, once
 * per 256 samples, and maps time_us minus it; right under both servers.
 * Accuracy: the offset's own reading, a microsecond or two (the two
 * calls' distance), plus the clocks' drift over a sample's age at the read
 * (slewing is at most 500 ppm, usually far less: under 50 us for a sample
 * 100 ms old, typically about 1), plus jack_time_to_frames' own estimate
 * of the current cycle (its DLL: a frame or two, more where the period
 * jitters). A host converting time_us itself does the same: offset =
 * CLOCK_MONOTONIC now - jack_get_time() now. None without a running client
 * (MIDI transport, or before the first source's client starts).
 *
 * Rules (anton_lane_rules): the reader's choice of lanes and their rate,
 * applied in the library as the ring is read, before the samples are
 * converted or copied: the producer is untouched (lock-free, no
 * allocation, every sample into the ring as before), and the samples left
 * out are read from the ring and dropped (they count as read: no overflow
 * from them). The rules are a reader's (below): anton_lane_rules sets the
 * default reader's (both its read calls), anton_lane_reader_rules an
 * opened reader's; n = 0 (the default) is every sample of every lane, API
 * 13's behaviour. Each rule matches a lane by
 * lane_id (not 0: that lane only, slot and name not looked at) or, with
 * lane_id 0, by slot (-1: any) and name ("": any); a lane takes the first
 * rule that matches it, and a lane no rule matches is left out. Rules
 * naming ids or slots that have no lane (none yet, or gone) match nothing
 * and are harmless. Lane ids are per runtime and never reused: a source
 * loaded again (or a state restored into its slot: its script makes its
 * pipes again) has new ids, which a rule by id does not match until it is
 * set again with them; a rule by slot and name matches the new lane at
 * once. The rules by slot and name are the robust choice for a host that
 * routes "slot S's lane NAME" (zynthian's modulation manager); by id is
 * for one lane exactly, the instance it saw. A new set of rules replaces
 * the old at once (the samples still in the ring are read under it).
 *
 * Decimation (max_rate_hz > 0): at most one sample per point of an evenly
 * spaced grid, the multiples of the period (1e6 / max_rate_hz us, rounded
 * to whole us) on CLOCK_MONOTONIC (the same points for every lane), and of
 * the samples around a point the one nearest it (not the first N of a
 * second): a sample before the point is kept when the lane's next one
 * (expected the lane's last interval later) would be farther from it, else
 * the first at or after it. None is held back to decide (a kept sample is
 * handed out at the read that finds it). A 1 kHz LFO at max_rate_hz 100
 * gives 100 a second, 10 ms apart, each within half the lane's interval
 * of its grid point; a lane slower than max_rate_hz keeps every sample.
 * The values are the samples' own (not averaged), at their own time_us: a
 * reader interpolating between them stays on the waveform. Under a new set
 * of rules a lane's first kept sample is the one at (or nearest) the next
 * grid point. max_rate_hz 0: every sample. */
#define ANTON_LANE_JACK_FRAMES 1 /* anton_lane_stamped.flags: jack_frames is set */
#define ANTON_LANE_LOST 2        /* API 14: samples of this lane lost in the ring before it */
/* API 20 (lane lookahead, below): what the record is. A sample is AHEAD
 * or LIVE; a MARKER is no sample */
#define ANTON_LANE_AHEAD 4  /* a sample published before its time (time_us
                               was in the future when it was made): a
                               prediction that holds unless a marker of a
                               later revision revises it */
#define ANTON_LANE_LIVE 8   /* a sample published at or after its time: a
                               script's pipe.send (its time the call's),
                               the engine's without a lookahead, or one it
                               made late (after a stall) */
#define ANTON_LANE_MARKER 16 /* a revision marker: the lane's samples from
                               time_us (jack_frames) on are revision rev's;
                               value is 0 and means nothing */
typedef struct {
    uint64_t seq;
    uint64_t time_us;     /* CLOCK_MONOTONIC, us */
    uint32_t lane_id;     /* anton_lanes "id" */
    int32_t slot;
    float value;
    uint32_t jack_frames; /* with ANTON_LANE_JACK_FRAMES */
    int32_t flags;        /* ANTON_LANE_* */
    uint32_t rev;         /* API 20: the lane's revision (API <= 19: the
                             field "reserved", 0) */
    char name[64];
} anton_lane_stamped;
/* up to max samples, oldest first: the number read (0: none waiting) */
int anton_read_lane_samples(anton_runtime *rt, anton_lane_stamped *samples, int max,
                            int *overflow);

/* API 14: a sample without the name (the lane's from anton_lanes by
 * lane_id), with its lane_seq; 48 bytes */
typedef struct {
    uint64_t seq;         /* the ring's (all lanes) */
    uint64_t lane_seq;    /* the sample's number in its lane */
    uint64_t time_us;     /* CLOCK_MONOTONIC, us */
    uint32_t lane_id;     /* anton_lanes "id" */
    int32_t slot;
    float value;
    uint32_t jack_frames; /* with ANTON_LANE_JACK_FRAMES */
    int32_t flags;        /* ANTON_LANE_* */
    uint32_t rev;         /* API 20: the lane's revision (API <= 19: the
                             field "reserved", 0) */
} anton_lane_slim;
/* as anton_read_lane_samples, the same ring and rules */
int anton_read_lane_samples_slim(anton_runtime *rt, anton_lane_slim *samples, int max,
                                 int *overflow);

/* API 14: a rule of a reader's (see above) */
typedef struct {
    uint32_t lane_id;    /* not 0: this lane only */
    int32_t slot;        /* with lane_id 0: the sender's slot, -1 any */
    char name[64];       /* with lane_id 0: the lane's name, "" any */
    float max_rate_hz;   /* 0: every sample; else at most this many a second */
    int32_t reserved;    /* 0 */
} anton_lane_rule;
/* the default reader's rules, up to 64, replacing the last (n = 0: every
 * lane, every sample). ANTON_EINVAL: more than 64, max_rate_hz not 0..1e6,
 * a slot not -1..71 (with lane_id 0), a name without its NUL. */
int anton_lane_rules(anton_runtime *rt, const anton_lane_rule *rules, int n);

/* API 14: readers of their own. Each has its own read position in the
 * ring, its own rules and its own overflow and lost accounting: a reader
 * that falls behind (more than the ring's 8192 samples) loses only its own
 * samples, the others none; the producer never waits for any of them (it
 * does not know them). Up to 4 opened beside the default reader (the one
 * anton_read_lane_samples, anton_read_lane_samples_slim and
 * anton_lane_rules read, open from the runtime's start). An opened reader
 * starts at the ring's newest sample (none older), with no rules; its
 * lane_seq continuity from there (ANTON_LANE_LOST only for its own
 * losses). Reads, rules and close of one reader are serialised (a lock
 * each); different readers read side by side from any threads. The
 * readers go with the runtime (anton_destroy); a reader closed or of a
 * runtime gone is ANTON_EINVAL. anton_stats "rings" "lanes" "samples":
 * the default reader's "queued", "lost", "rules" and "readers", the opened
 * ones' [{"queued","lost","rules"}]. API 20: each reader's "horizonUs",
 * "held" (records waiting for its horizon) and "busy" (try_read's
 * ANTON_EBUSY answers); "lookaheadUs" (the engine's) and "frameJumps". */
typedef struct anton_lane_reader anton_lane_reader;
/* NULL when 4 are open (ANTON_EBUSY, anton_last_error) */
anton_lane_reader *anton_lane_reader_open(anton_runtime *rt);
int anton_lane_reader_close(anton_lane_reader *reader);
/* as anton_lane_rules, the reader's own */
int anton_lane_reader_rules(anton_lane_reader *reader, const anton_lane_rule *rules, int n);
/* as anton_read_lane_samples_slim, from the reader's own position */
int anton_lane_reader_read(anton_lane_reader *reader, anton_lane_slim *samples, int max,
                           int *overflow);

/* Lane lookahead (API 20; docs/lane-lookahead-plan.md, docs/modulation.md)
 *
 * The native modulation engine's values are functions of their parameters
 * and of time (or of the transport's position), so it publishes each pipe
 * target's samples ahead of their time: a host that renders them at frames
 * (a JACK process callback) has every sample before its frame and adds no
 * latency. Revised when an event changes them. The latest-value table
 * (anton_read_lanes) and anton_lanes keep the value at now. Markers and
 * revisions are of the timestamped samples only (both read calls and the
 * opened readers; anton_lane_stamped has rev and the flags too).
 *
 * Horizons. Each reader has its own: it is handed a sample once the
 * sample's time_us is at most its horizon ahead of now (CLOCK_MONOTONIC at
 * the read), never earlier; the records further ahead wait in the reader
 * (up to 4096 a reader: lanes x (its lag behind the engine's horizon, ms)
 * <= ~4096, so about 40 lanes at 100 ms; more are lost: ANTON_LANE_LOST,
 * *overflow) and come at a later read. The default reader starts with anton_options
 * .lane_lookahead_us (anton_lane_horizon changes it), an opened one with 0
 * (anton_lane_reader_horizon). The engine computes ahead to the largest
 * horizon of the open readers (at most 100 ms; while every open reader's
 * horizon is 0, each sample is published at its tick, as API 19 did,
 * flagged LIVE). A reader
 * of horizon 0 beside one of 8 ms gets each sample at its time (it was made
 * ahead: AHEAD). Revisions within a reader's horizon reach it as they come.
 * The first sample of a modulation, of a revision (the tick after the
 * event) and after a stall is published at its time: LIVE. A stall of the
 * firmware thread longer than the horizon leaves the times it passed
 * without samples (as missed ticks did); the rest come when it ends.
 *
 * What is made ahead: LFOs (free and synced), the random shapes, tables,
 * steps (with glide), an envelope's curve (an envelope not triggered is 0
 * ahead; after its trigger its curve with the sustain held, until its
 * release). Not ahead: a script's pipe.send (LIVE, its time the call's), an
 * event (a trigger, a note) until it happens: a revision from then.
 * Synced lanes follow the transport's predicted position: the host's
 * transport (ANTON_TRANSPORT_JACK, a host-I/O port's: the position at a
 * frame and the tempo, as S2's patterns, at most 250 ms past the latest
 * position) or the MIDI clock's pulses as the clock's lock has them (at
 * most six pulses, or 20 ms, past the last).
 *
 * Revisions. Each lane has a revision number, rev, 0 from its first
 * record, one more at each marker; every sample carries its lane's rev. An
 * event that changes a lane's future is a revision: the lane's marker
 * (ANTON_LANE_MARKER, time_us and jack_frames its time t0), then, unless
 * the lane ends there, its samples again from t0 with the new rev, in
 * increasing time. The events: a modulation's :set{}, :trigger(),
 * :release(), :stop() (and modulation.stopAll, its source's suspension:
 * the marker with no samples after it), a note that triggers or releases an
 * envelope; for synced lanes a transport start, stop, continue or
 * relocation (t0 the event's time), a tempo change or the clock's drift
 * moving the prediction by more than 0.5 ms at the furthest sample
 * published (t0 the engine's tick: now); a jump in the JACK frame mapping
 * (below; every lane made ahead, t0 now). t0 is the first time on the
 * engine's 1 ms grid not reached at the event, or the event's time when
 * that is later; it never reaches into the engine's past, but a reader that
 * is behind (or whose horizon took samples further ahead than the event's
 * time) may have rendered past t0 already: for it the marker means "from
 * now".
 *   At most one revision per lane per engine tick (1 ms): the events of a
 * tick are taken together, from the earliest's time. Its cost in the ring:
 * the marker and the whole window again (the horizon's samples: 8 at 8 ms,
 * 100 at the 100 ms cap), so a lane turned at 100 events a second at 100 ms
 * puts 10000 more records a second into the ring of 8192: four such lanes
 * are about 44000 a second, which a reader must read at least every ~180
 * ms (tests: every 20 ms, none lost). anton_stats "modulation"
 * "revisions" and "revisedRecords" (the samples made again); anton_lanes
 * "rev" each lane's revision.
 *   A MIDI clock that stops without a Stop: a synced lane on it (not on the
 * host's transport) is lost when no pulse arrived for two pulses' length
 * plus 10 ms after the last one's arrival (52 ms at 120 BPM; a pulse
 * arrives up to a period after its frame): a marker then, no samples after
 * it (the lane holds, as after Stop) until a pulse comes again (the
 * samples from then on, the same revision). So a renderer plays at most
 * that long of a dead clock's prediction. anton_stats "modulation"
 * "clockLosses".
 *   Mixed senders: two modulations on one pipe, or a modulation and a
 * script's pipe.send on it, put their records into the lane in the order
 * they are published, not by time (and share its revisions): not
 * supported for rendering. The library logs it once per lane (at the
 * first pipe.send on a lane the engine publishes on).
 *   A marker always precedes its revision's samples (one ring, one
 * producer). The reader's rule: keep per lane the highest rev seen. A
 * marker of a higher rev: drop the lane's held samples with time >= its
 * time_us (clamped to the reader's own render position: what it rendered
 * stays) and take the rev. A sample of a lower rev than the lane's: stale
 * (the library drops those of its own held records already, so a reader
 * sees none but those handed out before the marker). Samples before a
 * marker's time stay valid. A marker with no samples after it (a stop, a
 * suspended source): the lane holds its last value from there (a host
 * holds or releases its target as it chooses).
 *   Rules and decimation never drop a marker of a lane the reader takes;
 * a decimated lane's grid starts again at the marker, never above the
 * rule's rate: its first sample after the marker is handed out at once
 * when the lane's last one handed out is at least 1 / max_rate_hz earlier,
 * else at the grid point at or after that (a knob turned at 100 Hz does
 * not raise a 50 Hz reader's rate). lane_seq counts every record of the lane,
 * markers too: a gap in it is records lost (samples or markers), and
 * ANTON_LANE_LOST on the next record handed out (a marker lost: restart
 * the lane, as for samples). The library's held records of a lane
 * revised by a marker are dropped as the rule drops them (they are not
 * counted as lost: the reader never needs them).
 *
 * Time and frames. time_us of a sample made ahead is its future time on
 * CLOCK_MONOTONIC (the engine's grid, exact). jack_frames (with
 * ANTON_LANE_JACK_FRAMES) is mapped at the read, as for every sample, from
 * the JACK cycle clock the runtime's clients publish each process cycle
 * (the cycle's first frame, its start and the next cycle's start, JACK's
 * DLL estimates, moved to CLOCK_MONOTONIC by the offset of the two clocks
 * read in that cycle): frame = the cycle's frame + (time_us - its start) x
 * the cycle's frames per us, rounded, as jack_time_to_frames maps it. A
 * future time is extrapolated from that cycle: off by the DLL's rate error
 * over the distance (well under a frame at 100 ms). Two corrections:
 *   - a jump of the mapping (a cycle whose first frame is more than 1 ms
 *     from where the last cycle's clock put it: an xrun that reset JACK's
 *     DLL, a server restarted, freewheeling): the frames handed out before
 *     it are off by the jump. Counted (anton_stats "rings" "lanes"
 *     "samples" "frameJumps") and every lane made ahead revised from now:
 *     its marker and its samples again, mapped anew.
 *   - the firmware clock's refinement (time_us's own mapping, API 13: a
 *     better reading moves later stamps once, by a few us, tens in a VM):
 *     a stated tolerance, no marker.
 *
 * anton_lane_reader_try_read: anton_lane_reader_read for a real-time
 * thread (a JACK process callback). It takes the reader's lock with a
 * try-lock: while another call holds it (anton_lane_reader_rules,
 * _horizon or _close of the same reader at this moment) it answers
 * ANTON_EBUSY at once, with no samples (*overflow 0); call again in the next
 * cycle. Otherwise the same result as anton_lane_reader_read: no
 * allocation, no wait, no logging, no system call but clock_gettime (the
 * ring is lock-free, the lane table is read through a lock-free copy, the
 * frames from the cycle clock); errors are only returned (anton_last_error
 * unchanged). One thread per reader at a time (a reader read from a
 * process callback is read nowhere else). anton_stats never holds a
 * reader's lock. */
/* the default reader's horizon (us, 0-100000): ANTON_EINVAL beyond */
int anton_lane_horizon(anton_runtime *rt, int horizon_us);
/* an opened reader's horizon (us, 0-100000; 0 when opened) */
int anton_lane_reader_horizon(anton_lane_reader *reader, int horizon_us);
/* real-time safe: up to max samples, the number read; ANTON_EBUSY (no
 * samples) while the reader's lock is held elsewhere; ANTON_EINVAL (a
 * reader not open, no room), ANTON_EDEAD as anton_lane_reader_read */
int anton_lane_reader_try_read(anton_lane_reader *reader, anton_lane_slim *samples, int max,
                               int *overflow);
/* API 20: a lane's sender slot and name by its id (anton_lane_slim's
 * lane_id), for a real-time reader that renders lanes by name (anton.lv2's
 * CV outputs: the lanes "out1" to "out4" of its slot). Real-time safe, as
 * try_read: the lane table's lock-free directory, no allocation, no error
 * text. slot and name may be NULL; name gets at most size - 1 bytes and a
 * NUL. ANTON_OK; ANTON_ENOSOURCE no such lane (none yet, or gone);
 * ANTON_EBUSY its entry was being written (a lane made or dropped at this
 * moment: ask again); ANTON_EINVAL no runtime, lane_id 0, size < 1. */
int anton_lane_info(anton_runtime *rt, uint32_t lane_id, int32_t *slot, char *name, int size);

/* view events: what the page views of the source in slot show has
 * changed. Three sources, one set of hashes (none repeats another's event,
 * the window's aside):
 *   - the view hook (API 17): the setters a script or a call runs (a
 *     control's colour, variant, name, visibility, bounds, inputs, page,
 *     control set; a group's label, colour, variant, visibility, bounds;
 *     the active value by a script or anton_set_active_value) mark their
 *     page; right after the firmware pass they ran in (between two passes,
 *     1 kHz and more) the library compares the marked source's page views
 *     with what it last reported and pushes the events below. Latency: about
 *     one pass (typically 0.1-1 ms after the script's call; measured
 *     0.0-0.3 ms from a script's setColor to the caller's anton_read_view);
 *     a pad pressed by anton_set_value: about 1 ms from the call (its value
 *     function runs at the next pass);
 *   - the window's events (7E 60-7E 62) at once, for the source on screen's
 *     current page (at most every 50 ms);
 *   - the ten-a-second poll, for every source: the catch-all for a change
 *     without a hook (SysEx, the window's touch, a control-set switch, a
 *     page switch, a detail page shown), at most 100 ms after it.
 * What they report:
 *   - the current page of a source in the background: CHANGED for it when
 *     its structure, page, control set, detail page shown, or its
 *     controls' colours, variants or active values changed;
 *   - every other page (API 16), of every source, on screen too (the
 *     detail pages among them): CHANGED with that page when its controls'
 *     colours or variants changed (in the background their active values
 *     too), e.g. a script recolouring the pads of its Steps page while the
 *     Notes page is current. On screen the current page's CHANGED is the
 *     window's and the hook's (colours, variants, an active value);
 *   - CONTROLS_CHANGED: a hash of the preset's structure (every page's
 *     pages, controls - names, visibility, bounds, inputs, ranges, overlays
 *     - and groups - label, colour, variant, visibility, bounds) changed, or
 *     the source was loaded or restored (of the same preset too). A load or
 *     restore gives no CHANGED (nor PAGE_SWITCHED; on screen the window's
 *     may come): its CONTROLS_CHANGED, from the poll, says re-read
 *     everything (the hook stays silent for the source until then);
 *     later changes (a script's onReady recolouring after it) give CHANGED
 *     as usual.
 * Floods: at most one CHANGED per page, and one CONTROLS_CHANGED per
 * source, per view_coalesce_ms (anton_options, default 5 ms: at most 200 a
 * second per page, measured 190-198 for a script recolouring every
 * millisecond); a change inside the window is reported when it ends, so
 * the last state always is. However many changes a page had, one CHANGED.
 * A group change is CONTROLS_CHANGED (and, on the source on screen's
 * current page, the window's CHANGED, 7E 62). A page switch gives its
 * PAGE_SWITCHED before any CHANGED for the same page. A page's CHANGED may
 * come twice for one change on screen (the window's and the hook's or the
 * poll's); re-reading is harmless. Values are not part of them:
 * those are value events.
 *
 * ANTON_VIEW_PAGE_SWITCHED (semantics fixed in API 12): the current page
 * of the source in slot changed; page is the new current page's id (1-12),
 * arg 0. Exactly one for each change, whoever made it: a script's
 * pages.display(id[, set]), commands.run("switchPage", id),
 * commands.run("switchPageNext"/"switchPagePrev") (all of them act on the
 * script's own source, on screen or in the background), from any callback
 * (a value function, a switch, pot or touch callback, a timer, schedule);
 * on screen also the touch screen, the page menu and SysEx. None
 * when nothing changes: pages.display of the current page, a control-set
 * switch (pages.setActiveControlSet: ANTON_VIEW_CHANGED only), a host's
 * anton_page_view of another page (it never changes the current page), a
 * push by anton_switch_control; changes that undo each other between two
 * looks (pages.display(3) then (1) in one callback) give none, a page
 * passed through on the way may be skipped: the event says where the source
 * is now, not each step. None for a load either (anton_source_load, a
 * reload, anton_state_set): its page is the one anton_pages reports after
 * the load's CONTROLS_CHANGED. Moving a source on or off the screen
 * (anton_source_foreground) gives none by itself, and a switch made just
 * before or after the move is reported once. Latency: on screen the window's
 * event (7E 62, at most every 50 ms) or the poll, whichever comes first,
 * typically 20-50 ms; in the background the ten-a-second poll, at most 100
 * ms after the script's switch (plus the firmware pass it ran in). The
 * event comes before the ANTON_VIEW_CHANGED for the same page. When it
 * arrives, anton_page_view(slot, 0) (page 0: the current page) and
 * anton_pages' "current" already report the new page; poll anton_pages for
 * the current page at any time (and after an overflow of this ring).
 *
 * ANTON_VIEW_OVERLAY (API 15, S1b-1): the detail page shown over the
 * source's current page (pages.showDetail, the page view's "overlay")
 * changed: arg 1 with page the detail page shown now, arg 0 with page the
 * one closed. Exactly one for each change, from the same two sources as
 * PAGE_SWITCHED (the window's 7E 62 on screen, the ten-a-second poll), on
 * screen and in the background: a detail replaced by another gives a close
 * then an open; one shown and closed again between two looks gives none.
 * A page switch that closes a detail gives the close before the
 * PAGE_SWITCHED; an unload, a reload and a state restore that close one
 * give the close too (an unload as the source goes, a load with or after
 * its CONTROLS_CHANGED). When it arrives the page view's "overlay" already
 * says so. */
#define ANTON_VIEW_CHANGED 1          /* re-read the page view of page */
#define ANTON_VIEW_PAGE_SWITCHED 2    /* the current page is now page
                                      (below) */
#define ANTON_VIEW_CONTROLS_CHANGED 3 /* the preset's controls or groups
                                      changed (Lua renamed, recoloured,
                                      hid, moved, re-ranged; a load):
                                      regenerate what is made of them;
                                      page 0 */
#define ANTON_VIEW_ROW_CHANGED 4      /* 7E 60: arg the active row (1-6); the
                                      source on screen only */
#define ANTON_VIEW_SELECTION 5        /* 7E 61: arg the selected control (0:
                                      none); the source on screen only */
#define ANTON_VIEW_FRAME_READY 6      /* arg the control whose widget frame is
                                      ready (anton_widget_frame); page the
                                      control's page */
#define ANTON_VIEW_OVERLAY 7          /* API 15 (S1b-1): a detail page shown
                                      over the current page opened (arg 1)
                                      or closed (arg 0); page the detail
                                      page (below) */
typedef struct {
    int32_t slot;
    int32_t kind; /* ANTON_VIEW_* */
    int32_t page;
    int32_t arg;
} anton_view_event;
/* 256 entries; on overflow re-read the page views instead of trusting the
 * events */
int anton_read_view(anton_runtime *rt, anton_view_event *events, int max, int *overflow);

/* log lines: the firmware's and the host's (256 lines). The level is the
 * line's kind; its severity for a logger:
 *   ANTON_LOG_ERROR    error: a failure (a load, a Lua error, the firmware
 *                   saying failed/cannot/invalid/refused, a JACK client
 *                   shut down)
 *   ANTON_LOG_WARNING  warning: something missing or ignored
 *   ANTON_LOG_INFO     info: no longer used (the firmware's info lines are
 *                   sorted like its error-level lines since API 4)
 *   ANTON_LOG_HOST     info: no longer used (the host's lines are sorted too:
 *                   a failed child is an error, SysEx ignored a warning,
 *                   the rest debug)
 *   ANTON_LOG_DEBUG    debug: routine output: the firmware's (it writes nearly
 *                   everything at its "error" level, the one its logger
 *                   always shows: a Euclidean load gives about 500 lines,
 *                   its script probing for controls), its info lines (a
 *                   preset loaded, "lua: transport enabled"), the host's
 *                   (clients made, a child exiting with 0) and the missing
 *                   setup file of a fresh card (API 4)
 *   ANTON_LOG_LUA      debug: the scripts' print(), logger.write() and Lua's
 *                   own writes ("lua: ...")
 *   ANTON_LOG_TRACE    debug: the firmware's trace lines (only with
 *                   anton_options.log_trace) */
#define ANTON_LOG_ERROR 0
#define ANTON_LOG_WARNING 1
#define ANTON_LOG_INFO 2
#define ANTON_LOG_TRACE 3
#define ANTON_LOG_LUA 4
#define ANTON_LOG_HOST 5
#define ANTON_LOG_DEBUG 6
typedef struct {
    int32_t level;    /* ANTON_LOG_* */
    uint32_t time_ms; /* since the runtime started */
    char text[160];   /* cut to fit */
} anton_log_line;
int anton_read_log(anton_runtime *rt, anton_log_line *lines, int max, int *overflow);

/* MIDI in frames (API 21; docs/native-timing-plan.md T1, T2)
 *
 * A source with a timed output (its JACK client, or a host-I/O port) gets
 * two more kinds of MIDI placed at frames, as S2's pattern notes are:
 *   - midi.at(time): a held message keeps its time in us (schedule.now()'s
 *     ms, the fraction kept). Once the time is within the horizon, the
 *     firmware's output timer hands it to the source's output, stamped;
 *     the audio thread places it at the frame of time + the period (the
 *     constant latency every message the firmware sends has), whatever the
 *     firmware thread does meanwhile. One later than its cycle goes at
 *     frame 0 (counted: "aheadLate"). Held, it is the mk2's (a preset
 *     suspended or ended drops it, its note offs go at once); handed over,
 *     it is committed, and the note offs of a preset's end go after the
 *     last message it handed over.
 *   - a modulation's parameter target: its messages are made ahead to the
 *     horizon at the 1 kHz tick from the modulation's value at each grid
 *     time (at most one group per its output interval, `rate`: 200 a
 *     second by default), each group stamped with its time: a 14-bit pair,
 *     an NRPN or RPN as messages of one stamp, so at one frame. An event
 *     that changes the curve (:set, :trigger, :release, a note's trigger,
 *     the parameter's stored value moved, a synced one's transport
 *     starting, stopping or relocating, :stop, a suspension) revises the
 *     target from its time: what was made for later is void, and the
 *     audio thread drops it before placing it ("aheadDropped"; per target,
 *     a revision number checked lock-free), the new messages follow.
 * The horizon (anton_options.midi_horizon_us): by default the output's
 * period and 2 ms, per source (a message stamped T goes out in the cycle
 * after T + one period, so it has two periods and 2 ms of the firmware
 * thread's lateness to spare); -1 turns it off (the output timer sends
 * them when due, from the firmware thread: API 20's timing, ~1 ms of
 * jitter and more under load); 1000-100000 sets it. Separate from the lane
 * lookahead (lane_lookahead_us): the lanes' horizon serves the slowest
 * reader (up to 100 ms) and is 0 by default, while MIDI committed that far
 * ahead could not be cancelled. Without a timed output (the standalone on
 * ALSA, the unit's own ports) the output timer stays. */

/* --- state (the M3 electra-state JSON, README "Running as a zynthian
 * engine") --- */

/* the source's state written to the file at path: its preset, script, Lua
 * data, performance and values (made on the firmware thread, written on the
 * caller's: timeout_ms 0 is refused) */
int anton_state_get(anton_runtime *rt, int slot, const char *path, int timeout_ms);
/* a state file restored into slot: the state's foreground preset (else its
 * first, so a state saved from one slot comes back in another) written
 * (as tools/state_tool.py restore does, in-process on the caller's thread),
 * the slot's old preset
 * ended, the state's files into the card, the preset loaded as a pinned
 * context with the state's values recalled at its load and set once more
 * after its onReady. The other sources are left as they are (nothing
 * unpinned, nothing reloaded); the slot keeps its JACK client (a slot that
 * had no source becomes one without a client). Waits until it has run its
 * onReady (allow 30 s). */
int anton_state_set(anton_runtime *rt, int slot, const char *path, int timeout_ms);

/* --- statistics --- */

/* JSON (anton_free): {"api","version","firmware":{"running","passes",
 * "longestPassUs","load","shownSlot","longestStallMs","lastLoadBlockMs",
 * "longestLoadBlockMs","loadsMeasured"},"rings":{"values":{"queued",
 * "overflows"},"view":{... and (API 17) "hookLooks" (the view hook's
 * looks at a marked source), "hookEvents" (the events they pushed),
 * "coalesceMs"},"log":{...},"lanes":{"count","overflows","samples":{"pushed",
 * "queued","lost","capacity"} (API 13: the timestamped samples' ring)}},
 * "midiIn":{"tagged","dropped","sysex","sysexDropped","sysexIgnored"},
 * "jack":{"running","clients","xruns",
 * "following","client","bpm","rolling","quarter","pulses","starts","stops",
 * "continues","relocations","joins","interpolatedCycles","stalls",
 * "placed","placedLate","placeDropped"},
 * "midiAt":{"held","ahead","aheadLate","byTimer","horizonOption"},"rtGuard",
 * "widgets":{"watched","frames","bitmaps","largestOps","impure":{"mode",
 * "total","byApi":{API:N},"byControl":[{"slot","control","api","count",
 * "where"}]}} ("Paint purity" below),
 * "sources":[{"slot","jackname","jackOut","loaded","foreground",
 * "ports":{"given","merge","dropped","outputs":{ID:{"to","label",
 * "jackPort"}},"inputs":{ID:{"label"}}},
 * "jack":{"running","shutDown","client","xruns","cycles","eventsIn",
 * "eventsOut","droppedIn","droppedOut","aheadPlaced","aheadLate",
 * "aheadDropped"}}]}. "ports" (API 10): the port
 * map in force ("given": the host's, else the default), "to" "chain",
 * "port" or null, "dropped" the messages a null route dropped,
 * "jackPort" the output's JACK port (null without a client). API 18:
 * "hostio":{"ports","cycles","resets","joined","waits","usPerFrame",
 * "meanFrames"} the host-I/O ports and their shared cycle (anton_hostio.h:
 * the cycles begun, the delay-locked loop's restarts, the calls that joined
 * a cycle another port began), and a source's "hostio":{"cycles",
 * "eventsIn","eventsOut","droppedIn","droppedOut","positions",
 * "positionsKept"} its port's (API 21: and "aheadPlaced", "aheadLate",
 * "aheadDropped", as "jack"'s; API 24: "mpe" {"in": {"expressions",
 * "zoneChanges","zones"}, "out": {"active","notes","steals","setups",
 * "expressions","unmatched","ends","freed","dropped"}}, in "jack" too
 * (API 26: "out" "waited", expressions that came before their note's on
 * and went after it; the source's "expressionOrphaned", those of a note
 * whose on was dropped at placing; API 27: "dedupe" {"ons","offs",
 * "expressions","evicted"}: the copies dropped by the outputs that keep
 * one note on per id (the note ring's, midi_out encoded "ids", an MPE
 * encoder's), ids let go while their note sounded; "follow" {"parents"
 * taken in, "evicted" while in use, "children" followed, "full" (17 or more
 * a parent), "starts" (starting values sent), "passed" (parent expressions
 * passed on, a child and output each), "overflow" (beyond 256 a cycle),
 * "sounding", "soundingChildren" (now); API 28: "afterEnd" note ons of
 * children not placed at or after their parent's end, "afterEndOffs"
 * their note offs, "wide" channel-wide values taken in (a zone master's
 * bend, pressure, CC 74; a plain channel's), "wideEvicted" zones or
 * channels let go (16 kept); "mpe" "in" "marked" channels whose MPE role a
 * ring record's mark set),
 * and "ports" "outputs"[ID]."mpe", "inputs"[ID]."mpe": the settings); "jack"'s transport fields are the host's
 * transport's from either backend ("client" "hostio:SLOT" when a host-I/O
 * port runs the follower). "jack" is the runtime's: its
 * clients and the transport follower ("client" the one that runs it;
 * API 18: "placed" the pattern notes placed by their beat on the
 * transport, "placedLate" those that came after their cycle (at frame 0),
 * "placeDropped" the note ons made for a position the transport left);
 * each source's "jack" its own client's (absent without one).
 * The firmware thread's stalls (API 6): a stall is the time between two
 * chances for its MIDI interrupt (which takes the clock and every source's
 * input in) to run; "longestStallMs" the longest since anton_create's boot;
 * "lastLoadBlockMs" the longest while the last load, unload or state
 * restore was under way (its parsing and main chunk hold up every other
 * source's clock that long: 2-10 ms for the presets in data/ on a desktop
 * x86), "longestLoadBlockMs" the longest of all "loadsMeasured" of them.
 * "midiIn": "tagged" channel messages taken from the sources' inputs,
 * "dropped" for a full queue, "sysex" SysEx messages taken, "sysexDropped"
 * those that did not fit (over 256 KiB, a full ring, unterminated),
 * "sysexIgnored" the firmware's own on Port 1/2 (above).
 * "modulation" (API 9; docs/modulation.md): the modulation engine's
 * {"rate" (samples a second, 1000),"active" (modulations running, every
 * source's),"samples" (computed since the boot),"missed" (grid ticks the
 * firmware thread could not take),"sent" (parameter messages sent),
 * "coalesced" (changed samples held back by a parameter's output rate),
 * "dropped" (a full DIN line),"callbacks","errors" (of the Lua callback
 * targets); API 21: "aheadSent" (parameter messages, a group each, made
 * ahead for a timed output), "aheadRevisions" (their targets' revisions);
 * API 26: "exprAhead" (expression values made ahead and sent to a note),
 * "exprRevisions" (the expression targets' revisions), "voices" the
 * per-note modulations' {"started","released","stolen" (the pool full),
 * "freed" (after their release),"values" (sent to their notes),
 * "unmatched" (no note with the id sounding or ended lately),"revisions"}}.
 * API 21: "midiAt" midi.at's messages: "held" now, "ahead" handed to a
 * timed output before their time, "aheadLate" of them after it (the
 * firmware thread late by more than the horizon), "byTimer" sent by the
 * output timer when due (no timed output, or midi_horizon_us -1);
 * "horizonOption" anton_options.midi_horizon_us. A source's "jack" (and
 * "hostio") "aheadPlaced": the messages made ahead its audio thread placed,
 * "aheadLate" those that came after their cycle (at frame 0),
 * "aheadDropped" those a revision of their target voided before they were
 * placed. "rtGuard": whether the real-time guard is built in. */
int anton_stats(anton_runtime *rt, char **json);

/* --- Lua widgets (L3; docs/display-list.md) ---
 *
 * A widget is a Custom control whose script gave it a paint callback (the
 * page view's "hasPaint"). The library never rasterises one for the caller:
 * the paint callback runs on the firmware thread, in its source's context,
 * against a recorder, and every graphics.* call it makes becomes an op of a
 * display list in the control's logical coordinates (its Electra One bounds:
 * the list's header has the width and height). getTextWidth/getTextHeight
 * answer from the Electra One's own fonts, and each print op carries the
 * firmware's glyph positions, so a replayer lays text out as the unit does.
 * A frame of more drawing calls than anton_options.widget_op_cap (per-pixel
 * drawing) is rasterised at 1x by the firmware's own renderer and handed
 * over as one bitmap op instead. Replayers: the AntonWidget QML module
 * (a QQuickPaintedItem, built with -DWIDGET=ON) and the Python replayer
 * (zynlibs/anton/anton_widget.py).
 *
 * Each recording is published into the widget's double buffer with the
 * next generation number (1, 2, ...) and a ANTON_VIEW_FRAME_READY view event
 * (slot, the control's page, arg the control) follows.
 *
 * When frames are made:
 *   - anton_request_paint: now, once;
 *   - a watched widget (anton_widget_watch, the "visible set": the widgets the
 *     caller shows): once when it is watched, then whenever it is dirty,
 *     at most anton_options.widget_rate times a second. Dirty: one of its own
 *     values changed (a value event of the control: MIDI, Lua, the calls)
 *     or its script called control:repaint() (Euclidean repaints its grid
 *     that way when another control changes it). Widgets that are not
 *     watched are never recorded on their own.
 * A source's widgets go with the source (anton_source_unload); a reload of the
 * slot (a load, a state restore) keeps them watched and dirty.
 *
 * Paint purity (API 5)
 *   Recording assumes a paint callback only draws: only watched widgets
 *   are re-recorded, on their own value changes and control:repaint(), and
 *   a list replayed at another size runs no Lua. A paint that also changes
 *   things (sets a value, sends MIDI, starts a timer, ...) behaves
 *   differently here than on the unit, where every visible control paints
 *   whenever the screen needs it. So while a paint callback runs (in the
 *   recorder and on the firmware's screen alike: the check sits in the
 *   firmware's runPaintCallback) every Lua binding with a side effect is
 *   noticed:
 *     values and the model: value:setValue, setDefault, setMin, setMax,
 *       setRange, setSensitivity, setOverlayId, overrideValue,
 *       cancelOverride, updateValue; parameterMap.set, apply, modulate,
 *       send, updateValue, resetAll, resetDevice, map, keep, recall,
 *       forget; control:setVisible, setName, setColor, setVariant, setPot,
 *       setBounds, setSlot, setActiveValueId, setOverride, cancelOverride,
 *       set*Callback; message:set*; devices.create, device:set*;
 *       overlays.create, overlay:addItem; page:setName, setHidden,
 *       lockActiveControlSet; info.setText;
 *     MIDI: midi.send* (SysEx too), midi.flush, midi.at; patch.requestAll;
 *     persistence: persist, persistJson, snapshots.save, load, remove,
 *       move;
 *     time and transport: timer.enable, disable, setPeriod, setBpm;
 *       transport.enable, disable, setTempo, enableClock, disableClock,
 *       startClock, stopClock, continueClock, setClockSource,
 *       clearClockSource, setClockOutputs; schedule.after, every, cancel,
 *       whenNotes; helpers.delay;
 *     the screen and the rest: pages.display, setActiveControlSet,
 *       showDetail, closeDetail,
 *       setControlSetIndicatorVisible; surface.setRow, select; window.*
 *       (addAndMakeVisible, clear, stop, resume, repaint); pipe.acquire,
 *       send, release, subscribe, unsubscribe; events.subscribe, setPort;
 *       commands.run;
 *     control:repaint() of another control (its own is harmless: one
 *       repaint request, one re-recording);
 *     groups (API 6): group:setLabel, setColor, setVisible, setBounds,
 *       setSlot, setHorizontalSpan, setVerticalSpan, setVariant;
 *     the modulation engine (API 9): modulation.lfo, envelope, steps,
 *       stopAll; modulation:set, stop, trigger, release.
 *   Not checked: fields a script keeps on its own objects, print and
 *   logger.write. A call a checked call causes
 *   (an onChange function a setValue runs) still counts as the paint's.
 *   anton_options.paint_purity:
 *     ANTON_PAINT_PURITY_WARN (default): the call goes ahead; a ANTON_LOG_WARNING
 *       line "paint purity: slot S control C paint calls API at LUA:LINE
 *       (let through)" the first time for a control and API, then at most
 *       every 10 s "...: N more in 10 s"; counted in anton_stats "widgets"
 *       "impure": "total", "byApi" (calls per API) and "byControl" (one
 *       entry per slot, control and API: its "count" and "where", the Lua
 *       line of its first call);
 *     ANTON_PAINT_PURITY_REFUSE: the same, "(refused)", and the call is
 *       skipped: the binding does nothing and returns nil. It does not
 *       raise a Lua error: that would end the paint where it stands and
 *       record half a widget; skipped, the paint draws to its end;
 *     ANTON_PAINT_PURITY_OFF: nothing counted or logged.
 *   The check costs one flag test per call outside a paint. */

/* The widget's paint callback recorded now (whether watched or not); a
 * FRAME_READY follows. timeout_ms 0: queued; else waits until the frame is
 * published. ANTON_EREFUSED: no such control, or it has no paint callback. */
int anton_request_paint(anton_runtime *rt, int slot, int control, int timeout_ms);
/* Adds the widget to the visible set (on 1; recorded at once, then when
 * dirty) or takes it out (on 0). control 0 with on 0: every widget of the
 * slot out. ANTON_EREFUSED as anton_request_paint (then it is not watched). */
int anton_widget_watch(anton_runtime *rt, int slot, int control, int on, int timeout_ms);
/* The widget's latest frame: *ops its display list, *len bytes, its
 * *generation. Nothing is copied: the list stays valid (unchanged) until
 * the next anton_widget_frame call for the same widget, or the source's
 * unload, or anton_destroy; read a widget from one thread at a time. No frame
 * yet: ANTON_OK with *ops NULL, *len 0, *generation 0. Does not wait. */
int anton_widget_frame(anton_runtime *rt, int slot, int control, const void **ops, int *len,
                    uint32_t *generation);

/* touch events, as the mk2's Lua API names them (DOWN, MOVE, UP, CLICK,
 * DOUBLECLICK; LONG is an Anton extension) */
#define ANTON_TOUCH_DOWN 1
#define ANTON_TOUCH_MOVE 2
#define ANTON_TOUCH_UP 3
#define ANTON_TOUCH_LONG_HOLD 4
#define ANTON_TOUCH_LONG 4 /* API 15 (S1b-1): the name of a long press, Lua's LONG */
#define ANTON_TOUCH_CLICK 5
#define ANTON_TOUCH_DOUBLECLICK 6
/* A touch on the widget to its touch callback (setTouchCallback), in its
 * slot's context, as the unit delivers one: x, y in the control's logical
 * coordinates (rounded; Lua gets integers, negative ones are held at 0), id
 * the touch point (0-9); the callback's touchDownX/Y are where that touch's
 * DOWN was. The library makes no gestures: send DOWN, MOVE..., UP, and
 * after the UP of a tap CLICK (DOUBLECLICK for the second tap of a double
 * one), as the unit's touch layer does (the AntonWidget item emits them
 * so). ANTON_EREFUSED: no such control, or no touch callback.
 * A long press (API 15, S1b-1): the host decides the hold time (Anton's
 * window and the AntonWidget item: 500 ms without moving more than a tap
 * may) and sends ANTON_TOUCH_LONG once, while the finger is still down:
 *   DOWN, MOVE..., LONG, MOVE..., UP
 * with no CLICK or DOUBLECLICK after the UP of a touch that had a LONG
 * (a script that acts on LONG and on CLICK never sees both for one touch).
 * On the unit's screen (Anton's window) the firmware's touch layer makes
 * the same sequence; when the LONG's callback opens a detail page, the
 * rest of that touch (its MOVEs and the UP) goes to no control, as with
 * any window that opens under a finger. */
int anton_touch_control(anton_runtime *rt, int slot, int control, int event, float x, float y,
                     int id, int timeout_ms);

/* knob events, as the mk2's Lua API names them (the event table's type);
 * ANTON_POT_TURN and ANTON_POT_TURN_FINE are the API's: a turn in knob steps
 * (see "Knob steps" above anton_turn_pot) */
#define ANTON_POT_TOUCH_DOWN 1
#define ANTON_POT_CHANGE 2
#define ANTON_POT_TOUCH_UP 3
/* API 4: a turn given in knob steps, scaled as the unit scales a turn of its
 * knob (see "Knob steps" above anton_turn_pot); the callback hears
 * ANTON_POT_CHANGE with the result */
#define ANTON_POT_TURN 4      /* delta knob steps of 1/64 turn */
#define ANTON_POT_TURN_FINE 5 /* delta knob steps of 1/512 turn */
/* A knob on the widget to its knob callbacks, in its slot's context: pot
 * 1-12, one of the control's inputs (the page view's "inputs"[].potId:
 * the callback's event.id is pot - 1 and event.valueId that input's value);
 * a turn (ANTON_POT_CHANGE) of delta to setPotCallback as event.delta, a turn
 * of delta knob steps (ANTON_POT_TURN, ANTON_POT_TURN_FINE) scaled as the unit
 * does first, a touch to setPotTouchCallback when the script has one, else
 * to setPotCallback with delta 0 (CustomControl's rule). ANTON_EREFUSED: no
 * such control, the pot is not one of its inputs, or no callback takes the
 * event. A caller that queues (timeout_ms 0) learns nothing of that: the
 * page view's "hasPotCallback" and "hasTouchCallback" say beforehand
 * whether the script set knob or touch callbacks (API 4). */
int anton_pot_control(anton_runtime *rt, int slot, int control, int pot, int event, int delta,
                   int timeout_ms);
/* API 12: a push (down 1) or release (0) of the control's knob pot to the
 * callback its script gave control:setSwitchCallback, as anton_switch_pot
 * hands it over ({type = 1 pressed or 3 released, id = pot - 1, valueId =
 * that input's value, delta = 0}), but to the control named, on any page of
 * the source (anton_switch_pot reaches the control on that knob of the
 * current page only), on screen or not, in its slot's context; the current
 * page does not change. pot 1-12 is one of the control's inputs (the page
 * view's "inputs"[].potId; a Mini preset's context button's is its 9-12).
 * Nothing else happens: no value changes. ANTON_EINVAL: the pot is not one
 * of the control's inputs (or out of 1-12, the control out of 1-16383);
 * ANTON_EREFUSED: no such control, or it has no switch callback (as
 * anton_pot_control; the page view's "hasSwitchCallback" says beforehand).
 * A caller that queues (timeout_ms 0) learns neither. */
int anton_switch_control(anton_runtime *rt, int slot, int control, int pot, int down,
                      int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* ANTON_H */
