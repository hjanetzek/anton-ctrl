# The shipped presets' page views

The page views of the presets shipped with Anton (`presets/`, made by
`tools/make_presets.py`; presets/README.md), each layout of each: `NAME-mk2-pages-native.json`
(the mk2 layout, 6 x 6) and `NAME-mini-pages-native.json` (the Electra One Mini's, 4 x 2 and
the context buttons). The format is zynthian's (`tests/fixtures/grid/README.md` "The
recordings": a JSON list of every page's `anton_page_view`, one line), so zynthian's Grid
tests can take them as they are.

`tests/grid_fixtures_test.py` loads each preset with each layout and compares its page views
with these, byte for byte: the Mini layouts stay as reviewed, and the mk2 layouts as they were
before the Mini layouts came (the mk2 recordings were made before, and the shared Lua changed
nothing in them).

Recorded right after the load, nothing turned or touched (`tools/record_page_views.py`: one
runtime, no JACK, read until two rounds 0.3 s apart are the same). Re-record after a change
to the presets (and review the difference):

```
for p in Sequencer/Step_Seq Sequencer/Euclid_Drums Automation/Basic_LFO Automation/Dual_LFO \
    Automation/Envelope Automation/Steps Automation/Random; do
  n=$(basename $p | tr 'A-Z_' 'a-z-')
  for l in mk2 mini; do
    tools/record_page_views.py presets/$p.eproj --layout $l --strict \
      -o tests/fixtures/presets-pages/$n-$l-pages-native.json
  done
done
```

GPL-3.0-only, as the rest of Anton.
