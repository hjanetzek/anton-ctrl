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
#include "hostapi.h"
#include "hosthires.h"

static const HostHiResSink *sink = nullptr;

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
    if (!sink) {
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
static bool describe(const FontFace &face, int &family, int &weight, int &pixels)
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
    if (!sink) {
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
    if (!describe(face, g.family, g.weight, g.pixelSize)) {
        g.family = hostHiResFontSans, g.weight = 400, g.pixelSize = face.cell - 1;
    }
    g.colour = (uint16_t)colour;
    g.clipX = ax;
    g.clipY = ay;
    g.clipW = display->getActiveWindowWidth();
    g.clipH = display->getActiveWindowHeight();
    sink->glyph(&g);
}
