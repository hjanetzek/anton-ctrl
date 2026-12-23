# third_party/zynring

`zynring.h`: zynthian's lock-free single-producer, multi-reader record ring (version 2: 32-byte
`zynring_midi` records with a note's id and parent), a byte-identical copy of zynthian-ui's
`zynlibs/zynring.h` (its master is zyncoder's). Anton writes a source's note ring with it
(`anton_source_note_rings`, include/anton.h; docs/note-ids-plan.md N1). `tests/vendored_test.py`
compares the two when a zynthian-ui checkout is there. Change it there, not here: a layout change
bumps `ZYNRING_VERSION` on both sides.

The record flag `REPLAY` (0x20; `ANTON_ZYNRING_MIDI_REPLAY` in include/anton.h): a derived note
takes its parent's modulation from the parent's start (an echo), not during its life (an arpeggio's
step). In zynring.h since zyncoder 0b23a35 / zynthian-ui dd089e48e.

GPL-2.0-or-later (its header), compatible with Anton's GPL-3.0.
