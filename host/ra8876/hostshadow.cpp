/*
 * hostshadow.cpp - the firmware side of the hi-res display (hosthires.h,
 * PLAN.md 3.12): RA8876::hostDrawHook and the text renderer's glyph hook
 * (an ELECTRA_HOST hook in TextAtlas.cpp), forwarded to the renderer as
 * plain structs. Built with the firmware's flags; it never draws.
 *
 * The glyphs' own blits (bteCopyChroma out of the coloured atlas,
 * bteExpansion out of the masks) are not forwarded: the renderer draws the
 * glyph from the hook instead, with a vector font.
 */
#include "FrameBuffer.h"
#include "Fonts/Fonts.h"
#include "HiResGraphics.h"
#include "hostapi.h"
#include "hosthires.h"

#include <string.h>

static const HostHiResSink *sink = nullptr;
/* a component drawing itself with paintHiRes(): its 1x drawing is not
 * forwarded (HiResGraphics::suppress) */
static bool suppressed = false;

const uint8_t *hostDisplayMemory(void)
{
    return RA8876::hostMemory();
}

void hostHiResCanvases(uint32_t addresses[3])
{
    addresses[0] = FRAME_BUFFER_1;
    addresses[1] = FRAME_BUFFER_2;
    addresses[2] = FRAME_MASK;
}

static bool fromGlyphAtlas(uint32_t source)
{
    return source >= (uint32_t)FRAME_GLYPHS && source < (uint32_t)FRAME_GLYPHS_END;
}

static void drawHook(RA8876 *display, const RA8876::HostDrawOp &op)
{
    if (!sink || suppressed) {
        return;
    }
    if ((op.kind == RA8876::HostDrawOp::BteCopyChroma
         || op.kind == RA8876::HostDrawOp::BteExpansion)
        && fromGlyphAtlas(op.source0)) {
        return;
    }
    HostHeapUncounted host;
    HostHiResOp o;
    o.kind = (int)op.kind;
    o.fill = op.fill;
    o.canvas = op.canvas;
    o.x1 = op.x1, o.y1 = op.y1, o.x2 = op.x2, o.y2 = op.y2, o.x3 = op.x3, o.y3 = op.y3;
    o.segment = op.segment;
    o.source0 = op.source0, o.sx = op.sx, o.sy = op.sy;
    o.source1 = op.source1, o.s1x = op.s1x, o.s1y = op.s1y;
    o.colour = op.colour;
    o.clipX = op.clipX, o.clipY = op.clipY, o.clipW = op.clipW, o.clipH = op.clipH;
    o.data = op.data;
    o.length = op.x2;
    o.memoryMode = op.segment;
    sink->op(&o);
}

void hostHiResInstall(const HostHiResSink *s)
{
    sink = s;
    RA8876::hostDrawHook = s ? drawHook : nullptr;
}

/* the face a glyph is in: its family, weight and size on the unit
 * (tools/makefont/makefont.py: SIZES, PROPORTIONAL, MONOSPACED, SYSTEM) */
bool hostDescribeFace(const FontFace &face, int &family, int &weight, int &pixels)
{
    static const int sizes[2][4] = { { 11, 17, 22, 46 }, { 11, 16, 22, 44 } };
    for (int size = 0; size < 2; size++) {
        if (&face == &fontSystem[size]) {
            family = hostHiResFontSans;
            weight = 700;
            pixels = size == 0 ? 11 : 17;
            return true;
        }
    }
    for (int spacing = 0; spacing < 2; spacing++) {
        for (int bold = 0; bold < 2; bold++) {
            for (int size = 0; size < 4; size++) {
                if (&face != &fontUser[spacing][bold][size]) {
                    continue;
                }
                pixels = sizes[spacing][size];
                if (bold && spacing == 0 && size == 3) {
                    pixels = 47;
                }
                if (spacing == 1) {
                    family = hostHiResFontMono;
                    weight = bold ? 700 : 400;
                } else if (size == 1 || size == 2) {
                    family = hostHiResFontOpenSans;
                    weight = bold ? 700 : 550;
                } else if (size == 0) {
                    /* Small too, though the unit's small face is cut from
                     * Helvetica and Arial Bold: at N x a label in it stood
                     * out in another typeface beside the names and values,
                     * and the editor draws small labels (a group's) in Open
                     * Sans as well. At its normal width, which fills the
                     * firmware's advances (cut for the wider Helvetica)
                     * where the semi-condensed cut left gaps. */
                    family = hostHiResFontOpenSansWide;
                    weight = bold ? 700 : 600;
                } else {
                    family = hostHiResFontSans;
                    weight = bold ? 700 : 400;
                }
                return true;
            }
        }
    }
    return false;
}

void hostTextGlyph(RA8876 *display,
                   const FontFace &face,
                   uint16_t index,
                   uint16_t x,
                   uint16_t y,
                   uint16_t width,
                   uint32_t colour)
{
    if (!sink || suppressed) {
        return;
    }
    HostHeapUncounted host;
    const FontGlyph &glyph = face.glyph[index];
    HostHiResGlyph g;
    g.canvas = display->getCanvasAddress();
    g.character = fontFirstGlyph + index;
    int ax = display->getActiveWindowX(), ay = display->getActiveWindowY();
    g.inkX = ax + x;
    g.inkY = ay + y;
    g.inkW = glyph.width;
    g.inkH = glyph.height;
    g.penX = g.inkX - glyph.left;
    g.baseline = g.inkY - glyph.top + face.baseline;
    g.cropW = width < glyph.width ? width : -1;
    if (!hostDescribeFace(face, g.family, g.weight, g.pixelSize)) {
        g.family = hostHiResFontSans, g.weight = 400, g.pixelSize = face.cell - 1;
    }
    g.colour = (uint16_t)colour;
    g.clipX = ax;
    g.clipY = ay;
    g.clipW = display->getActiveWindowWidth();
    g.clipH = display->getActiveWindowHeight();
    sink->glyph(&g);
}

/* --- HiResGraphics: a component's own hi-res drawing --- */

HiResGraphics::HiResGraphics(uint32_t canvas, int16_t x, int16_t y, uint16_t width, uint16_t height)
    : canvas(canvas), originX(x), originY(y), width(width), height(height)
{
}

bool HiResGraphics::enabled(void)
{
    return sink != nullptr;
}

void HiResGraphics::suppress(bool on)
{
    suppressed = on;
}

bool HiResGraphics::active(void)
{
    return sink != nullptr && !suppressed;
}

HiResGraphics::Suppress::Suppress(bool on) : previous(suppressed)
{
    if (on) {
        suppressed = true;
    }
}

HiResGraphics::Suppress::~Suppress()
{
    suppressed = previous;
}

static void emit(HostHiResShape &shape, uint32_t canvas, int x, int y, int w, int h)
{
    if (!sink) {
        return;
    }
    HostHeapUncounted host;
    shape.canvas = canvas;
    shape.clipX = x, shape.clipY = y, shape.clipW = w, shape.clipH = h;
    sink->shape(&shape);
}

#define HIRES_EMIT(s) emit(s, canvas, originX, originY, width, height)

void HiResGraphics::fillRect(float x, float y, float w, float h, uint32_t colour)
{
    HostHiResShape s = {};
    s.kind = hostHiResShapeFillRect;
    s.x = originX + x, s.y = originY + y, s.w = w, s.h = h;
    s.colour = (uint16_t)colour;
    HIRES_EMIT(s);
}

void HiResGraphics::fillRoundRect(float x, float y, float w, float h, float radius,
                                  uint32_t colour)
{
    HostHiResShape s = {};
    s.kind = hostHiResShapeFillRoundRect;
    s.x = originX + x, s.y = originY + y, s.w = w, s.h = h;
    s.radius = radius;
    s.colour = (uint16_t)colour;
    HIRES_EMIT(s);
}

void HiResGraphics::strokeRoundRect(float x, float y, float w, float h, float radius,
                                    float lineWidth, uint32_t colour)
{
    HostHiResShape s = {};
    s.kind = hostHiResShapeStrokeRoundRect;
    s.x = originX + x, s.y = originY + y, s.w = w, s.h = h;
    s.radius = radius;
    s.lineWidth = lineWidth;
    s.colour = (uint16_t)colour;
    HIRES_EMIT(s);
}

void HiResGraphics::line(float x1, float y1, float x2, float y2, float lineWidth, uint32_t colour)
{
    HostHiResShape s = {};
    s.kind = hostHiResShapeLine;
    s.x = originX + x1, s.y = originY + y1, s.w = originX + x2, s.h = originY + y2;
    s.lineWidth = lineWidth;
    s.colour = (uint16_t)colour;
    HIRES_EMIT(s);
}

void HiResGraphics::fillEllipse(float cx, float cy, float rx, float ry, uint32_t colour)
{
    HostHiResShape s = {};
    s.kind = hostHiResShapeFillEllipse;
    s.x = originX + cx, s.y = originY + cy, s.w = rx, s.h = ry;
    s.colour = (uint16_t)colour;
    HIRES_EMIT(s);
}

void HiResGraphics::strokeArc(float cx, float cy, float radius, float a0, float a1,
                              float lineWidth, uint32_t colour)
{
    HostHiResShape s = {};
    s.kind = hostHiResShapeStrokeArc;
    s.x = originX + cx, s.y = originY + cy;
    s.radius = radius;
    s.a0 = a0, s.a1 = a1;
    s.lineWidth = lineWidth;
    s.colour = (uint16_t)colour;
    HIRES_EMIT(s);
}

/* TextAtlas::drawString's layout: measured, aligned in width, a glyph per
 * character at the pen; the glyphs go to the renderer as the text hook's
 * do */
void HiResGraphics::text(int16_t x, int16_t y, const char *text, uint16_t w, TextAlign align,
                         uint32_t colour, TextSize size, TextFace face, TextSpacing spacing)
{
    textClipped(0, width, x, y, text, w, align, colour, size, face, spacing);
}

void HiResGraphics::textClipped(int16_t clipFrom, int16_t clipTo, int16_t x, int16_t y,
                                const char *text, uint16_t w, TextAlign align, uint32_t colour,
                                TextSize size, TextFace face, TextSpacing spacing)
{
    if (!sink || !text || clipTo <= clipFrom) {
        return;
    }
    HostHeapUncounted host;
    /* TextUser::fontFor() (private there) */
    uint8_t sizeIndex = (uint8_t)size < 4 ? (uint8_t)size : (uint8_t)TextSize::medium;
    uint8_t faceIndex = (uint8_t)face < 2 ? (uint8_t)face : (uint8_t)TextFace::regular;
    uint8_t spacingIndex = (uint8_t)spacing < 2 ? (uint8_t)spacing : 0;
    const FontFace &font = fontUser[spacingIndex][faceIndex][sizeIndex];
    uint16_t textWidth = 0;
    for (const char *c = text; *c; c++) {
        uint8_t ch = (uint8_t)*c;
        uint16_t index = (ch >= fontFirstGlyph && ch <= fontLastGlyph) ? ch - fontFirstGlyph : 0;
        textWidth += font.glyph[index].advance;
    }
    if (textWidth > w) {
        textWidth = w;
    }
    uint16_t xPosition = 0;
    if (align == TextAlign::center) {
        xPosition = (w - textWidth) / 2;
    } else if (align == TextAlign::right) {
        xPosition = w - textWidth;
    }
    HostHiResGlyph g;
    g.canvas = canvas;
    if (!hostDescribeFace(font, g.family, g.weight, g.pixelSize)) {
        g.family = hostHiResFontSans, g.weight = 400, g.pixelSize = font.cell - 1;
    }
    g.colour = (uint16_t)colour;
    g.cropW = -1;
    int from = clipFrom < 0 ? 0 : clipFrom;
    int to = clipTo > width ? width : clipTo;
    if (to <= from) {
        return;
    }
    g.clipX = originX + from, g.clipY = originY, g.clipW = to - from, g.clipH = height;
    uint16_t pen = 0;
    for (const char *c = text; *c; c++) {
        uint8_t ch = (uint8_t)*c;
        uint16_t index = (ch >= fontFirstGlyph && ch <= fontLastGlyph) ? ch - fontFirstGlyph : 0;
        const FontGlyph &glyph = font.glyph[index];
        if (glyph.width && glyph.height) {
            g.character = fontFirstGlyph + index;
            g.penX = originX + x + xPosition + pen;
            g.baseline = originY + y + font.baseline;
            g.inkX = g.penX + glyph.left;
            g.inkY = originY + y + glyph.top;
            g.inkW = glyph.width;
            g.inkH = glyph.height;
            sink->glyph(&g);
        }
        pen += glyph.advance;
    }
}
