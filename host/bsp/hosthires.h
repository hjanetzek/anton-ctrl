/*
 * hosthires.h - the hi-res display (PLAN.md 3.12): a second picture of the
 * screen at N times the resolution, beside the exact 1x display memory.
 *
 * The firmware side (host/ra8876/hostshadow.cpp, built with the firmware's
 * flags) forwards every drawing operation of the RA8876 and every glyph the
 * text renderer blits; the renderer (host/hires/hires.cpp, Qt, built with
 * the host's flags) draws them on shadow canvases with QPainter. The two
 * meet only in this header, so it holds plain ints: no enums (the firmware
 * is built with -fshort-enums), no Qt and no firmware types.
 *
 * Nothing here writes the 1x display memory: the exact picture, the
 * screenshots and every test stay what they are without --hires.
 */
#pragma once

#include <stdint.h>

/* the kinds, as RA8876::HostDrawOp::Kind */
static const int hostHiResLine = 0;
static const int hostHiResRect = 1;
static const int hostHiResRoundRect = 2;
static const int hostHiResTriangle = 3;
static const int hostHiResEllipse = 4;
static const int hostHiResCurve = 5;
static const int hostHiResPixel = 6;
static const int hostHiResBteFill = 7;
static const int hostHiResBteCopy = 8;
static const int hostHiResBteCopyChroma = 9;
static const int hostHiResBteCopyRop = 10;
static const int hostHiResBteExpansion = 11;
static const int hostHiResMemoryWrite = 12;

/* one drawing operation, in absolute 1x coordinates (RA8876::HostDrawOp) */
struct HostHiResOp {
    int kind;
    int fill;
    uint32_t canvas;    /* the destination's address */
    int x1, y1, x2, y2; /* points, or the destination rectangle (inclusive) */
    int x3, y3;         /* the third point, or the radii */
    int segment;        /* the curve's quarter, or the ROP and operation */
    uint32_t source0;
    int sx, sy;
    uint32_t source1;
    int s1x, s1y;
    uint32_t colour; /* RGB565: the foreground, or the chroma key */
    int clipX, clipY, clipW, clipH; /* the active window */
    const uint8_t *data; /* MemoryWrite: the bytes, length of them */
    int length;
    int memoryMode; /* MemoryWrite: 0 linear, 1 8 bpp, 2 16 bpp, 3 24 bpp */
};

/* one glyph of the firmware's text, where its blit puts it */
static const int hostHiResFontSans = 0;     /* Arial, Helvetica on the unit */
static const int hostHiResFontOpenSans = 1; /* Open Sans SemiCondensed */
static const int hostHiResFontMono = 2;     /* Menlo */
static const int hostHiResFontOpenSansWide = 3; /* Open Sans at its normal width */
struct HostHiResGlyph {
    uint32_t canvas;
    int character;
    int penX;      /* where the character's cell starts */
    int baseline;  /* the row the glyph stands on */
    int inkX, inkY, inkW, inkH; /* the ink box the firmware blits */
    int cropW;     /* the blit's width when it is cropped (two colours), or -1 */
    int family;
    int weight;    /* CSS weight */
    int pixelSize; /* the face's rasteriser size on the unit */
    uint32_t colour; /* RGB565 */
    int clipX, clipY, clipW, clipH;
};

/* a shape of a component's paintHiRes() (HiResGraphics.h): absolute 1x
 * coordinates as floats, clipped to the component */
static const int hostHiResShapeFillRect = 0;
static const int hostHiResShapeFillRoundRect = 1;
static const int hostHiResShapeStrokeRoundRect = 2;
static const int hostHiResShapeLine = 3;
static const int hostHiResShapeFillEllipse = 4;
static const int hostHiResShapeStrokeArc = 5;
struct HostHiResShape {
    int kind;
    uint32_t canvas;
    float x, y, w, h; /* a rectangle; a line's ends (x, y)-(w, h); a centre
                         and radii (x, y, w, h) */
    float radius;
    float a0, a1; /* an arc's angles, radians, clockwise from the right */
    float lineWidth;
    uint32_t colour; /* RGB565 */
    int clipX, clipY, clipW, clipH;
};

/* what the renderer gives the firmware side */
struct HostHiResSink {
    void (*op)(const HostHiResOp *op);
    void (*glyph)(const HostHiResGlyph *glyph);
    void (*shape)(const HostHiResShape *shape);
};

/* firmware side (hostshadow.cpp): start forwarding to sink, or stop (null) */
void hostHiResInstall(const HostHiResSink *sink);
/* the canvases with a shadow: FRAME_BUFFER_1, FRAME_BUFFER_2, FRAME_MASK
 * (the last one is a keyed source: drawn without anti-aliasing) */
void hostHiResCanvases(uint32_t addresses[3]);
/* the 1x display memory, 16 MB, and the address the panel shows */
const uint8_t *hostDisplayMemory(void);
uint32_t hostPanelAddress(void);

/* the renderer (host/hires/hires.cpp, built when Qt 6 is there) */
#ifdef HOST_WITH_HIRES
/* N: 1-4; installs the sink. Call on the main thread before the firmware
 * starts (it makes the QGuiApplication the fonts need). */
bool hiresStart(int scale, int argc, char **argv);
int hiresScale(void);
/* firmware thread: a copy of the panel's shadow for the window */
void hiresPublish(void);
/* any thread: the newest published copy, 0xFFRRGGBB (SDL's ARGB8888),
 * (1024 N) x (600 N); false when there is none newer than *generation */
bool hiresFetch(uint32_t *pixels, uint64_t *generation);
/* firmware thread: a PNG of the panel's shadow, once everything recorded
 * before has been rendered */
bool hiresScreenshot(const char *file);
/* called on the render thread after each frame it published with new
 * pixels (the Qt front end wakes on it); null for none */
void hiresSetPublishCallback(void (*callback)(void));
/* the render thread stopped, after what is queued (before _exit) */
void hiresStop(void);
/* how often the render thread fell so far behind that the queue was
 * replaced by a resync from the 1x canvases */
uint64_t hiresResyncs(void);
#endif
