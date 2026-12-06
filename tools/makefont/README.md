# The faces

`makefont.py` builds every face the firmware can draw and the tables that
address them. Both come out of one run, because they are the one pair that has
to agree exactly: an offset out by a glyph draws text made of the wrong
letters, and nothing in the firmware could notice.

```bash
python3 tools/makefont/makefont.py
python3 tools/makefont/makefont.py --preview /tmp/specimen.png
```

Writes `src/Graphics/Fonts/Fonts.h` and `Fonts.inc`. There is no asset file and
nothing to upload: flashing the firmware is the whole of it. They are cut from
macOS's Helvetica, Arial Bold and Menlo and the mk2's Open Sans, so they are
made on a Mac with a firmware-mk2 checkout beside this one; on Linux, `--open`
(below) makes the host build's variant.

`--preview` writes a specimen page and the atlas it is cut from, composited
and blitted on the host the same way the unit will do it, out of the same
packed coverage that is about to ship. It is the cheapest way to find a face
that is packed wrong, and it has found one.

## The open variant

```bash
python3 tools/makefont/makefont.py --open
```

Writes `FontsOpen.h` and `FontsOpen.inc` beside them: the same eighteen faces cut
from open typefaces, for the Linux host build (Anton), which draws them unless
it is configured with `-DOPEN_FONTS=OFF`. The device build never sees them:
`Fonts/Faces.h` and `FontData.cpp` pick `FontsOpen.*` only under
`ANTON_OPEN_FONTS`, and `Fonts.h`/`Fonts.inc` are not touched by `--open`.

| unit | open | found by |
|---|---|---|
| Helvetica | Liberation Sans Regular | `fc-match`, or `--liberation-regular FILE` |
| Arial Bold | Liberation Sans Bold | `fc-match`, or `--liberation-bold FILE` |
| Menlo, Menlo Bold | DejaVu Sans Mono, DejaVu Sans Mono Bold | `fc-match`, or `--dejavu-mono FILE`, `--dejavu-mono-bold FILE` |
| Open Sans | Open Sans, carried over from `Fonts.inc` | - (`--open-sans FILE` re-cuts it from a variable Open Sans) |

`fc-match` is asked for the family by name and refused if it offers another one.

The variant fits nothing of its own. It reads `Fonts.inc` (or `--reference`)
and keeps, per face, the pixel size, the baseline row, the digits' ink box and
every advance, so the cells, the baselines and every width a layout measures are
the unit's, and only the shapes in them change. The atlas and mask packing follow
from the new ink boxes, so `fontAtlasRows` and `fontMaskRows` differ (2296 and 80
rows rather than 2312 and 81).

Open Sans is open already, and the variable font the faces were cut from is the
mk2's (`../firmware-mk2/assets/fonts/OpenSans[wdth,wght].ttf`, at wdth 87.5 and
wght 550/700), which a Linux machine does not usually have (Arch's ttf-opensans
3.003, for one, is static Open Sans at 75 and 100 width only, and neither is the
unit's 87.5 at weight 550). So its four faces are carried over from
`Fonts.inc` byte for byte. (Re-cut from Google Fonts' current
`OpenSans[wdth,wght].ttf` with `--open-sans`, three advances round the other way:
Regular Medium `/` and `\` 7 to 6, Regular Large `*` 11 to 10.)

What the run prints is the comparison the variant rests on, the advances each
open face would have had at the unit's pixel size, against the unit's:

| face | open typeface | advances that differ (of 95) |
|---|---|---|
| SystemSmall, Arial Bold 11 px | Liberation Sans Bold | 0 |
| SystemMedium, Arial Bold 17 px | Liberation Sans Bold | 1 (`z` 9 to 8) |
| ProportionalRegularSmall, Helvetica 11 px | Liberation Sans | 0 |
| ProportionalRegularHuge, Helvetica 46 px | Liberation Sans | 0 |
| ProportionalBoldSmall, Arial Bold 11 px | Liberation Sans Bold | 0 |
| ProportionalBoldHuge, Arial Bold 47 px | Liberation Sans Bold | 0 |
| Monospaced, all eight, Menlo 11/16/22/44 px | DejaVu Sans Mono (Bold) | 0 |

The one that differs is kept at the unit's 9. Two other things differ and are
printed: Liberation Sans Bold at 11 and 17 px reaches one row higher than Arial
Bold (the top row of `` ` `` at 11 px and of `$` at 17 px are past the cell at the
unit's baseline and are cut), and Liberation's Huge digits are not quite as tall
as Helvetica's and Arial's (ink 4+32 and 3+33 rows for 3+34 and 2+34; the unit's
are kept). Left to fit sizes itself, makefont would pick other pixel sizes for
the open faces (Liberation Bold 15 px for SystemMedium, 49 and 48 px for the Huge
faces, DejaVu 45 px for Monospaced Regular Huge), which is why it does not.

A self-check that `--open` cannot have changed the default output: carrying
every face of `Fonts.inc` through the generator writes `Fonts.h` and `Fonts.inc`
back byte for byte.

## What is in it

| family | faces | typeface | drawn by |
|---|---|---|---|
| system | 2 | Arial Bold | the firmware's own windows |
| user | 16 | Open Sans, Helvetica, Arial Bold, Menlo | a preset's controls |

The user faces are four sizes, two weights and two spacings, which is the
mk2's matrix and the mk2's typefaces - Open Sans for the label sizes, Menlo
for the monospaced ones, the grotesques for the rest. Monospaced is a face of
its own rather than a wider pen; `MONOSPACED` in the script says why.

The system faces carry three colour schemes and the user faces six, because a
plain BTE copy carries whatever colour is in the pixels: a colour a face can
be drawn in is a band of its own. Six is the palette a preset can choose from,
and text asked for in anything else is drawn in the nearest of them.

The user faces are also cut as one bit masks, for the text that does not stand
on black. A band's edges were mixed against the field it was composited on, so
the same glyph on a fader's coloured bar wears a dark halo and the band built
the other way up wears a light one. A mask has no edges: the blitter's colour
expansion paints its set bits in a colour given per blit and does not touch the
clear ones, so it draws in any colour on anything - flat, which is what that
text had anyway from the character generator it replaces.

## What it costs

Nothing like what the bands would cost if they were carried. A glyph's shape
does not change with its colour, so what ships is the shape alone - four bits
a pixel of coverage, 184 KB - and the 4.1 MB of coloured bands is composited
into the display's memory when the unit starts, at about a second and a half
of SPI.

Four bits and not eight: sixteen levels of coverage is past the point where
another one changes a pixel on this panel, and the half thrown away is a third
of the firmware image.

The masks are 53 KB of the image and 81 KB of video memory, and they carry an
offset and a position a glyph on top of that - another 6 KB. Both offset tables
are 16 bit, and the script stops if a face outgrows that.

The atlas is packed one face at a time, so each face owns a contiguous run of
rows. Packing all of them together wastes about 190 rows fewer and costs the
unit far more: the compositor builds the atlas a row at a time and can only
skip a face it knows cannot reach that row.
