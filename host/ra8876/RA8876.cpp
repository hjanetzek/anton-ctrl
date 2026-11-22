/*
 * RA8876.cpp - the RAiO RA8876 display controller in software (PLAN.md 3.3).
 *
 * The methods of lib/RA8876's class, carried out on a host copy of the
 * display memory instead of being sent to the chip over SPI. What each
 * method does follows firmware-mk1/lib/RA8876/RA8876.cpp (which registers
 * it sets) and the RAiO RA8876 datasheet (v1.1, 2017, chapters 12-13 and
 * the register descriptions):
 *
 * - The geometry engine draws in the canvas (CVSSA, canvas width 1024) at
 *   the colour depth of the memory mode, in the foreground colour. The
 *   library adds the active window's position to every point; the chip
 *   clips to the active window.
 * - The BTE works on its own windows, 1024 pixels wide (set at init).
 *   Source 0's position is taken as given; source 1's and the
 *   destination's get the active window's position added, as the library
 *   writes them. The BTE is not clipped by the active window.
 *   - memory copy with ROP (operation 2): the 16 ROPs of datasheet table
 *     13-2 on S0 and S1, bit by bit;
 *   - memory copy with chroma key (5): S0 pixels other than the background
 *     colour register;
 *   - memory copy with opacity (A), picture mode: D = S0 (1 - a) + S1 a,
 *     a = REG[B5h] / 32 (32 and above: 1);
 *   - memory copy with colour expansion and chroma key (F): S0 is a 1 bit
 *     image, a byte per eight pixels, most significant bit first (the start
 *     bit of the ROP field, 15, taken as bit 7 of the 8 bit S0 depth the
 *     library sets); a 1 is the foreground colour, a 0 leaves the
 *     destination alone;
 *   - solid fill (C).
 * - The memory port: a linear byte address in the linear mode; x, y on the
 *   canvas in the block modes, moving right and wrapping at the active
 *   window's right edge to its left edge on the next line.
 *
 * Pixels are RGB565, two bytes, low byte first: writeRAM16 sends the low
 * byte first, and the firmware uploads its uint16_t rows (little endian on
 * the Cortex-M4) byte by byte in memory order.
 *
 * Rasterising: lines are Bresenham's; ellipses, circles, curves and the
 * corners of rounded rectangles are rows of half widths round(a sqrt(1 -
 * dy^2 / b^2)), filled as spans and outlined as the pixels of the filled
 * shape that are not covered by the rows above and below. The chip's own
 * rasteriser is not documented to the pixel; this is close, not exact.
 */
#include "RA8876.h"
#include "hostapi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <vector>

/* the display memory: 16 MB of SDRAM on the unit */
static const uint32_t memorySize = 16 * 1024 * 1024;

uint32_t RA8876::statusWaitTimeouts = 0;
size_t RA8876::bulkWriteChunk = 0;
uint32_t RA8876::writeClock = RA8876_SPI_SPEED;
uint32_t RA8876::readClock = RA8876_SPI_READ_SPEED;
void (*RA8876::hostFrameCallback)(RA8876 *display) = nullptr;
void (*RA8876::hostDrawHook)(RA8876 *display, const HostDrawOp &op) = nullptr;

uint8_t *RA8876::hostMemory(void)
{
    /* mapped, not allocated: it is the display's memory, not the firmware's
     * heap (which the RAM model counts) */
    static uint8_t *memory = (uint8_t *)mmap(
        nullptr, memorySize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return memory;
}

uint32_t RA8876::hostMemorySize(void)
{
    return memorySize;
}

/* --- pixels in the display memory --- */

static inline uint16_t get16(uint32_t a)
{
    if (a + 1 >= memorySize) {
        return 0;
    }
    const uint8_t *m = RA8876::hostMemory();
    return m[a] | (m[a + 1] << 8);
}

static inline void put16(uint32_t a, uint16_t v)
{
    if (a + 1 >= memorySize) {
        return;
    }
    uint8_t *m = RA8876::hostMemory();
    m[a] = (uint8_t)v;
    m[a + 1] = (uint8_t)(v >> 8);
}

static inline uint8_t get8(uint32_t a)
{
    return a < memorySize ? RA8876::hostMemory()[a] : 0;
}

/* RGB565 to the RGB332 of the 8 bpp modes */
static inline uint8_t to332(uint16_t c)
{
    return (uint8_t)(((c >> 8) & 0xE0) | ((c >> 6) & 0x1C) | ((c >> 3) & 0x03));
}

static inline uint32_t bppOf(RA8876::MemoryMode mode)
{
    return (mode == RA8876::Bpp16) ? 2 : (mode == RA8876::Bpp24) ? 3 : 1;
}

uint16_t RA8876::hostPanelPixel(uint16_t x, uint16_t y) const
{
    return get16(mainWindowAddress + ((uint32_t)y * mainWindowWidth + x) * 2);
}

void RA8876::hostPanelRow(uint16_t y, uint16_t *out, uint16_t width) const
{
    const uint32_t start = mainWindowAddress + (uint32_t)y * mainWindowWidth * 2;
    if (start + (uint32_t)width * 2 > memorySize) {
        for (uint16_t x = 0; x < width; x++) {
            out[x] = hostPanelPixel(x, y);
        }
        return;
    }
    /* the memory holds a pixel low byte first, as x86 and ARM do */
    static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "a little-endian host");
    memcpy(out, hostMemory() + start, (size_t)width * 2);
}

/* --- construction --- */

RA8876::RA8876(int csPin, int resetPin)
    : activeWindowX(0),
      activeWindowY(0),
      activeWindowWidth(0),
      activeWindowHeight(0),
      foregroundColor(0),
      m_csPin(csPin),
      m_resetPin(resetPin),
      m_width(0),
      m_height(0),
      m_memoryMode(DEFAULT_BPP),
      m_textColor(0xFFFF),
      m_textScaleX(1),
      m_textScaleY(1),
      m_fontSource(RA8876_FONT_SOURCE_INTERNAL),
      m_fontSize(RA8876_FONT_SIZE_16),
      m_fontFlags(0),
      canvasAddress(0),
      canvasWidth(0),
      mainWindowAddress(0),
      mainWindowWidth(0),
      cursorX(0),
      cursorY(0),
      bteChromaColor(0),
      backlight(0),
      bteWindowWidth(0),
      bteAlpha(0),
      memoryAddress(0),
      portPhase(0)
{
}

/* the chip answers at once: no PLL, SDRAM or panel to wait for. The state
 * is what initDisplay() leaves. */
bool RA8876::init(void)
{
    m_width = 1024;
    m_height = 600;
    mainWindowAddress = 0;
    mainWindowWidth = m_width;
    canvasAddress = 0;
    canvasWidth = m_width;
    activeWindowX = 0;
    activeWindowY = 0;
    activeWindowWidth = m_width;
    activeWindowHeight = m_height;
    m_memoryMode = Bpp16;
    bteWindowWidth = m_width;
    hostMemory();
    return true;
}

void RA8876::initExternalFontRom(int spiIf, enum ExternalFontRom chip)
{
}

void RA8876::colorBarTest(bool enabled)
{
}

void RA8876::setTextMode(void)
{
}

void RA8876::setGraphicsMode(void)
{
}

void RA8876::setForegroundColor(uint32_t color)
{
    foregroundColor = color;
}

uint32_t RA8876::getForegroundColor(void)
{
    return foregroundColor;
}

/* --- the geometry engine --- */

void RA8876::hook(HostDrawOp &op)
{
    /* between two chip commands: where the MIDI interrupt preempts a
     * repaint on the unit (hostcore.cpp, TODO.md R5a) */
    hostPreemptPoint();
    op.clipX = activeWindowX;
    op.clipY = activeWindowY;
    op.clipW = activeWindowWidth;
    op.clipH = activeWindowHeight;
    if (hostDrawHook) {
        hostDrawHook(this, op);
    }
}

/* A coordinate as the chip gets it: the library adds the active window's
 * position in uint16_t (RA8876.cpp: x1 += activeWindowX), so a -1 from the
 * firmware becomes the pixel left of the window, and the chip's coordinate
 * registers hold 13 bits. */
static inline int chip(int coordinate)
{
    return (uint16_t)coordinate & 0x1FFF;
}

/* a pixel of the canvas in the foreground colour, clipped to the active
 * window */
void RA8876::plot(int x, int y)
{
    if (x < activeWindowX || y < activeWindowY || x >= activeWindowX + activeWindowWidth
        || y >= activeWindowY + activeWindowHeight || x >= canvasWidth) {
        return;
    }
    uint32_t bpp = bppOf(m_memoryMode);
    uint32_t a = canvasAddress + ((uint32_t)y * canvasWidth + x) * bpp;
    if (bpp == 2) {
        put16(a, foregroundColor);
    } else if (bpp == 1) {
        if (a < memorySize) {
            hostMemory()[a] = to332(foregroundColor);
        }
    } else if (a + 2 < memorySize) {
        uint8_t *m = hostMemory();
        m[a] = (foregroundColor & 0x1F) << 3;
        m[a + 1] = ((foregroundColor >> 5) & 0x3F) << 2;
        m[a + 2] = (foregroundColor >> 11) << 3;
    }
}

void RA8876::spanFill(int y, int x1, int x2)
{
    if (y < activeWindowY || y >= activeWindowY + activeWindowHeight) {
        return;
    }
    int left = activeWindowX;
    int right = activeWindowX + activeWindowWidth - 1;
    if (right >= canvasWidth) {
        right = canvasWidth - 1;
    }
    if (x1 < left) {
        x1 = left;
    }
    if (x2 > right) {
        x2 = right;
    }
    if (x1 > x2) {
        return;
    }
    if (bppOf(m_memoryMode) == 2) {
        uint32_t a = canvasAddress + ((uint32_t)y * canvasWidth + x1) * 2;
        if (a + (uint32_t)(x2 - x1 + 1) * 2 > memorySize) {
            return;
        }
        uint8_t *m = hostMemory() + a;
        for (int x = x1; x <= x2; x++) {
            *m++ = (uint8_t)foregroundColor;
            *m++ = (uint8_t)(foregroundColor >> 8);
        }
        return;
    }
    for (int x = x1; x <= x2; x++) {
        plot(x, y);
    }
}

/* a row of a shape: from left to right, empty when left > right */
struct RA8876::Span {
    int left;
    int right;
};

/* fills the spans, or draws their outline: the pixels of a row that the
 * rows above and below do not cover (and the whole first and last row) */
void RA8876::drawSpans(const Span *spans, int y0, int rows, bool fill)
{
    for (int i = 0; i < rows; i++) {
        const Span &s = spans[i];
        if (s.left > s.right) {
            continue;
        }
        if (fill) {
            spanFill(y0 + i, s.left, s.right);
            continue;
        }
        Span above = (i > 0) ? spans[i - 1] : Span{ 1, 0 };
        Span below = (i + 1 < rows) ? spans[i + 1] : Span{ 1, 0 };
        int innerLeft = above.left > below.left ? above.left : below.left;
        int innerRight = above.right < below.right ? above.right : below.right;
        if (above.left > above.right || below.left > below.right || innerLeft > innerRight) {
            spanFill(y0 + i, s.left, s.right);
            continue;
        }
        /* the ends, and what sticks out beyond the inner part */
        spanFill(y0 + i, s.left, innerLeft - 1 > s.left ? innerLeft - 1 : s.left);
        spanFill(y0 + i, innerRight + 1 < s.right ? innerRight + 1 : s.right, s.right);
    }
}

/* the half width of an ellipse with radii a, b at dy from its centre row */
static int halfWidth(int a, int b, int dy)
{
    if (b <= 0) {
        return a;
    }
    double t = 1.0 - (double)dy * dy / ((double)b * b);
    if (t < 0) {
        return -1;
    }
    return (int)floor(a * sqrt(t) + 0.5);
}

void RA8876::drawPixel(uint16_t x, uint16_t y)
{
    HostDrawOp op = {};
    op.kind = HostDrawOp::Pixel;
    op.canvas = canvasAddress;
    op.x1 = chip(x + activeWindowX);
    op.y1 = chip(y + activeWindowY);
    op.colour = foregroundColor;
    hook(op);
    /* as the library: through the memory port */
    setAddress(chip(x + activeWindowX), chip(y + activeWindowY));
    writeRAM16(foregroundColor);
}

/*
 * Bresenham's line (the all-octant form below), handed out as runs: for each
 * row the line passes, the first and last x it plots there. The same pixels
 * as a pixel by pixel walk, but the steps along a run are taken in one go,
 * so a line far longer than the screen costs its rows, not its length: the
 * firmware hands the chip coordinates such as -1 wrapped to 65535, and the
 * envelopes' fills drew triangles 65,000 pixels wide (TODO.md R2).
 */
template <typename Run>
static void bresenhamRuns(int ax, int ay, int bx, int by, Run run)
{
    const int64_t dx = abs(bx - ax), dy = -(int64_t)abs(by - ay);
    const int sx = ax < bx ? 1 : -1, sy = ay < by ? 1 : -1;
    int64_t err = dx + dy;
    for (;;) {
        if (ay == by) {
            /* the last row: through to the end */
            run(ay, ax, bx);
            return;
        }
        /* the iterations that step x only (2 err > dx), then the one that
         * also steps y */
        int64_t k = 0;
        if (2 * err - dx > 0) {
            k = (dy == 0) ? 0 : (2 * err - dx + (-2 * dy) - 1) / (-2 * dy);
        }
        int x0 = ax;
        ax += (int)(sx * k);
        err += k * dy;
        run(ay, x0, ax);
        /* the iteration that leaves the row */
        int64_t e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            ax += sx;
        }
        if (e2 <= dx) {
            err += dx;
            ay += sy;
        }
    }
}

void RA8876::drawLine(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    int ax = chip(x1 + activeWindowX), ay = chip(y1 + activeWindowY);
    int bx = chip(x2 + activeWindowX), by = chip(y2 + activeWindowY);
    HostDrawOp op = {};
    op.kind = HostDrawOp::Line;
    op.canvas = canvasAddress;
    op.x1 = ax, op.y1 = ay, op.x2 = bx, op.y2 = by;
    op.colour = foregroundColor;
    hook(op);

    bresenhamRuns(ax, ay, bx, by, [this](int y, int from, int to) {
        spanFill(y, from < to ? from : to, from < to ? to : from);
    });
}

/* a rectangle, rounded with radii a, b at the corners when they are not 0 */
static void roundRectSpans(int x1, int y1, int x2, int y2, int a, int b, std::vector<int> &out)
{
    out.clear();
    int width = x2 - x1 + 1, height = y2 - y1 + 1;
    if (a * 2 > width) {
        a = width / 2;
    }
    if (b * 2 > height) {
        b = height / 2;
    }
    for (int y = y1; y <= y2; y++) {
        int inset = 0;
        if (a > 0 && b > 0) {
            int dy = -1;
            if (y < y1 + b) {
                dy = (y1 + b) - y;
            } else if (y > y2 - b) {
                dy = y - (y2 - b);
            }
            if (dy >= 0) {
                int w = halfWidth(a, b, dy);
                inset = a - (w < 0 ? 0 : w);
            }
        }
        out.push_back(x1 + inset);
        out.push_back(x2 - inset);
    }
}

void RA8876::drawRect(uint16_t x1, uint16_t y1, uint16_t width, uint16_t height)
{
    drawRoundRect(x1, y1, width, height, 0);
}

void RA8876::fillRect(uint16_t x1, uint16_t y1, uint16_t width, uint16_t height)
{
    fillRoundRect(x1, y1, width, height, 0);
}

void RA8876::drawRoundRect(uint16_t x1,
                           uint16_t y1,
                           uint16_t width,
                           uint16_t height,
                           uint16_t radius)
{
    int ax = chip(x1 + activeWindowX), ay = chip(y1 + activeWindowY);
    /* uint16_t arithmetic, as the library's x1 + width - 1 */
    int bx = chip(ax + width - 1), by = chip(ay + height - 1);
    HostDrawOp op = {};
    op.kind = radius ? HostDrawOp::RoundRect : HostDrawOp::Rect;
    op.canvas = canvasAddress;
    op.x1 = ax, op.y1 = ay, op.x2 = bx, op.y2 = by, op.x3 = radius, op.y3 = radius;
    op.colour = foregroundColor;
    hook(op);
    if (bx < ax || by < ay) {
        return;
    }
    std::vector<int> spans;
    roundRectSpans(ax, ay, bx, by, radius, radius, spans);
    drawSpans((const Span *)spans.data(), ay, by - ay + 1, false);
}

void RA8876::fillRoundRect(uint16_t x1,
                           uint16_t y1,
                           uint16_t width,
                           uint16_t height,
                           uint16_t radius)
{
    int ax = chip(x1 + activeWindowX), ay = chip(y1 + activeWindowY);
    int bx = chip(ax + width - 1), by = chip(ay + height - 1);
    HostDrawOp op = {};
    op.kind = radius ? HostDrawOp::RoundRect : HostDrawOp::Rect;
    op.fill = true;
    op.canvas = canvasAddress;
    op.x1 = ax, op.y1 = ay, op.x2 = bx, op.y2 = by, op.x3 = radius, op.y3 = radius;
    op.colour = foregroundColor;
    hook(op);
    if (bx < ax || by < ay) {
        return;
    }
    if (radius == 0) {
        for (int y = ay; y <= by; y++) {
            spanFill(y, ax, bx);
        }
        return;
    }
    std::vector<int> spans;
    roundRectSpans(ax, ay, bx, by, radius, radius, spans);
    drawSpans((const Span *)spans.data(), ay, by - ay + 1, true);
}

void RA8876::drawTriangle(uint16_t x1,
                          uint16_t y1,
                          uint16_t x2,
                          uint16_t y2,
                          uint16_t x3,
                          uint16_t y3)
{
    drawLine(x1, y1, x2, y2);
    drawLine(x2, y2, x3, y3);
    drawLine(x3, y3, x1, y1);
}

/* the rows a line passes, into per row extents; the x clamped to just
 * outside left..right, which the fill clips to anyway */
static void edgeExtents(int ax, int ay, int bx, int by, int top, int left, int right,
                        std::vector<int> &l, std::vector<int> &r)
{
    bresenhamRuns(ax, ay, bx, by, [&](int y, int from, int to) {
        int lo = from < to ? from : to, hi = from < to ? to : from;
        lo = lo < left - 1 ? left - 1 : (lo > right + 1 ? right + 1 : lo);
        hi = hi < left - 1 ? left - 1 : (hi > right + 1 ? right + 1 : hi);
        int i = y - top;
        if (lo < l[i]) {
            l[i] = lo;
        }
        if (hi > r[i]) {
            r[i] = hi;
        }
    });
}

void RA8876::fillTriangle(uint16_t x1,
                          uint16_t y1,
                          uint16_t x2,
                          uint16_t y2,
                          uint16_t x3,
                          uint16_t y3)
{
    int px[3] = { chip(x1 + activeWindowX), chip(x2 + activeWindowX), chip(x3 + activeWindowX) };
    int py[3] = { chip(y1 + activeWindowY), chip(y2 + activeWindowY), chip(y3 + activeWindowY) };
    HostDrawOp op = {};
    op.kind = HostDrawOp::Triangle;
    op.fill = true;
    op.canvas = canvasAddress;
    op.x1 = px[0], op.y1 = py[0], op.x2 = px[1], op.y2 = py[1], op.x3 = px[2], op.y3 = py[2];
    op.colour = foregroundColor;
    hook(op);

    int top = py[0], bottom = py[0];
    for (int i = 1; i < 3; i++) {
        top = py[i] < top ? py[i] : top;
        bottom = py[i] > bottom ? py[i] : bottom;
    }
    int rows = bottom - top + 1;
    std::vector<int> l(rows, 1 << 30), r(rows, -(1 << 30));
    int left = activeWindowX, right = activeWindowX + activeWindowWidth - 1;
    edgeExtents(px[0], py[0], px[1], py[1], top, left, right, l, r);
    edgeExtents(px[1], py[1], px[2], py[2], top, left, right, l, r);
    edgeExtents(px[2], py[2], px[0], py[0], top, left, right, l, r);
    for (int i = 0; i < rows; i++) {
        if (l[i] <= r[i]) {
            spanFill(top + i, l[i], r[i]);
        }
    }
}

/* an ellipse, or one quarter of it (segment 0: lower left, 1: upper left,
 * 2: upper right, 3: lower right, datasheet REG[76h] bits 1-0; -1: all) */
static void ellipseSpans(int cx, int cy, int a, int b, int segment, std::vector<int> &out)
{
    out.clear();
    for (int dy = -b; dy <= b; dy++) {
        int w = halfWidth(a, b, dy < 0 ? -dy : dy);
        int left = cx - w, right = cx + w;
        if (w < 0) {
            left = 1, right = 0;
        } else if (segment >= 0) {
            bool lower = dy >= 0, upper = dy <= 0;
            bool keep = (segment == 0 && lower) || (segment == 1 && upper)
                        || (segment == 2 && upper) || (segment == 3 && lower);
            if (!keep) {
                left = 1, right = 0;
            } else if (segment == 0 || segment == 1) {
                right = cx;
            } else {
                left = cx;
            }
        }
        out.push_back(left);
        out.push_back(right);
    }
}

void RA8876::drawCircle(uint16_t x, uint16_t y, uint16_t radius)
{
    drawElipse(x, y, radius, radius);
}

void RA8876::fillCircle(uint16_t x, uint16_t y, uint16_t radius)
{
    fillElipse(x, y, radius, radius);
}

void RA8876::drawElipse(uint16_t x, uint16_t y, uint16_t radius1, uint16_t radius2)
{
    int cx = chip(x + activeWindowX), cy = chip(y + activeWindowY);
    HostDrawOp op = {};
    op.kind = HostDrawOp::Ellipse;
    op.canvas = canvasAddress;
    op.x1 = cx, op.y1 = cy, op.x3 = radius1, op.y3 = radius2;
    op.colour = foregroundColor;
    hook(op);
    std::vector<int> spans;
    ellipseSpans(cx, cy, radius1, radius2, -1, spans);
    drawSpans((const Span *)spans.data(), cy - radius2, 2 * radius2 + 1, false);
}

void RA8876::fillElipse(uint16_t x, uint16_t y, uint16_t radius1, uint16_t radius2)
{
    int cx = chip(x + activeWindowX), cy = chip(y + activeWindowY);
    HostDrawOp op = {};
    op.kind = HostDrawOp::Ellipse;
    op.fill = true;
    op.canvas = canvasAddress;
    op.x1 = cx, op.y1 = cy, op.x3 = radius1, op.y3 = radius2;
    op.colour = foregroundColor;
    hook(op);
    std::vector<int> spans;
    ellipseSpans(cx, cy, radius1, radius2, -1, spans);
    drawSpans((const Span *)spans.data(), cy - radius2, 2 * radius2 + 1, true);
}

/* the library has only the filled curve (DCR1 0xD0 + segment) */
void RA8876::fillCurve(uint16_t x, uint16_t y, uint16_t radius, uint8_t segment)
{
    int cx = chip(x + activeWindowX), cy = chip(y + activeWindowY);
    HostDrawOp op = {};
    op.kind = HostDrawOp::Curve;
    op.fill = true;
    op.canvas = canvasAddress;
    op.x1 = cx, op.y1 = cy, op.x3 = radius, op.y3 = radius;
    op.segment = segment & 3;
    op.colour = foregroundColor;
    hook(op);
    std::vector<int> spans;
    ellipseSpans(cx, cy, radius, radius, segment & 3, spans);
    drawSpans((const Span *)spans.data(), cy - radius, 2 * radius + 1, true);
}

void RA8876::clearScreen(uint32_t color)
{
    setForegroundColor(color);
    fillRect(0, 0, m_width, m_height);
}

/* --- text: the firmware renders its own fonts (TextAtlas); the chip's
 * character generator is not used (checked: no caller of printFixed,
 * write(), writeChar, loadCGRAMFonts or the font selection) --- */

void RA8876::setCursor(uint16_t x, uint16_t y)
{
    cursorX = x;
    cursorY = y;
}

uint16_t RA8876::getCursorX(void)
{
    return cursorX;
}

uint16_t RA8876::getCursorY(void)
{
    return cursorY;
}

void RA8876::loadCGRAMFonts(void)
{
}

void RA8876::setCGRAMAddress(uint32_t address)
{
}

void RA8876::selectInternalFont(enum FontSize size, enum FontEncoding enc)
{
    m_fontSource = RA8876_FONT_SOURCE_INTERNAL;
    m_fontSize = size;
}

void RA8876::selectCGRAMFont(void)
{
}

void RA8876::selectExternalFont(enum ExternalFontFamily family,
                                enum FontSize size,
                                enum FontEncoding enc,
                                FontFlags flags)
{
    m_fontSource = RA8876_FONT_SOURCE_EXT_ROM;
    m_fontSize = size;
    m_fontFlags = flags;
}

uint16_t RA8876::getTextSizeY(void)
{
    return ((m_fontSize + 2) * 8) * m_textScaleY;
}

void RA8876::setTextScale(uint8_t xScale, uint8_t yScale)
{
    m_textScaleX = xScale < 1 ? 1 : (xScale > 4 ? 4 : xScale);
    m_textScaleY = yScale < 1 ? 1 : (yScale > 4 ? 4 : yScale);
}

void RA8876::setTextScale(uint8_t scale)
{
    setTextScale(scale, scale);
}

void RA8876::setTextColor(uint32_t color)
{
    m_textColor = color;
}

void RA8876::setCharacterSpacing(uint8_t numPixels)
{
}

uint8_t RA8876::internalFontEncoding(enum FontEncoding enc)
{
    return 0;
}

void RA8876::printFixed(uint16_t x, uint16_t y, const uint16_t *text, size_t size)
{
}

void RA8876::printProportional(uint16_t x, uint16_t y, const uint16_t *text, size_t size)
{
}

size_t RA8876::write(const uint16_t *buffer, size_t size)
{
    return size;
}

void RA8876::writeChar(uint16_t c)
{
}

/* --- frame buffers and windows --- */

void RA8876::setCanvasAddress(uint32_t address)
{
    canvasAddress = address;
}

uint32_t RA8876::getCanvasAddress(void)
{
    return canvasAddress;
}

void RA8876::setMainWindowControlRegister(void)
{
}

void RA8876::setMainWindowAddress(uint32_t address)
{
    mainWindowAddress = address;
    if (hostFrameCallback) {
        hostFrameCallback(this);
    }
}

void RA8876::setMainWindowOrigin(uint16_t x, uint16_t y)
{
}

void RA8876::setMainWindowWidth(uint16_t width)
{
    mainWindowWidth = width;
}

void RA8876::setActiveWindowPosition(uint16_t x, uint16_t y)
{
    activeWindowX = x;
    activeWindowY = y;
}

void RA8876::setActiveWindowSize(uint16_t width, uint16_t height)
{
    activeWindowWidth = width;
    activeWindowHeight = height;
}

uint16_t RA8876::getActiveWindowX(void)
{
    return activeWindowX;
}

uint16_t RA8876::getActiveWindowY(void)
{
    return activeWindowY;
}

uint16_t RA8876::getActiveWindowWidth(void)
{
    return activeWindowWidth;
}

uint16_t RA8876::getActiveWindowHeight(void)
{
    return activeWindowHeight;
}

/* --- the BTE (16 bpp windows, bteWindowWidth pixels wide) --- */

static inline uint32_t bteAddress(uint32_t base, uint16_t windowWidth, int x, int y)
{
    return base + ((uint32_t)y * windowWidth + (uint32_t)x) * 2;
}

/* the result of ROP rop (datasheet table 13-2) on s0 and s1, bit by bit */
static inline uint16_t applyRop(uint8_t rop, uint16_t s0, uint16_t s1)
{
    uint16_t d = 0;
    if (rop & 0x8) {
        d |= s0 & s1;
    }
    if (rop & 0x4) {
        d |= s0 & ~s1;
    }
    if (rop & 0x2) {
        d |= ~s0 & s1;
    }
    if (rop & 0x1) {
        d |= ~s0 & ~s1;
    }
    return d;
}

/* picture mode opacity: S0 (1 - a) + S1 a, per channel */
static inline uint16_t blendOpacity(uint16_t s0, uint16_t s1, unsigned alpha)
{
    if (alpha >= 32) {
        return s1;
    }
    unsigned r = (((s0 >> 11) & 0x1F) * (32 - alpha) + ((s1 >> 11) & 0x1F) * alpha) / 32;
    unsigned g = (((s0 >> 5) & 0x3F) * (32 - alpha) + ((s1 >> 5) & 0x3F) * alpha) / 32;
    unsigned b = ((s0 & 0x1F) * (32 - alpha) + (s1 & 0x1F) * alpha) / 32;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

void RA8876::bteFill(uint32_t destAddress,
                     uint16_t destX,
                     uint16_t destY,
                     uint16_t destWidth,
                     uint16_t destHeight)
{
    int dx = chip(destX + activeWindowX), dy = chip(destY + activeWindowY);
    HostDrawOp op = {};
    op.kind = HostDrawOp::BteFill;
    op.canvas = destAddress;
    op.x1 = dx, op.y1 = dy, op.x2 = dx + destWidth - 1, op.y2 = dy + destHeight - 1;
    op.colour = foregroundColor;
    hook(op);
    uint8_t *memory = hostMemory();
    for (int y = 0; y < destHeight; y++) {
        uint32_t row = bteAddress(destAddress, bteWindowWidth, dx, dy + y);
        if (dx >= 0 && (uint64_t)row + (uint64_t)destWidth * 2 <= memorySize) {
            uint8_t *p = memory + row;
            for (int x = 0; x < destWidth; x++) {
                *p++ = (uint8_t)foregroundColor;
                *p++ = (uint8_t)(foregroundColor >> 8);
            }
            continue;
        }
        for (int x = 0; x < destWidth; x++) {
            put16(bteAddress(destAddress, bteWindowWidth, dx + x, dy + y), foregroundColor);
        }
    }
}

/* operation: 2 ROP, 5 chroma key, A opacity */
static void bteMemoryCopy(uint8_t operation,
                          uint8_t rop,
                          uint16_t windowWidth,
                          uint32_t s0,
                          int s0x,
                          int s0y,
                          uint32_t s1,
                          int s1x,
                          int s1y,
                          uint32_t d,
                          int dx,
                          int dy,
                          int width,
                          int height,
                          uint16_t key,
                          unsigned alpha)
{
    if (width <= 0 || height <= 0) {
        return;
    }
    uint8_t *memory = RA8876::hostMemory();
    const uint32_t stride = (uint32_t)windowWidth * 2;
    const uint32_t rowBytes = (uint32_t)width * 2;
    /* a rectangle of the window whose every row lies inside the memory */
    auto inside = [&](uint32_t base, int x, int y) {
        if (x < 0 || y < 0) {
            return false;
        }
        uint64_t first = (uint64_t)base + ((uint64_t)y * windowWidth + x) * 2;
        uint64_t last = first + (uint64_t)(height - 1) * stride + rowBytes;
        return last <= memorySize;
    };
    const bool plainCopy = (operation == 0x2) && (rop == 0xC);
    const bool needS1 = (operation == 0xA)
                        || ((operation == 0x2)
                            && !((rop == 0x0) || (rop == 0x3) || (rop == 0xC) || (rop == 0xF)));
    if (inside(s0, s0x, s0y) && inside(d, dx, dy) && (!needS1 || inside(s1, s1x, s1y))) {
        uint8_t *src0 = memory + s0 + ((uint32_t)s0y * windowWidth + s0x) * 2;
        uint8_t *src1 = needS1 ? memory + s1 + ((uint32_t)s1y * windowWidth + s1x) * 2 : nullptr;
        uint8_t *dst = memory + d + ((uint32_t)dy * windowWidth + dx) * 2;
        /* the sources as they were before the copy: rows in the order that
         * reads each before it is overwritten (memmove within a row) */
        const bool upwards = dst > src0 || (src1 && dst > src1);
        if (plainCopy) {
            for (int i = 0; i < height; i++) {
                int y = upwards ? height - 1 - i : i;
                memmove(dst + (size_t)y * stride, src0 + (size_t)y * stride, rowBytes);
            }
            return;
        }
        /* overlapping the destination: through a copy of the sources */
        auto overlaps = [&](const uint8_t *source) {
            return source && source < dst + (size_t)(height - 1) * stride + rowBytes
                   && dst < source + (size_t)(height - 1) * stride + rowBytes;
        };
        std::vector<uint8_t> copy0, copy1;
        if (overlaps(src0) || overlaps(src1)) {
            copy0.resize((size_t)height * rowBytes);
            for (int y = 0; y < height; y++) {
                memcpy(&copy0[(size_t)y * rowBytes], src0 + (size_t)y * stride, rowBytes);
            }
            if (src1) {
                copy1.resize((size_t)height * rowBytes);
                for (int y = 0; y < height; y++) {
                    memcpy(&copy1[(size_t)y * rowBytes], src1 + (size_t)y * stride, rowBytes);
                }
            }
        }
        for (int y = 0; y < height; y++) {
            const uint8_t *a = copy0.empty() ? src0 + (size_t)y * stride : &copy0[(size_t)y * rowBytes];
            const uint8_t *b = !src1 ? nullptr
                               : copy1.empty() ? src1 + (size_t)y * stride
                                               : &copy1[(size_t)y * rowBytes];
            uint8_t *o = dst + (size_t)y * stride;
            for (int x = 0; x < width; x++) {
                uint16_t v = a[2 * x] | (a[2 * x + 1] << 8);
                if (operation == 0x5) {
                    if (v == key) {
                        continue;
                    }
                } else if (operation == 0xA) {
                    v = blendOpacity(v, b[2 * x] | (b[2 * x + 1] << 8), alpha);
                } else {
                    v = applyRop(rop, v, b ? (uint16_t)(b[2 * x] | (b[2 * x + 1] << 8)) : 0);
                }
                o[2 * x] = (uint8_t)v;
                o[2 * x + 1] = (uint8_t)(v >> 8);
            }
        }
        return;
    }
    /* the sources are read before the destination is written: a copy onto
     * an overlapping area gives the source as it was */
    /* the general case, for a rectangle that runs past the memory: the
     * sources read before the destination is written */
    std::vector<uint16_t> a((size_t)width * height), b;
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            a[(size_t)y * width + x] = get16(bteAddress(s0, windowWidth, s0x + x, s0y + y));
        }
    }
    /* (needS1: S1 matters unless the ROP is a function of S0 alone) */
    if (needS1) {
        b.resize((size_t)width * height);
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                b[(size_t)y * width + x] = get16(bteAddress(s1, windowWidth, s1x + x, s1y + y));
            }
        }
    }
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            size_t i = (size_t)y * width + x;
            uint16_t v = a[i];
            if (operation == 0x5) {
                if (v == key) {
                    continue;
                }
            } else if (operation == 0xA) {
                v = blendOpacity(v, b[i], alpha);
            } else {
                v = applyRop(rop, v, needS1 ? b[i] : 0);
            }
            put16(bteAddress(d, windowWidth, dx + x, dy + y), v);
        }
    }
}

void RA8876::bteCopy(uint32_t srcAddress,
                     uint16_t srcX,
                     uint16_t srcY,
                     uint32_t destAddress,
                     uint16_t destX,
                     uint16_t destY,
                     uint16_t width,
                     uint16_t height)
{
    int dx = chip(destX + activeWindowX), dy = chip(destY + activeWindowY);
    HostDrawOp op = {};
    op.kind = HostDrawOp::BteCopy;
    op.canvas = destAddress;
    op.x1 = dx, op.y1 = dy, op.x2 = dx + width - 1, op.y2 = dy + height - 1;
    op.source0 = srcAddress, op.sx = srcX, op.sy = srcY;
    op.segment = 0xC2;
    hook(op);
    bteMemoryCopy(0x2, 0xC, bteWindowWidth, srcAddress, srcX, srcY, 0, 0, 0, destAddress, dx, dy,
                  width, height, 0, 0);
}

void RA8876::bteCopyNoWait(uint32_t srcAddress,
                           uint16_t srcX,
                           uint16_t srcY,
                           uint32_t destAddress,
                           uint16_t destX,
                           uint16_t destY,
                           uint16_t width,
                           uint16_t height)
{
    bteCopy(srcAddress, srcX, srcY, destAddress, destX, destY, width, height);
}

void RA8876::bteCopyChroma(uint32_t srcAddress,
                           uint16_t srcX,
                           uint16_t srcY,
                           uint32_t destAddress,
                           uint16_t destX,
                           uint16_t destY,
                           uint16_t width,
                           uint16_t height)
{
    int dx = chip(destX + activeWindowX), dy = chip(destY + activeWindowY);
    HostDrawOp op = {};
    op.kind = HostDrawOp::BteCopyChroma;
    op.canvas = destAddress;
    op.x1 = dx, op.y1 = dy, op.x2 = dx + width - 1, op.y2 = dy + height - 1;
    op.source0 = srcAddress, op.sx = srcX, op.sy = srcY;
    op.segment = 0xC5;
    op.colour = bteChromaColor;
    hook(op);
    bteMemoryCopy(0x5, 0xC, bteWindowWidth, srcAddress, srcX, srcY, 0, 0, 0, destAddress, dx, dy,
                  width, height, bteChromaColor, 0);
}

void RA8876::bteCopyRop(uint32_t src0Address,
                        uint16_t src0X,
                        uint16_t src0Y,
                        uint32_t src1Address,
                        uint16_t src1X,
                        uint16_t src1Y,
                        uint32_t destAddress,
                        uint16_t destX,
                        uint16_t destY,
                        uint16_t width,
                        uint16_t height,
                        uint8_t rop)
{
    int s1x = chip(src1X + activeWindowX), s1y = chip(src1Y + activeWindowY);
    int dx = chip(destX + activeWindowX), dy = chip(destY + activeWindowY);
    /* the library sets the alpha level to 9 here (REG[B5h]) */
    bteAlpha = 0x09;
    HostDrawOp op = {};
    op.kind = HostDrawOp::BteCopyRop;
    op.canvas = destAddress;
    op.x1 = dx, op.y1 = dy, op.x2 = dx + width - 1, op.y2 = dy + height - 1;
    op.source0 = src0Address, op.sx = src0X, op.sy = src0Y;
    op.source1 = src1Address, op.s1x = s1x, op.s1y = s1y;
    op.segment = rop;
    op.colour = bteChromaColor;
    op.x3 = bteAlpha;
    hook(op);
    uint8_t operation = rop & 0x0F;
    if (operation != 0x2 && operation != 0x5 && operation != 0xA) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            fprintf(stderr, "host: RA8876: BTE operation 0x%02X not emulated\n", rop);
        }
        return;
    }
    bteMemoryCopy(operation, rop >> 4, bteWindowWidth, src0Address, src0X, src0Y, src1Address,
                  s1x, s1y, destAddress, dx, dy, width, height, bteChromaColor, bteAlpha);
}

void RA8876::bteExpansion(uint32_t srcAddress,
                          uint16_t srcX,
                          uint16_t srcY,
                          uint32_t destAddress,
                          uint16_t destX,
                          uint16_t destY,
                          uint16_t width,
                          uint16_t height,
                          uint32_t color)
{
    setForegroundColor(color);
    int dx = chip(destX + activeWindowX), dy = chip(destY + activeWindowY);
    HostDrawOp op = {};
    op.kind = HostDrawOp::BteExpansion;
    op.canvas = destAddress;
    op.x1 = dx, op.y1 = dy, op.x2 = dx + width - 1, op.y2 = dy + height - 1;
    op.source0 = srcAddress, op.sx = srcX, op.sy = srcY;
    op.segment = 0xFF;
    op.colour = foregroundColor;
    hook(op);
    /* S0 at 8 bpp: a row is bteWindowWidth bytes, x is a byte */
    uint8_t *memory = hostMemory();
    for (int y = 0; y < height; y++) {
        uint32_t row = srcAddress + (uint32_t)(srcY + y) * bteWindowWidth + srcX;
        uint32_t out = bteAddress(destAddress, bteWindowWidth, dx, dy + y);
        const bool direct = dx >= 0 && (uint64_t)row + (width + 7) / 8 <= memorySize
                            && (uint64_t)out + (uint64_t)width * 2 <= memorySize;
        for (int x = 0; x < width; x++) {
            uint8_t bits = direct ? memory[row + x / 8] : get8(row + x / 8);
            if (bits & (0x80 >> (x % 8))) {
                if (direct) {
                    memory[out + 2 * x] = (uint8_t)foregroundColor;
                    memory[out + 2 * x + 1] = (uint8_t)(foregroundColor >> 8);
                } else {
                    put16(bteAddress(destAddress, bteWindowWidth, dx + x, dy + y),
                          foregroundColor);
                }
            }
        }
    }
}

void RA8876::setBteChromaColor(uint32_t color)
{
    /* the background colour registers hold 5, 6 and 5 bits at 16 bpp */
    bteChromaColor = (uint16_t)color;
}

/* --- the memory port --- */

void RA8876::setAddress(uint16_t x, uint16_t y)
{
    memoryAddress = ((uint32_t)y << 16) | x;
    portPhase = 0;
}

void RA8876::setAddress(uint32_t address)
{
    memoryAddress = address;
    portPhase = 0;
}

uint16_t RA8876::getAddressX(void)
{
    return memoryAddress & 0xFFFF;
}

uint16_t RA8876::getAddressY(void)
{
    return memoryAddress >> 16;
}

/* a run of bytes through the memory port: written from source, or read
 * into data */
void RA8876::portTransfer(uint8_t *data, const uint8_t *source, size_t length)
{
    uint8_t *memory = hostMemory();
    if (m_memoryMode == LinearBpp8) {
        for (size_t i = 0; i < length; i++, memoryAddress++) {
            if (memoryAddress < memorySize) {
                if (source) {
                    memory[memoryAddress] = source[i];
                } else {
                    data[i] = memory[memoryAddress];
                }
            } else if (!source) {
                data[i] = 0;
            }
        }
        return;
    }
    uint32_t bpp = bppOf(m_memoryMode);
    for (size_t i = 0; i < length; i++) {
        uint32_t x = memoryAddress & 0xFFFF;
        uint32_t y = memoryAddress >> 16;
        uint32_t a = canvasAddress + (y * canvasWidth + x) * bpp + portPhase;
        if (a < memorySize) {
            if (source) {
                memory[a] = source[i];
            } else {
                data[i] = memory[a];
            }
        } else if (!source) {
            data[i] = 0;
        }
        if (++portPhase >= bpp) {
            portPhase = 0;
            x++;
            if (x >= (uint32_t)activeWindowX + activeWindowWidth) {
                x = activeWindowX;
                y++;
            }
            memoryAddress = (y << 16) | (x & 0xFFFF);
        }
    }
}

void RA8876::writeData(uint8_t x)
{
    portTransfer(nullptr, &x, 1);
}

uint8_t RA8876::readData(void)
{
    uint8_t x = 0;
    portTransfer(&x, nullptr, 1);
    return x;
}

uint8_t RA8876::readRAM8(void)
{
    return readData();
}

void RA8876::writeRAM8(uint8_t byte)
{
    writeData(byte);
}

/* 16 and 32 bit values: low byte first, as the library sends them */
uint16_t RA8876::readRAM16(void)
{
    uint8_t buffer[2];
    portTransfer(buffer, nullptr, 2);
    return buffer[0] | (buffer[1] << 8);
}

void RA8876::writeRAM16(uint16_t value)
{
    uint8_t buffer[2] = { (uint8_t)value, (uint8_t)(value >> 8) };
    portTransfer(nullptr, buffer, 2);
}

uint32_t RA8876::readRAM32(void)
{
    uint8_t buffer[4];
    portTransfer(buffer, nullptr, 4);
    return buffer[0] | (buffer[1] << 8) | (buffer[2] << 16) | ((uint32_t)buffer[3] << 24);
}

void RA8876::writeRAM32(uint32_t value)
{
    uint8_t buffer[4] = {
        (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)
    };
    portTransfer(nullptr, buffer, 4);
}

void RA8876::armMemoryWrite(void)
{
}

void RA8876::writeData(const uint8_t *p_src, size_t length)
{
    if (p_src && length) {
        if (!hostDrawHook) {
            hostPreemptPoint();
        } else {
            HostDrawOp op = {};
            op.kind = HostDrawOp::MemoryWrite;
            op.canvas = canvasAddress;
            op.x1 = memoryAddress & 0xFFFF;
            op.y1 = memoryAddress >> 16;
            op.x2 = (int)length;
            op.segment = m_memoryMode;
            op.data = p_src;
            hook(op);
        }
        portTransfer(nullptr, p_src, length);
    }
}

void RA8876::readDataBulk(uint8_t *p_dst, size_t length)
{
    if (p_dst && length) {
        portTransfer(p_dst, nullptr, length);
    }
}

void RA8876::writeRamBulk(const uint8_t *data, size_t length)
{
    writeData(data, length);
}

void RA8876::readRamBulk(uint8_t *data, size_t length)
{
    readDataBulk(data, length);
}

/* --- backlight, registers, state --- */

void RA8876::setBacklight(boolean on)
{
    backlight = on ? 0x1800 : 0;
}

void RA8876::setBacklightbrightness(uint16_t brightness)
{
    backlight = brightness;
}

void RA8876::writeReg(uint8_t reg, uint8_t x)
{
    switch (reg) {
        case RA8876_REG_AW_COLOR:
            /* the memory mode, as setMemoryMode sets it (BitmapPool) */
            if (x & 0x04) {
                m_memoryMode = LinearBpp8;
            } else if ((x & 0x03) == 0) {
                m_memoryMode = Bpp8;
            } else if ((x & 0x03) == 1) {
                m_memoryMode = Bpp16;
            } else {
                m_memoryMode = Bpp24;
            }
            break;
        case RA8876_REG_MRWDP:
            writeData(x);
            break;
        case RA8876_REG_BTE_APB:
            bteAlpha = x & 0x3F;
            break;
        default:
            break;
    }
}

void RA8876::setMemoryMode(MemoryMode mode)
{
    m_memoryMode = mode;
}

void RA8876::saveState(void)
{
    if (!savedState.locked) {
        savedState.locked = true;
        savedState.CURH0 = memoryAddress & 0xFFFF;
        savedState.CURV0 = memoryAddress >> 16;
    }
}

void RA8876::restoreState(void)
{
    if (savedState.locked) {
        memoryAddress = ((uint32_t)savedState.CURV0 << 16) | savedState.CURH0;
        portPhase = 0;
        savedState.locked = false;
    }
}

bool RA8876::isStateLocked(void)
{
    return savedState.locked;
}
