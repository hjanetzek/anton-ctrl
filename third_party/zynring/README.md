# third_party/zynring

`zynring.h`: zynthian's lock-free single-producer, multi-reader record ring (version 2: 32-byte
`zynring_midi` records with a note's id and parent), a byte-identical copy of zynthian-ui's
`zynlibs/zynring.h` (its master is zyncoder's). Anton writes a source's note ring with it
(`anton_source_note_rings`, include/anton.h; docs/note-ids-plan.md N1) and reads its chain's
(N2). Change it there, not here: a layout change bumps `ZYNRING_VERSION` on both sides.

Vendored at zyncoder **f8159a4** (`zynring.h: the UMP layouts' spec citations`), identical to
zynthian-ui commit **1b31ade16** on branch `n3` (`zynlibs/zynring.h: zyncoder's spec citations`):
N3's per-note expression records (`ZYNRING_MIDI_UMP`, `zynring_ump_expr_encode/_decode`,
`ZYNRING_UMP_BEND_SEMITONES`; `ZYNRING_MIDI_PARAM`, which Anton does not write). **Both are branch
commits, not on zynthian's dev yet** (2026-12-25): re-check the pins when they land (the merged
commits' hashes differ if rebased; the file must not).

```sh
git -C ~/bastel/github/zyncoder show f8159a4:zynring.h > third_party/zynring/zynring.h
```

`tests/vendored_test.py` (ctest `vendored_test`) compares it with zynthian-ui's at the commit
above (`git show`, when the checkout has it; else the working tree) and says so when the working
tree differs (dev without N3 does).

The record flag `REPLAY` (0x20; `ANTON_ZYNRING_MIDI_REPLAY` in include/anton.h): a derived note
takes its parent's modulation from the parent's start (an echo), not during its life (an arpeggio's
step). In zynring.h since zyncoder 0b23a35 / zynthian-ui dd089e48e.

GPL-2.0-or-later (its header), compatible with Anton's GPL-3.0.
