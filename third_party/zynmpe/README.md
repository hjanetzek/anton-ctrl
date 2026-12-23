# third_party/zynmpe

The slot for zynthian's shared MPE library, `zynlibs/zynmpe` in zynthian-ui (extracted from
zynmod by electra-engine: `mpe_zones`, `mpe_decode`, `mpe_alloc`, `mpe_encode`; C, fixed-size
state, real-time safe, GPL-3.0-or-later). Empty until zynmpe has a first API: Anton's MPE
decoding (docs/mpe-plan.md B2) and encoding (B3) are built on it, not written here.

Filled from a zynthian-ui checkout when `zynlibs/zynmpe` exists there:

```sh
cp ~/bastel/github/zynthian-ui/zynlibs/zynmpe/*.[ch] third_party/zynmpe/
```

Byte-identical copies: `tests/vendored_test.py` (ctest `vendored_test`) compares every file here
but this README with zynthian-ui's, as it does `third_party/zynring/zynring.h`; it is skipped
without a zynthian-ui checkout (`$ZYNTHIAN_UI`, else `zynthian-ui` beside this repository).
Change them there, not here. The MPE test streams for the decoder are in `tests/fixtures/mpe/`
(`tools/make_mpe_fixtures.py`).
