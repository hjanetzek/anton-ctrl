# tests/fixtures/mpe

MPE test streams for the decoder of docs/mpe-plan.md phase B (B2: zynmpe's `mpe_decode` in the
input stage, host/bsp/hostmpe.h), each with what a decoder should make of it. Made by `tools/make_mpe_fixtures.py`
(edit that, not these; `--check` says whether they are up to date, ctest `mpe_fixtures_test`).
Read by `tests/mpe_test.py` (through a host-I/O port: what Lua gets from the decoder, and the
round trip out encoded MPE) and `tests/mpe_jack_test.py` (the same through a JACK client, in the
VM).

| Fixture | What |
| --- | --- |
| `lower_zone.json` | MCM: a lower zone of 15 members; two notes, each its pressure, timbre, pitch glide; the master's bend for the zone |
| `upper_zone.json` | MCM: an upper zone of 7 members (9-15, master 16) |
| `two_zones.json` | a lower and an upper zone; then the upper grows and the lower shrinks |
| `mcm_changes.json` | MCM made, ended (MCM 0: plain MIDI) and made again; RPN 0 on a member (24 st) |
| `glides.json` | three notes gliding at once, pressure swelling |
| `same_pitch.json` | the same key on two member channels at once, each its own expression |
| `overflow.json` | twenty notes in a zone of fifteen: five channels shared by two notes |

Each file: `events` (`[time_ms, "hex bytes"]`, one port, time order), `zones` (as the stream
leaves them), `notes` (in order of their note ons: key, channel, zone, on, off, velocity and
`expression` `[time_ms, kind, value]`: pitch in semitones, pressure and timbre 0..1) and
`master` (a zone's master-channel expression, for all its notes). The model and its reading of
the MPE spec are in the script's docstring.
