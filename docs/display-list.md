# The Anton display list (Lua widgets, format 1)

What `anton_widget_frame` hands back (`include/anton.h`, "Lua widgets";
`docs/zynthian-inprocess-plan.md` §5, §9.2, §12): one frame of a Lua widget - a
Custom control whose script gave it a paint callback - as the paint callback drew
it, recorded instead of rasterised. The library makes it
(`host/bsp/hostwidgets.cpp`); the `AntonWidget` QML item
(`host/widget/AntonReplay.cpp`) and the Python replayer
(`zynlibs/anton/anton_widget.py`) draw it; `anton_widget.decode()`
and `to_json()` read it.

## Layout

Little-endian throughout. Coordinates and sizes are 32-bit IEEE floats in the
control's **logical coordinates**: its Electra One pixels, (0, 0) at its top left,
the header's width and height its size (the control's bounds on the Electra One's
1024 x 600 screen). A replayer scales them to its own cell; nothing in the list
depends on the size it is drawn at.

### Header (16 bytes)

| Offset | Type | |
| --- | --- | --- |
| 0 | `u8[2]` | magic `"ED"` |
| 2 | `u8` | format version: **1** |
| 3 | `u8` | header length in bytes (16; ops start here - a later version may grow it) |
| 4 | `u16` | logical width |
| 6 | `u16` | logical height |
| 8 | `u32` | number of ops |
| 12 | `u16` | flags: bit 0 `BITMAP` (the frame went over the op cap and is one bitmap op), bit 1 `TRUNCATED` (the paint made over 2^20 calls; the rest were dropped) |
| 14 | `u16` | reserved, 0 |

A replayer refuses a version it does not know as a whole (a new major layout);
within version 1, new ops may appear at any time.

### Ops

Each op is an 8-byte head and its payload:

| Offset | Type | |
| --- | --- | --- |
| 0 | `u16` | opcode |
| 2 | `u16` | op flags (0) |
| 4 | `u32` | payload length in bytes (always a multiple of 4; padding is zero) |
| 8 | ... | payload |

**A replayer skips an opcode it does not know by its length**, and also reads a
known op only as far as it knows it (a later version may append fields). An op
whose length runs past the end ends the list.

### State

The replay starts with the clip at the control's area (0, 0, width, height) and
the colour white. The colour is state (`SET_COLOR`), as `graphics.setColor` is.

| Op | Code | Payload |
| --- | --- | --- |
| `SAVE` | 0x01 | - : pushes the clip and the colour |
| `RESTORE` | 0x02 | - : pops them (an unmatched one is ignored) |
| `CLIP_RECT` | 0x03 | `f32 x, y, w, h`: the clip intersected with the rectangle |
| `SET_COLOR` | 0x04 | `u32 argb, u8 palette, u8[3]`: the colour of what follows |
| `SET_TEXT_BACKGROUND` | 0x05 | `u32 argb, u8 palette, u8[3]`: `graphics.setBackgroundColor` - what the unit's anti-aliased text is blended onto; a vector replayer ignores it |
| `CLEAR` | 0x06 | `u32 argb, u8 palette, u8[3]`: the whole area filled (the control's background, before the paint: palette `BACKGROUND`) |

The recorder writes no `SAVE`, `RESTORE` or `CLIP_RECT` (the Lua API has no
clipping); every replayer handles them.

### Colours and the palette

A colour is ARGB (`0xAARRGGBB`; the recorder's are opaque, the script's 24-bit
colours in full - not the panel's RGB565) and a **palette index**: where the
colour is one of the Electra One's named colours, its index, so a replayer can map it to
a theme token instead (`AntonWidget.theme`, the Python replayer's `palette`):

| Index | Name | ARGB |
| --- | --- | --- |
| 0 | `WHITE` | `FFFFFFFF` |
| 1 | `RED` | `FFF45C51` |
| 2 | `ORANGE` | `FFF49500` |
| 3 | `BLUE` | `FF529DEC` |
| 4 | `GREEN` | `FF03A598` |
| 5 | `PURPLE` | `FFC44795` |
| 16 | `BACKGROUND` | the control's background (black): the `CLEAR`, and any `SET_COLOR`/`SET_TEXT_BACKGROUND` of exactly that colour (scripts fill their own background with a literal `0x000000`), and of the script's own **panel colour**: the colour of its first drawing when that is a `fillRect`/`fillRoundRect` from 0,0 covering the whole control in a dark colour (every channel ≤ `0x30`; Euclidean's cards: `0x101010`, `0x141414`). A lit button filling itself with an accent colour is not a panel |
| 255 | none | |

The index is given by value: a script that writes `0xF45C51` gets `RED` as one
that writes `RED` does (the Lua globals are plain numbers; nothing tells them
apart). Colours computed with `graphics.blend`/`dim` get an index only when they
land exactly on a named one.

### Shapes

Each is the `graphics.*` call of the same name with the script's own arguments,
in the **Electra One's pixel model**: a pixel (x, y) is the square from (x, y) to
(x + 1, y + 1); outlines and lines are one pixel wide through the pixel centres
(x + 0.5, y + 0.5). Drawn at any scale this is the shape the unit draws at 1x,
anti-aliased (the emulator's hi-res display draws the same way,
`host/hires/hires.cpp`).

| Op | Code | Payload | Drawn as |
| --- | --- | --- | --- |
| `PIXEL` | 0x10 | `f32 x, y` | the pixel's square |
| `LINE` | 0x11 | `f32 x1, y1, x2, y2` | a line between the two pixel centres, 1 wide, square caps |
| `RECT` | 0x12 | `f32 x, y, w, h` | its four edges, each a row or column of pixels inside (x, y, w, h); nothing for w or h <= 0 |
| `FILL_RECT` | 0x13 | `f32 x, y, w, h` | the rectangle |
| `ROUND_RECT` | 0x14 | `f32 x, y, w, h, r` | r 0: as `RECT`; else a rounded rectangle 1 wide through the edge pixels' centres (inset 0.5), corner radius min(r, min(w, h) / 2) |
| `FILL_ROUND_RECT` | 0x15 | `f32 x, y, w, h, r` | r 0: as `FILL_RECT`; else the rounded rectangle, radius min(r + 0.5, min(w, h) / 2) |
| `TRIANGLE` | 0x16 | `f32 x1, y1, x2, y2, x3, y3` | three `LINE`s |
| `FILL_TRIANGLE` | 0x17 | `f32 x1, y1, x2, y2, x3, y3` | the triangle through the three pixel centres, filled and outlined 1 wide (it covers its edge pixels) |
| `ELLIPSE` | 0x1A | `f32 cx, cy, rx, ry` | an ellipse 1 wide (flat caps) about the pixel centre (cx + 0.5, cy + 0.5), radii rx, ry (`drawCircle`: rx = ry) |
| `FILL_ELLIPSE` | 0x1B | `f32 cx, cy, rx, ry` | the ellipse about that centre with radii rx + 0.5, ry + 0.5 (`fillCircle`) |
| `FILL_CURVE` | 0x1C | `f32 cx, cy, r, u32 segment` | the quarter (`segment` & 3: 0 lower left, 1 upper left, 2 upper right, 3 lower right) of the disc `FILL_ELLIPSE(cx, cy, r, r)`, its centre row and column included |
| `ARC` | 0x1D | `f32 cx, cy, r, from, to, thickness` | `graphics.drawArc`: a ring segment about (cx + 0.5, cy + 0.5) from the smaller of the two angles over min(abs(to - from), 360) degrees, angles clockwise from twelve o'clock; inner radius max(0, r - t / 2), outer r + t / 2 with t = max(1, thickness); flat ends |

Coordinates are kept as the script gave them; a negative one (which the unit
wraps through its 16-bit registers) stays negative and is clipped.

### Text

`TEXT` (0x20) is `graphics.print(x, y, text, width, align [, face, size,
spacing])`, laid out as the firmware lays it out (`TextAtlas::drawString`): the
text measured with the face's own advances (`graphics.getTextWidth` reads the
same tables), the measure held to `width`, the start moved by the alignment, a
glyph per byte. The op carries the result, so a replayer puts every glyph where
the unit does and a script's own layout holds.

| Type | Field | |
| --- | --- | --- |
| `f32` | x, y | the box's top left (y is the line's top, not the baseline) |
| `f32` | width | the box's width |
| `u8` | align | 0 left, 1 centre, 2 right |
| `u8` | face | the Electra One's: 0 regular, 1 bold |
| `u8` | size | the Electra One's: 0 small, 1 medium, 2 large, 3 huge |
| `u8` | spacing | the Electra One's: 0 proportional, 1 monospaced |
| `f32` | baseline | the baseline's offset below y |
| `f32` | lineHeight | the face's line box (`graphics.getTextHeight`) |
| `u16` | family | the vector face standing for the Electra One's: 0 sans (Liberation Sans, Arial, Helvetica), 1 Open Sans SemiCondensed (drawn as Open Sans narrowed to 87.5 %), 2 monospace (DejaVu Sans Mono, Menlo), 3 Open Sans |
| `u16` | weight | CSS weight (400 regular, 550 the unit's medium, 600, 700 bold) |
| `f32` | pixelSize | the face's size on the unit, in logical pixels |
| `f32` | textWidth | the measured width, held to `width` |
| `u32` | n | the text's length in bytes |
| `f32[n]` | pens | each byte's pen position, relative to x (alignment included) |
| `u8[n]` | text | the text as the script gave it (UTF-8), padded to 4 |

The replayers draw each byte 0x21-0x7E as that character with its pen at
(x + pens[i], y + baseline) in the family, weight and pixel size given, and
nothing for any other byte. That is exactly what the unit draws: its fonts have
the glyphs 0x20-0x7E, and every other byte - each byte of a UTF-8 sequence, a
control character, DEL - is drawn as the space (`TextAtlas::glyphIndex`): no
ink, a space's advance. The recorder lays the text out with the same tables,
so such a byte has its own pen, a space's width after the one before, and the
measured width counts it so (`graphics.getTextWidth` agrees). "Aé€B" is drawn
as "A", five spaces, "B": the same picture as the script printing that
(`tests/widget_test.py` checks the item, the Python replayer and the emulator
against each other on such strings; the text is not NUL-terminated in the op,
but the firmware stops at a NUL, and so does the recorder).

UTF-8 is deliberately not drawn: the pens and the measured width are the
unit's, a space per byte, so a glyph drawn for "é" would sit in a two-space gap
it does not fit, collide with the next character or run past a right-aligned
box, and a script's own layout (which measured the same widths) would be off.
Drawing it would show text the unit never shows. A replayer that wants it
anyway may draw the whole string from x + pens[0] with its own font metrics,
giving up the unit's layout.

### Bitmap

`BITMAP` (0x30): `f32 x, y, w, h` (where it goes, logical), `u32 pixelWidth,
pixelHeight, format`, then the pixels. Format 1: ARGB32, a `u32` per pixel
(`0xAARRGGBB`), rows top to bottom. Drawn scaled to (x, y, w, h), nearest
neighbour (it is 1x pixel art).

A frame whose paint made more drawing calls than the op cap
(`anton_options.widget_op_cap`, default 4096; per-pixel drawing) is one `BITMAP`
of the control's area at 1x (the header's `BITMAP` flag): the calls drawn by the
firmware's own 1x renderer onto an off-screen canvas, the control's background
under them.

## What a frame starts with

The recorder writes `CLEAR` in the control's background (palette `BACKGROUND`)
and `SET_COLOR` white, then the script's calls in order. `ControlComponent`'s own
decoration on the unit (the active control's underline) is not part of a widget:
the host draws its own selection.

## Example

`to_json()` of the widget fixture's PAD (`tests/fixtures/widgets`), shortened:

```json
{"version": 1, "width": 146, "height": 146, "flags": 0, "count": 8, "ops": [
 {"op": "clear", "argb": "#FF000000", "palette": 16},
 {"op": "setColor", "argb": "#FFFFFFFF", "palette": 0},
 {"op": "setColor", "argb": "#FF303030", "palette": 255},
 {"op": "fillRoundRect", "x": 4.0, "y": 4.0, "w": 138.0, "h": 60.0, "r": 6.0},
 {"op": "setColor", "argb": "#FFFFFFFF", "palette": 0},
 {"op": "text", "x": 4.0, "y": 70.0, "width": 138.0, "align": 1, "face": 1, "size": 0,
  "spacing": 0, "baseline": 9.0, "lineHeight": 12.0, "family": 3, "weight": 700,
  "pixelSize": 11.0, "textWidth": 73.0, "pens": [32.0, 41.0, ...], "text": "ON 0 LEVEL 0"},
 ...]}
```

## Versions

1 (L3, 2026-12): the ops above.
