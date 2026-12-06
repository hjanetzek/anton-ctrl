# Walker fixtures

`tools/anton_walk.py` over the four compat presets (firmware-mk1/tools/compat/presets),
2026-12-06, firmware v5.0.6 + `anton-host`, in the host build's open faces (`-DOPEN_FONTS`,
docs/rename-plan.md §9; first made 2026-11-21):

- `*-contact.png`: every screenshot of a preset at quarter size, three to a row, in the order
  of `index.md` (each page with control sets 1, 2, 3; then the detail view of the first three
  controls of page 1; then the page selection window).
- `reference/`: a curated set at full size.
- `index.md`: the walker's index; its links point at a fresh walk in `tests/build/walk/`
  (`tools/anton_walk.py tests/build/walk`), which is not kept.

The regression scripts compare against `tests/fixtures/screens/` (`expect screenshot`).
