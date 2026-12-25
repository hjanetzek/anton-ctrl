# third_party/zynmpe

zynthian's shared MPE library, `zynlibs/zynmpe` in zynthian-ui (extracted from zynmod by
electra-engine: `mpe_zones`, `mpe_decode`, `mpe_alloc`, `mpe_encode`, `mpe_ump`; C, fixed-size state,
real-time safe, GPL-3.0-or-later; its API: zynthian-ui `docs/zynmpe.md`). Anton's MPE decoding
(docs/mpe-plan.md B2) and encoding (B3) are built on it (host/bsp/hostmpe.h), not written here.

Vendored from zynthian-ui commit **1b31ade16** (branch `n3`, **not on zynthian's dev yet**,
2026-12-25: re-check the pin when it lands), the `.c` and `.h` files only (not its
`CMakeLists.txt` and `build.sh`). Since the previous pin 67c70ced9 (`zynmpe: zone-wide member RPN
0, per-channel all notes off, the upper zone's encoding, a zones-changed signal`, c0c552b07; first
vendored at 8e79c5ba3, `zynmpe: a shared MPE library`) only `mpe_ump.c` and `mpe_ump.h` are new
(43b237f9d, `zynmpe: mpe_ump, NOTE_EXPR <-> the note rings' UMP expression records (N3)`); the
other eight files are unchanged. CMakeLists.txt here builds `mpe_zones`, `mpe_decode`,
`mpe_alloc` and `mpe_encode` into the board layer; `mpe_ump` (it includes `zynring.h`:
third_party/zynring on the include path) is built into `note_expr_test`, the fake zynthian side
of N3 (docs/note-ids-plan.md "As built (N3)"); Anton's own encoding uses zynring.h's helpers,
which `mpe_ump` wraps.

```sh
for f in mpe_alloc mpe_decode mpe_encode mpe_zones mpe_ump; do
  for x in c h; do
    git -C ~/bastel/github/zynthian-ui show 1b31ade16:zynlibs/zynmpe/$f.$x > third_party/zynmpe/$f.$x
  done
done
```

Byte-identical copies, never edited here: `tests/vendored_test.py` (ctest `vendored_test`)
compares every file here but this README with zynthian-ui's at the commit named above (`git
show`, when the checkout has it), and says so when zynthian-ui's working tree has moved on (a
newer zynmpe to vendor: copy it, change the commit here); without a zynthian-ui checkout it is
skipped (`$ZYNTHIAN_UI`, else `zynthian-ui` beside this repository). A change zynmpe needs is
made there, not here: since 67c70ced9 Anton's glue (host/bsp/hostmpe.h) takes zynmpe's
behaviour as it is for a member's RPN 0 (zone-wide), CC 120 / 123 (the channel's notes, a zone
master's the zone's), the upper zone's encoding (`mpe_encode_set_zone`) and the zones' changes
(`MPE_EV_ZONES`). The MPE test streams for the decoder are in `tests/fixtures/mpe/`
(`tools/make_mpe_fixtures.py`).
