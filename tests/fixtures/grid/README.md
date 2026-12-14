# Test presets for zynthian's Grid layout

zynthian's Grid layout draws an Anton source's pages natively from `anton_page_view` (cells,
spans, groups, colours, knobs, widgets; since API 11 `grid` and `buttons`). Its tests replay
recorded page views (zynthian-ui `tests/unit/data/anton/*-pages*.json`). The presets here are
ours (GPL-3.0-only, as the rest of Anton) and collect the corners of a native page in two
presets, with their page views recorded beside them for zynthian's tests to copy.

| file | what |
|---|---|
| `Grid_Test.eproj` | the mk2 preset (6 x 6), made by `tools/make_grid_presets.py` |
| `Grid_Test_Mini.eproj` | the Mini preset (4 x 2 and the context buttons), made by the same |
| `grid-test-pages-native.json` | Grid Test's page views, by `tools/record_page_views.py` |
| `grid-test-mini-pages-native.json` | Grid Test Mini's page views, by the same |

Don't edit the `.eproj` files by hand: edit `tools/make_grid_presets.py`, run it, and
re-record.

## The recordings

The format of zynthian's `euclidean-pages-native.json`: a JSON list with one page view (the
`01 52` document `anton_page_view` gives) for each page in page order. That's every page
`anton_pages` lists, hidden ones included. Each view's `pages` is `anton_pages`' list (the
recorder checks that, and that its `grid.device` is `anton_pages`' `device`). The file is
written as `json.dumps(views)` writes it: one line, no newline at the end. zynthian reads it
with `json.loads(path.read_text())` (`tests/unit/test_anton_native.py`'s `FakeEngine`).

The views are read right after the load, in one runtime without JACK, with nothing turned or
touched. The recorder reads every page again until two rounds 0.3 s apart are the same, and
fails if they keep changing. Nothing in either preset moves by itself: Grid Test's LFO feeds
a lane only, and lanes aren't part of a page view.

## Grid Test (mk2)

Rows and columns count from 1, as in the page views.

- **Page 1 "Main": the first page doesn't start at row 1.** Rows 1 and 2 (control set 1)
  hold only a hidden control (`Hidden`, `visible: false`), so the page's first shown
  controller (zynthian's screen 0: `Wide`, `Wave`, `Tune`, `Scope`) is on row 3, and the
  view's `controlSetId` 1 has no knobs. Its other parts:
  - row 3: `Wide` over 2 columns, `Wave` (a list, from an overlay), `Tune` (a Lua formatter:
    "+7 st"), `Scope` (a Lua widget: a Custom control with a paint callback, 2 rows tall,
    rows 3-4);
  - row 4: `Trigger` (a momentary pad), `Hold` (a toggle pad, on), `Sweep` over 3 columns;
  - rows 5-6: `Rate` and `Depth` (formatters: "2.0 Hz", "-50%"), `Shape` (a list). These
    three drive an LFO of the native `modulation` module on the lane "Grid LFO", declared
    -1..1 (bipolar);
  - groups: `Voice` over part of row 3 (columns 2-5), `Widget`, `Sweep` over part of row 4,
    `Lane` a frame over rows 5 and 6.
- **Page 2 "Ends": empty rows at the end.** Rows 1-4 hold controls, rows 5 and 6 are empty.
  Row 2 has a 2-wide control, row 4 a gap in the middle (columns 2-5 empty). Groups: `Part`
  over columns 3-4 of row 1, `Two rows` a frame over rows 2 and 3.
- **Page 3 "Setup": empty rows in the middle, as Acid Machine's setup page.** Rows 1, 2, 4
  and 6 hold controls; rows 3 and 5 are empty. A group label (`Gap`) sits over the empty
  row 3, as Acid Machine's `MUTATE` does. Row 6 has four momentary pads.
- **Page 4 "Empty": an empty page.** No controls and no groups.
- **Page 5 "Tail": empty rows at the start.** Only row 6 holds controls.

What zynthian's Grid model makes of it (checked with zynthian-ui's model, not in this
repository's tests). Selecting an empty row (page 1's rows 1-2, Setup's rows 3 and 5, Tail's
rows 1-5) without the empty-row fix shows screen 0 and jumps to page 1, row 3. With the fix
it stays where it is. Selecting the empty page shows screen 0 (page 1) either way.

## Grid Test Mini (Mini, 4 x 2)

Rows 1-2 are the grid. Row 3 is the context buttons, as the page view reports them.

- **Page 1 "Main":** `Wide` over 2 columns, `Wave` (a list), `Scope` (a Lua widget over both
  rows, with a switch callback), `Tune` and `Depth` (formatters: "-5 st", "+25%"), a hidden
  control. Four context buttons: `Run` (a toggle pad), `Tap` (a momentary pad), `Mode` (a
  Custom control with a switch callback), `Next` (a momentary pad). Groups: `Osc` over the
  upper row's first two columns, `Keys` over the buttons.
- **Page 2 "Upper": an empty lower row** (and no buttons), a group over part of the upper
  row.
- **Page 3 "Lower": an empty upper row.** A list, a 2-wide control, one context button.
- **Page 4 "Empty": an empty page.**

## Re-recording

After a change to the firmware, the converter or `tools/make_grid_presets.py`:

```sh
tools/make_grid_presets.py                    # the .eproj files
tools/record_page_views.py tests/fixtures/grid/Grid_Test.eproj \
    tests/fixtures/grid/Grid_Test_Mini.eproj -d tests/fixtures/grid --strict
tests/grid_fixtures_test.py                   # the recordings, the corners, the lane
git diff tests/fixtures/grid                  # review what changed in the page views
```

`tests/grid_fixtures_test.py` (in CI on Arch and Alpine) loads both presets, compares their
page views with the recordings byte for byte, and fails on any difference. It also checks
that the recordings still hold the corners listed above.

More of the recorder:

```sh
tools/record_page_views.py PRESET -o OUT.json                 # one preset (.eproj or .epr)
tools/record_page_views.py PRESET --layout mini -o OUT.json   # a project's Mini layout
tools/record_page_views.py PRESET... -d DIR                   # DIR/<name>-pages-native.json each
tools/record_page_views.py PRESET -o OUT.json --check         # compare instead of writing
```

A third-party preset (data/) can be recorded for local testing, but never commit its
recording.

## Licence

The presets, their Lua and the recordings: Copyright (C) 2026 the Anton authors, free
software under the GNU General Public License, version 3 (GPL-3.0-only).
