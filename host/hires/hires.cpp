/*
 * hires.cpp - the hi-res display's renderer (hosthires.h, PLAN.md 3.12):
 * shadow canvases at N times the resolution, drawn with QPainter.
 *
 * One QImage per canvas with a shadow (the two frame buffers and
 * FRAME_MASK). Each operation the RA8876 carries out at 1x arrives here
 * first and is drawn again at N x:
 *
 * - the geometry engine's shapes anti-aliased, a 1x pixel being the N x N
 *   square from (N x, N y): fills cover the pixels the 1x shape covers,
 *   outlines and lines are one 1x pixel (N) wide through the pixel
 *   centres; clipped to the active window. On FRAME_MASK without
 *   anti-aliasing: it is copied with a chroma key, and an edge mixed with
 *   the key colour would not be keyed away;
 * - BTE copies as the same copy of the N x rectangles; a source without a
 *   shadow (the toolkit's icons, bitmaps) is scaled from 1x, nearest
 *   neighbour; ROP, chroma key and opacity per pixel as the chip does;
 * - pixels, memory writes and colour expansions as N x N squares of the
 *   1x pixels;
 * - glyphs with a vector font at the firmware's positions: the pen where
 *   the firmware's pen is, the baseline on its baseline, cropped where it
 *   crops (hostshadow.cpp skips the glyphs' own blits).
 *
 * Recorded on the firmware thread, replayed on a render thread (TODO.md
 * R1): each operation the firmware side hands over is turned into a Command
 * - with whatever it needs of the 1x display memory copied at that moment
 * (a source without a shadow, a colour expansion's bits, a memory write's
 * bytes, whether a dim's tint is flat), since the memory changes after it -
 * and queued; the render thread paints the commands in order onto the
 * canvases. Publishing to the window and the hi-res screenshot are commands
 * in the same queue, so they see exactly what was drawn before them; a
 * screenshot waits for its turn (a fence). The firmware never reads the
 * canvases, so nothing else has to wait. If the render thread falls far
 * behind, the queue is replaced by a resync from the 1x canvases.
 */
#include "hosthires.h"
#include "qtfrontend.h"
#include "hiresqt.h"
#include "hostapi.h"

#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <locale.h>
#include <map>
#include <string>
#include <math.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <stdio.h>
#include <string.h>
#include <vector>

static const int screenWidth = 1024, screenHeight = 600;
/* the BTE's windows and the canvas are 1024 pixels wide (RA8876.cpp) */
static const int bteWidth = 1024;

static int s = 0; /* the scale, N */

struct Shadow {
    uint32_t address;
    bool keyed; /* drawn without anti-aliasing */
    bool active; /* set once at the start, read by both threads */
    QImage image; /* the render thread's */
    bool dirty;   /* the render thread's */
};
static Shadow shadows[3];

static Shadow *shadowAt(uint32_t address)
{
    for (Shadow &shadow : shadows) {
        if (shadow.address == address && shadow.active) {
            return &shadow;
        }
    }
    return nullptr;
}

/* a linear address inside a shadowed canvas */
static Shadow *shadowContaining(uint32_t address, int &x, int &y)
{
    for (Shadow &shadow : shadows) {
        uint32_t size = (uint32_t)screenWidth * screenHeight * 2;
        if (shadow.active && address >= shadow.address
            && address < shadow.address + size) {
            uint32_t pixel = (address - shadow.address) / 2;
            x = pixel % screenWidth;
            y = pixel / screenWidth;
            return &shadow;
        }
    }
    return nullptr;
}

static inline QRgb rgbOf(uint32_t c)
{
    unsigned r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, b = c & 0x1F;
    return qRgb((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2));
}

static inline uint16_t memory16(uint32_t address)
{
    if (address + 1 >= 16u * 1024 * 1024) {
        return 0;
    }
    const uint8_t *m = hostDisplayMemory();
    return m[address] | (m[address + 1] << 8);
}

/* the N x rectangle of the 1x pixels x1..x2, y1..y2 */
static QRectF pixels(int x1, int y1, int x2, int y2)
{
    return QRectF(x1 * s, y1 * s, (x2 - x1 + 1) * s, (y2 - y1 + 1) * s);
}

static QPointF centre(int x, int y)
{
    return QPointF((x + 0.5) * s, (y + 0.5) * s);
}

/* a square of N x N in the colour, unclipped */
static inline void block(QImage &image, int x, int y, QRgb colour)
{
    if (x < 0 || y < 0 || x >= screenWidth || y >= screenHeight) {
        return;
    }
    for (int j = 0; j < s; j++) {
        QRgb *row = (QRgb *)image.scanLine(y * s + j) + x * s;
        for (int i = 0; i < s; i++) {
            row[i] = colour;
        }
    }
}

static void clipTo(QPainter &p, const HostHiResOp &o)
{
    p.setClipRect(QRect(o.clipX * s, o.clipY * s, o.clipW * s, o.clipH * s));
}

/* --- the geometry engine --- */

static void shape(Shadow &shadow, const HostHiResOp &o)
{
    QRgb colour = rgbOf(o.colour);
    if (o.kind == hostHiResPixel) {
        int x = o.x1, y = o.y1;
        if (x >= o.clipX && y >= o.clipY && x < o.clipX + o.clipW && y < o.clipY + o.clipH) {
            block(shadow.image, x, y, colour);
        }
        return;
    }
    QPainter p(&shadow.image);
    p.setRenderHint(QPainter::Antialiasing, !shadow.keyed);
    clipTo(p, o);
    QPen pen(QColor(colour), s);
    pen.setCapStyle(Qt::SquareCap);
    pen.setJoinStyle(Qt::RoundJoin);
    switch (o.kind) {
        case hostHiResLine:
            p.setPen(pen);
            p.drawLine(centre(o.x1, o.y1), centre(o.x2, o.y2));
            break;
        case hostHiResRect:
            if (o.x2 < o.x1 || o.y2 < o.y1) {
                break;
            }
            if (o.fill) {
                p.fillRect(pixels(o.x1, o.y1, o.x2, o.y2), QColor(colour));
            } else {
                /* the four edges, one pixel wide, crisp */
                p.fillRect(pixels(o.x1, o.y1, o.x2, o.y1), QColor(colour));
                p.fillRect(pixels(o.x1, o.y2, o.x2, o.y2), QColor(colour));
                p.fillRect(pixels(o.x1, o.y1, o.x1, o.y2), QColor(colour));
                p.fillRect(pixels(o.x2, o.y1, o.x2, o.y2), QColor(colour));
            }
            break;
        case hostHiResRoundRect: {
            if (o.x2 < o.x1 || o.y2 < o.y1) {
                break;
            }
            QRectF r = pixels(o.x1, o.y1, o.x2, o.y2);
            double maxRadius = fmin(r.width(), r.height()) / 2;
            if (o.fill) {
                double radius = fmin((o.x3 + 0.5) * s, maxRadius);
                QPainterPath path;
                path.addRoundedRect(r, radius, radius);
                p.fillPath(path, QColor(colour));
            } else {
                double radius = fmin(o.x3 * s, maxRadius);
                p.setPen(pen);
                p.drawRoundedRect(r.adjusted(s / 2.0, s / 2.0, -s / 2.0, -s / 2.0), radius, radius);
            }
            break;
        }
        case hostHiResTriangle: {
            QPointF points[3] = { centre(o.x1, o.y1), centre(o.x2, o.y2), centre(o.x3, o.y3) };
            /* the filled 1x triangle covers its edges' pixels: the polygon
             * through the centres and an outline of a pixel */
            p.setPen(pen);
            p.setBrush(QColor(colour));
            if (!o.fill) {
                p.setBrush(Qt::NoBrush);
            }
            p.drawPolygon(points, 3);
            break;
        }
        case hostHiResEllipse:
        case hostHiResCurve: {
            QPointF c = centre(o.x1, o.y1);
            if (o.fill) {
                double a = (o.x3 + 0.5) * s, b = (o.y3 + 0.5) * s;
                if (o.kind == hostHiResCurve) {
                    /* the quarter, the centre row and column included
                     * (0 lower left, 1 upper left, 2 upper right, 3 lower
                     * right) */
                    bool left = o.segment == 0 || o.segment == 1;
                    bool upper = o.segment == 1 || o.segment == 2;
                    double x0 = left ? c.x() - a - s : c.x() - s / 2.0;
                    double x1 = left ? c.x() + s / 2.0 : c.x() + a + s;
                    double y0 = upper ? c.y() - b - s : c.y() - s / 2.0;
                    double y1 = upper ? c.y() + s / 2.0 : c.y() + b + s;
                    p.setClipRect(QRectF(x0, y0, x1 - x0, y1 - y0), Qt::IntersectClip);
                }
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(colour));
                p.drawEllipse(c, a, b);
            } else {
                QPen thin = pen;
                thin.setCapStyle(Qt::FlatCap);
                p.setPen(thin);
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(c, (double)o.x3 * s, (double)o.y3 * s);
            }
            break;
        }
        default:
            break;
    }
}

/* --- the BTE --- */

/* the 1x picture of a source rectangle without a shadow, taken when the
 * operation is recorded */
static QImage snapshot(uint32_t address, int x, int y, int width, int height)
{
    QImage small(width, height, QImage::Format_RGB32);
    for (int j = 0; j < height; j++) {
        QRgb *row = (QRgb *)small.scanLine(j);
        for (int i = 0; i < width; i++) {
            row[i] = rgbOf(memory16(address + ((uint32_t)(y + j) * bteWidth + (x + i)) * 2));
        }
    }
    return small;
}

/* Scale2x (EPX) once: each pixel as four, a corner taking a neighbour's
 * colour where two neighbours agree and the other two do not - a staircase
 * becomes a finer one and a diagonal stays a diagonal, with no colour that
 * was not there */
static QImage scale2x(const QImage &in)
{
    const int w = in.width(), h = in.height();
    QImage out(w * 2, h * 2, in.format());
    for (int y = 0; y < h; y++) {
        const QRgb *row = (const QRgb *)in.constScanLine(y);
        const QRgb *up = (const QRgb *)in.constScanLine(y > 0 ? y - 1 : y);
        const QRgb *down = (const QRgb *)in.constScanLine(y < h - 1 ? y + 1 : y);
        QRgb *o0 = (QRgb *)out.scanLine(2 * y);
        QRgb *o1 = (QRgb *)out.scanLine(2 * y + 1);
        for (int x = 0; x < w; x++) {
            QRgb p = row[x], a = up[x], d = down[x];
            QRgb c = row[x > 0 ? x - 1 : x], b = row[x < w - 1 ? x + 1 : x];
            o0[2 * x] = (c == a && c != d && a != b) ? a : p;
            o0[2 * x + 1] = (a == b && a != c && b != d) ? b : p;
            o1[2 * x] = (d == c && d != b && c != a) ? c : p;
            o1[2 * x + 1] = (b == d && b != a && d != c) ? d : p;
        }
    }
    return out;
}

/* a 1x picture without a shadow (an icon, a bitmap) at N x: Scale2x until
 * it is at least that large, then smoothly down to N x - neither the
 * blocks of a nearest-neighbour scale nor the blur of a bilinear one */
static QImage smoothUp(const QImage &small)
{
    if (s <= 1 || small.isNull()) {
        return small;
    }
    QImage big = small;
    int factor = 1;
    while (factor < s) {
        big = scale2x(big);
        factor *= 2;
    }
    if (factor == s) {
        return big;
    }
    return big.scaled(small.width() * s, small.height() * s, Qt::IgnoreAspectRatio,
                      Qt::SmoothTransformation);
}

/* the N x picture of a source rectangle: the shadow's, or the snapshot of
 * the 1x memory scaled - smoothly for a plain copy, block by block where
 * every pixel's exact colour counts (a chroma key, a ROP) */
static QImage source(uint32_t address, int x, int y, int width, int height, const QImage &small,
                     bool smooth = false)
{
    if (Shadow *shadow = shadowAt(address)) {
        return shadow->image.copy(x * s, y * s, width * s, height * s);
    }
    if (smooth) {
        return smoothUp(small).convertToFormat(QImage::Format_RGB32);
    }
    return small.scaled(width * s, height * s, Qt::IgnoreAspectRatio, Qt::FastTransformation);
}

/* what replaying an operation needs of the 1x memory, copied when it is
 * recorded */
struct Taken {
    QImage source0, source1;   /* sources without a shadow, 1x */
    std::vector<uint8_t> bytes; /* a memory write's bytes, an expansion's bits */
    bool flatDim = false;      /* a dim whose tint is one colour */
    uint16_t tint = 0;
};

static inline QRgb rop(int code, QRgb s0, QRgb s1)
{
    uint32_t d = 0;
    if (code & 0x8) {
        d |= s0 & s1;
    }
    if (code & 0x4) {
        d |= s0 & ~s1;
    }
    if (code & 0x2) {
        d |= ~s0 & s1;
    }
    if (code & 0x1) {
        d |= ~s0 & ~s1;
    }
    return 0xFF000000u | (d & 0xFFFFFF);
}

static inline QRgb blend(QRgb s0, QRgb s1, int alpha)
{
    if (alpha >= 32) {
        return s1;
    }
    return qRgb((qRed(s0) * (32 - alpha) + qRed(s1) * alpha) / 32,
                (qGreen(s0) * (32 - alpha) + qGreen(s1) * alpha) / 32,
                (qBlue(s0) * (32 - alpha) + qBlue(s1) * alpha) / 32);
}

static int bteOperation(const HostHiResOp &o, int &code)
{
    int operation = 0x2;
    code = 0xC;
    if (o.kind == hostHiResBteCopyRop) {
        operation = o.segment & 0x0F;
        code = (o.segment >> 4) & 0x0F;
    }
    return operation;
}

static bool isDim(const HostHiResOp &o)
{
    int code;
    return o.kind == hostHiResBteCopyRop && bteOperation(o, code) == 0xA
           && o.source1 == o.canvas && o.s1x == o.x1 && o.s1y == o.y1;
}

static bool needsS1(const HostHiResOp &o)
{
    int code;
    int operation = bteOperation(o, code);
    if (o.kind == hostHiResBteCopyChroma) {
        return false;
    }
    return operation == 0xA
           || (operation == 0x2 && !(code == 0x0 || code == 0x3 || code == 0xC || code == 0xF));
}

/* firmware thread: what a BTE operation will need of the 1x memory */
static void takeForBte(const HostHiResOp &o, Taken &taken)
{
    int width = o.x2 - o.x1 + 1, height = o.y2 - o.y1 + 1;
    if (width <= 0 || height <= 0 || o.kind == hostHiResBteFill) {
        return;
    }
    if (o.kind == hostHiResBteExpansion) {
        const uint8_t *m = hostDisplayMemory();
        int stride = (width + 7) / 8;
        taken.bytes.resize((size_t)stride * height);
        for (int y = 0; y < height; y++) {
            uint32_t row = o.source0 + (uint32_t)(o.sy + y) * bteWidth + o.sx;
            for (int b = 0; b < stride; b++) {
                uint32_t a = row + b;
                taken.bytes[(size_t)y * stride + b] = a < 16u * 1024 * 1024 ? m[a] : 0;
            }
        }
        return;
    }
    if (isDim(o)) {
        uint32_t first = 0;
        bool flat = true;
        for (int y = 0; y < height && flat; y++) {
            for (int x = 0; x < width; x++) {
                uint16_t v = memory16(o.source0 + ((uint32_t)(o.sy + y) * bteWidth + (o.sx + x)) * 2);
                if (x == 0 && y == 0) {
                    first = v;
                } else if (v != first) {
                    flat = false;
                    break;
                }
            }
        }
        if (flat) {
            taken.flatDim = true;
            taken.tint = (uint16_t)first;
            return;
        }
    }
    if (!shadowAt(o.source0)) {
        taken.source0 = snapshot(o.source0, o.sx, o.sy, width, height);
    }
    if (needsS1(o) && !shadowAt(o.source1)) {
        taken.source1 = snapshot(o.source1, o.s1x, o.s1y, width, height);
    }
}

static void bte(Shadow &shadow, const HostHiResOp &o, const Taken &taken)
{
    int width = o.x2 - o.x1 + 1, height = o.y2 - o.y1 + 1;
    if (width <= 0 || height <= 0) {
        return;
    }
    QRect target(o.x1 * s, o.y1 * s, width * s, height * s);
    QImage &image = shadow.image;
    if (o.kind == hostHiResBteFill) {
        QPainter p(&image);
        p.fillRect(target, QColor(rgbOf(o.colour)));
        return;
    }
    if (o.kind == hostHiResBteExpansion) {
        /* S0: a bit a pixel, a byte per eight (taken when recorded) */
        int stride = (width + 7) / 8;
        if (taken.bytes.size() < (size_t)stride * height) {
            return;
        }
        QRgb colour = rgbOf(o.colour);
        if (!shadow.keyed) {
            /* a bitmap or an icon: its shape at N x (smoothUp), drawn as a
             * coverage mask in the colour, so its edges are anti-aliased
             * onto what is under it as the shapes' are */
            QImage mask(width, height, QImage::Format_ARGB32);
            for (int y = 0; y < height; y++) {
                const uint8_t *row = &taken.bytes[(size_t)y * stride];
                QRgb *m = (QRgb *)mask.scanLine(y);
                for (int x = 0; x < width; x++) {
                    m[x] = (row[x / 8] & (0x80 >> (x % 8))) ? 0xFFFFFFFFu : 0x00000000u;
                }
            }
            QImage big = smoothUp(mask);
            QImage tinted(big.size(), QImage::Format_ARGB32_Premultiplied);
            for (int y = 0; y < big.height(); y++) {
                const QRgb *m = (const QRgb *)big.constScanLine(y);
                QRgb *t = (QRgb *)tinted.scanLine(y);
                for (int x = 0; x < big.width(); x++) {
                    int alpha = qAlpha(m[x]);
                    t[x] = qPremultiply(qRgba(qRed(colour), qGreen(colour), qBlue(colour), alpha));
                }
            }
            QPainter p(&image);
            p.drawImage(target.topLeft(), tinted);
            return;
        }
        for (int y = 0; y < height; y++) {
            const uint8_t *row = &taken.bytes[(size_t)y * stride];
            for (int x = 0; x < width; x++) {
                if (row[x / 8] & (0x80 >> (x % 8))) {
                    block(image, o.x1 + x, o.y1 + y, colour);
                }
            }
        }
        return;
    }
    int code;
    int operation = bteOperation(o, code);
    /* the dim (BitmapTools::dim): opacity with S0 one flat colour (checked
     * at 1x when recorded) onto S1 = the destination, in place - a
     * translucent fill, which QPainter does fast */
    if (taken.flatDim) {
        int alpha = o.x3 >= 32 ? 32 : o.x3;
        QColor tint(rgbOf(taken.tint));
        tint.setAlpha((32 - alpha) * 255 / 32);
        QPainter p(&image);
        p.fillRect(target, tint);
        return;
    }
    if (o.kind == hostHiResBteCopyChroma) {
        operation = 0x5;
    }
    QImage a = source(o.source0, o.sx, o.sy, width, height, taken.source0,
                      operation == 0x2 && code == 0xC && !shadow.keyed);
    if (operation == 0x2 && code == 0xC) {
        QPainter p(&image);
        p.setCompositionMode(QPainter::CompositionMode_Source);
        p.drawImage(target.topLeft(), a);
        return;
    }
    bool needS1 = operation == 0xA
                  || (operation == 0x2 && !(code == 0x0 || code == 0x3 || code == 0xC || code == 0xF));
    QImage b;
    if (needS1) {
        b = source(o.source1, o.s1x, o.s1y, width, height, taken.source1);
    }
    QRgb key = rgbOf(o.colour);
    int w = width * s, h = height * s;
    for (int y = 0; y < h; y++) {
        int ty = target.y() + y;
        if (ty < 0 || ty >= image.height()) {
            continue;
        }
        const QRgb *sa = (const QRgb *)a.constScanLine(y);
        const QRgb *sb = needS1 ? (const QRgb *)b.constScanLine(y) : nullptr;
        QRgb *d = (QRgb *)image.scanLine(ty);
        for (int x = 0; x < w; x++) {
            int tx = target.x() + x;
            if (tx < 0 || tx >= image.width()) {
                continue;
            }
            QRgb v = sa[x] | 0xFF000000u;
            if (operation == 0x5) {
                if (v == key) {
                    continue;
                }
            } else if (operation == 0xA) {
                v = blend(v, sb[x], o.x3);
            } else if (operation == 0x2) {
                v = rop(code, v, sb ? sb[x] : 0);
            } else {
                continue;
            }
            d[tx] = v;
        }
    }
}

/* --- the memory port: 16 bpp pixels as squares --- */

static void memoryWrite(const HostHiResOp &o, const std::vector<uint8_t> &data)
{
    if (data.size() < 2) {
        return;
    }
    if (o.memoryMode == 0) {
        uint32_t address = ((uint32_t)o.y1 << 16) | (uint32_t)o.x1;
        for (size_t i = 0; i + 1 < data.size(); i += 2) {
            int x, y;
            if (Shadow *shadow = shadowContaining(address + i, x, y)) {
                if (((address + i - shadow->address) & 1) == 0) {
                    block(shadow->image, x, y, rgbOf(data[i] | (data[i + 1] << 8)));
                    shadow->dirty = true;
                }
            }
        }
        return;
    }
    Shadow *shadow = shadowAt(o.canvas);
    if (!shadow || o.memoryMode != 2) {
        return;
    }
    shadow->dirty = true;
    int x = o.x1, y = o.y1;
    for (size_t i = 0; i + 1 < data.size(); i += 2) {
        block(shadow->image, x, y, rgbOf(data[i] | (data[i + 1] << 8)));
        if (++x >= o.clipX + o.clipW) {
            x = o.clipX;
            y++;
        }
    }
}

static void replayOp(const HostHiResOp &o, const Taken &taken)
{
    if (o.kind == hostHiResMemoryWrite) {
        memoryWrite(o, taken.bytes);
        return;
    }
    Shadow *shadow = shadowAt(o.canvas);
    if (!shadow) {
        return;
    }
    shadow->dirty = true;
    if (o.kind >= hostHiResBteFill) {
        bte(*shadow, o, taken);
    } else {
        shape(*shadow, o);
    }
}

/* --- text --- */

static QFont fontFor(int family, int weight, int pixelSize)
{
    static std::map<int, QFont> fonts;
    int key = (family << 24) | (weight << 12) | pixelSize;
    auto found = fonts.find(key);
    if (found != fonts.end()) {
        return found->second;
    }
    static const char *const families[] = { "Liberation Sans", "Open Sans", "DejaVu Sans Mono",
                                            "Open Sans" };
    QFont font(families[family < 0 || family > 3 ? 0 : family]);
    font.setPixelSize(pixelSize * s);
    font.setWeight((QFont::Weight)weight);
    /* Open Sans SemiCondensed (87.5) at 550 on the unit: the static faces
     * here are Regular, SemiBold and a Condensed (75) set, so SemiBold at
     * the normal width, narrowed when drawn (onGlyph) */
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setKerning(false);
    fonts[key] = font;
    return font;
}

static void replayGlyph(const HostHiResGlyph &g)
{
    Shadow *shadow = shadowAt(g.canvas);
    if (!shadow) {
        return;
    }
    shadow->dirty = true;
    QPainter p(&shadow->image);
    p.setRenderHint(QPainter::Antialiasing, !shadow->keyed);
    p.setRenderHint(QPainter::TextAntialiasing, !shadow->keyed);
    p.setClipRect(QRect(g.clipX * s, g.clipY * s, g.clipW * s, g.clipH * s));
    if (g.cropW >= 0) {
        p.setClipRect(QRect(g.inkX * s, 0, g.cropW * s, screenHeight * s), Qt::IntersectClip);
    }
    p.setFont(fontFor(g.family, g.weight, g.pixelSize));
    p.setPen(QColor(rgbOf(g.colour)));
    p.translate(g.penX * s, g.baseline * s);
    if (g.family == hostHiResFontOpenSans) {
        p.scale(0.875, 1.0);
    }
    p.drawText(QPointF(0, 0), QString(QChar(g.character)));
}

/* --- a component's own drawing (HiResGraphics) --- */

static void replayShape(const HostHiResShape &o)
{
    Shadow *shadow = shadowAt(o.canvas);
    if (!shadow) {
        return;
    }
    shadow->dirty = true;
    QPainter p(&shadow->image);
    p.setRenderHint(QPainter::Antialiasing, !shadow->keyed);
    p.setClipRect(QRect(o.clipX * s, o.clipY * s, o.clipW * s, o.clipH * s));
    p.scale(s, s);
    QColor colour(rgbOf(o.colour));
    switch (o.kind) {
        case hostHiResShapeFillRect:
            p.fillRect(QRectF(o.x, o.y, o.w, o.h), colour);
            break;
        case hostHiResShapeFillRoundRect: {
            QPainterPath path;
            double r = fmin(o.radius, fmin(o.w, o.h) / 2);
            path.addRoundedRect(QRectF(o.x, o.y, o.w, o.h), r, r);
            p.fillPath(path, colour);
            break;
        }
        case hostHiResShapeStrokeRoundRect: {
            QPen pen(colour, o.lineWidth);
            p.setPen(pen);
            double inset = o.lineWidth / 2;
            QRectF r(o.x + inset, o.y + inset, o.w - o.lineWidth, o.h - o.lineWidth);
            p.drawRoundedRect(r, o.radius, o.radius);
            break;
        }
        case hostHiResShapeLine: {
            QPen pen(colour, o.lineWidth);
            pen.setCapStyle(Qt::FlatCap);
            p.setPen(pen);
            p.drawLine(QPointF(o.x, o.y), QPointF(o.w, o.h));
            break;
        }
        case hostHiResShapeFillEllipse:
            p.setPen(Qt::NoPen);
            p.setBrush(colour);
            p.drawEllipse(QPointF(o.x, o.y), o.w, o.h);
            break;
        case hostHiResShapeStrokeArc: {
            QPen pen(colour, o.lineWidth);
            pen.setCapStyle(Qt::FlatCap);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            QRectF box(o.x - o.radius, o.y - o.radius, 2 * o.radius, 2 * o.radius);
            /* Qt: degrees, counter-clockwise with y up; the firmware's
             * angles grow clockwise with y down */
            double start = -o.a0 * 180 / M_PI, span = -(o.a1 - o.a0) * 180 / M_PI;
            QPainterPath path;
            path.arcMoveTo(box, start);
            path.arcTo(box, start, span);
            p.drawPath(path);
            break;
        }
        default:
            break;
    }
}

/* --- the queue between the firmware thread and the render thread --- */

struct Fence {
    std::mutex lock;
    std::condition_variable done;
    bool finished = false;
    bool ok = false;
    std::string file; /* a screenshot to write, or "" */
};

struct Command {
    enum Kind : uint8_t { op, glyph, shape, publish, fence, resync, stop } kind;
    HostHiResOp o;
    HostHiResGlyph g;
    HostHiResShape sh;
    Taken taken;
    uint32_t address = 0;           /* publish: the panel's */
    std::shared_ptr<Fence> barrier; /* fence */
    QImage canvases[3];             /* resync: the 1x canvases */
};

static std::mutex queueLock;
static std::condition_variable queueReady;
static std::deque<Command> queue;
static std::thread renderThread;
static bool rendering = false;
static uint64_t resyncs = 0;
/* more than this many waiting, and the render thread is so far behind that
 * the queue is replaced by a resync from the 1x canvases */
static const size_t maxQueued = 400000;

static std::mutex publishLock;
static QImage published;
static uint64_t publishedGeneration = 0;
static uint32_t publishedAddress = 0xFFFFFFFF;

static void enqueue(Command &&command)
{
    std::lock_guard<std::mutex> guard(queueLock);
    if (!rendering) {
        return;
    }
    if (queue.size() >= maxQueued && command.kind != Command::fence
        && command.kind != Command::stop) {
        /* fences and screenshots waiting in the queue are kept */
        std::deque<Command> kept;
        for (Command &c : queue) {
            if (c.kind == Command::fence) {
                kept.push_back(std::move(c));
            }
        }
        queue.swap(kept);
        Command resync;
        resync.kind = Command::resync;
        for (int i = 0; i < 3; i++) {
            resync.canvases[i] = snapshot(shadows[i].address, 0, 0, screenWidth, screenHeight);
        }
        queue.push_back(std::move(resync));
        resyncs++;
    }
    bool wasEmpty = queue.empty();
    queue.push_back(std::move(command));
    if (wasEmpty) {
        queueReady.notify_one();
    }
}

static std::atomic<void (*)(void)> publishCallback{ nullptr };

void hiresSetPublishCallback(void (*callback)(void))
{
    publishCallback = callback;
}

static void publishFrom(uint32_t address)
{
    Shadow *shadow = shadowAt(address);
    if (!shadow || (!shadow->dirty && address == publishedAddress)) {
        return;
    }
    shadow->dirty = false;
    {
        std::lock_guard<std::mutex> guard(publishLock);
        /* drawn on, but to the same pixels (a value repainted unchanged, a
         * blink back): no new frame for the window to upload */
        if (address == publishedAddress && !published.isNull() && published == shadow->image) {
            return;
        }
        /* implicitly shared: the copy happens when the render thread next
         * draws on it */
        published = shadow->image;
        publishedAddress = address;
        publishedGeneration++;
    }
    if (auto callback = publishCallback.load()) {
        callback();
    }
}

static void renderLoop(void)
{
    HostHeapUncounted host;
    std::deque<Command> batch;
    for (;;) {
        {
            std::unique_lock<std::mutex> guard(queueLock);
            queueReady.wait(guard, [] { return !queue.empty(); });
            batch.swap(queue);
        }
        for (Command &c : batch) {
            switch (c.kind) {
                case Command::op:
                    replayOp(c.o, c.taken);
                    break;
                case Command::glyph:
                    replayGlyph(c.g);
                    break;
                case Command::shape:
                    replayShape(c.sh);
                    break;
                case Command::publish:
                    publishFrom(c.address);
                    break;
                case Command::resync:
                    for (int i = 0; i < 3; i++) {
                        shadows[i].image = c.canvases[i].scaled(
                            screenWidth * s, screenHeight * s, Qt::IgnoreAspectRatio,
                            Qt::FastTransformation);
                        shadows[i].dirty = true;
                    }
                    break;
                case Command::fence: {
                    bool ok = true;
                    if (!c.barrier->file.empty()) {
                        Shadow *shadow = shadowAt(c.address);
                        ok = shadow && shadow->image.convertToFormat(QImage::Format_RGB888)
                                           .save(QString::fromStdString(c.barrier->file), "PNG");
                    }
                    std::lock_guard<std::mutex> guard(c.barrier->lock);
                    c.barrier->ok = ok;
                    c.barrier->finished = true;
                    c.barrier->done.notify_all();
                    break;
                }
                case Command::stop:
                    return;
            }
        }
        batch.clear();
    }
}

/* the firmware side's calls (hostshadow.cpp), on the firmware thread */

static void onOp(const HostHiResOp *op)
{
    Command c;
    c.kind = Command::op;
    c.o = *op;
    if (op->kind == hostHiResMemoryWrite) {
        if (op->data && op->length > 0) {
            c.taken.bytes.assign(op->data, op->data + op->length);
        }
    } else if (op->kind >= hostHiResBteFill) {
        if (!shadowAt(op->canvas)) {
            return;
        }
        takeForBte(*op, c.taken);
    } else if (!shadowAt(op->canvas)) {
        return;
    }
    c.o.data = nullptr;
    enqueue(std::move(c));
}

static void onGlyph(const HostHiResGlyph *glyph)
{
    if (!shadowAt(glyph->canvas)) {
        return;
    }
    Command c;
    c.kind = Command::glyph;
    c.g = *glyph;
    enqueue(std::move(c));
}

static void onShape(const HostHiResShape *shape)
{
    if (!shadowAt(shape->canvas)) {
        return;
    }
    Command c;
    c.kind = Command::shape;
    c.sh = *shape;
    enqueue(std::move(c));
}

/* --- the interface --- */

static const HostHiResSink sink = { onOp, onGlyph, onShape };

bool hiresStart(int scale, int argc, char **argv)
{
    if (scale < 1 || scale > 4) {
        return false;
    }
    HostHeapUncounted host;
    s = scale;
    /* the fonts need an application: main() makes the one there is
     * (host/qt/qtapp.cpp); an offscreen one if it has not */
    if (!hostQtApplication(argc, argv, true)) {
        return false;
    }
    uint32_t addresses[3];
    hostHiResCanvases(addresses);
    for (int i = 0; i < 3; i++) {
        shadows[i].address = addresses[i];
        shadows[i].keyed = i == 2;
        shadows[i].image = QImage(screenWidth * s, screenHeight * s, QImage::Format_RGB32);
        shadows[i].image.fill(Qt::black);
        shadows[i].dirty = true;
        shadows[i].active = true;
    }
    rendering = true;
    renderThread = std::thread(renderLoop);
    hostHiResInstall(&sink);
    fprintf(stderr, "host: hi-res display at %dx (%dx%d), rendered on its own thread\n", s,
            screenWidth * s, screenHeight * s);
    return true;
}

void hiresStop(void)
{
    if (!renderThread.joinable()) {
        return;
    }
    hostHiResInstall(nullptr);
    {
        std::lock_guard<std::mutex> guard(queueLock);
        Command c;
        c.kind = Command::stop;
        queue.push_back(std::move(c));
        queueReady.notify_one();
    }
    renderThread.join();
    std::lock_guard<std::mutex> guard(queueLock);
    rendering = false;
    queue.clear();
}

int hiresScale(void)
{
    return s;
}

void hiresPublish(void)
{
    HostHeapUncounted host;
    Command c;
    c.kind = Command::publish;
    c.address = hostPanelAddress();
    enqueue(std::move(c));
}

bool hiresFetch(uint32_t *pixels, uint64_t *generation)
{
    HostHeapUncounted host;
    std::lock_guard<std::mutex> guard(publishLock);
    if (published.isNull() || publishedGeneration == *generation) {
        return false;
    }
    memcpy(pixels, published.constBits(), (size_t)published.sizeInBytes());
    *generation = publishedGeneration;
    return true;
}

QImage hiresFetchImage(uint64_t *generation)
{
    HostHeapUncounted host;
    std::lock_guard<std::mutex> guard(publishLock);
    if (published.isNull() || publishedGeneration == *generation) {
        return QImage();
    }
    *generation = publishedGeneration;
    return published;
}

/* waits until the render thread has replayed everything recorded before,
 * then writes the canvas the panel shows */
bool hiresScreenshot(const char *file)
{
    HostHeapUncounted host;
    if (!shadowAt(hostPanelAddress())) {
        return false;
    }
    auto barrier = std::make_shared<Fence>();
    barrier->file = file;
    Command c;
    c.kind = Command::fence;
    c.address = hostPanelAddress();
    c.barrier = barrier;
    enqueue(std::move(c));
    std::unique_lock<std::mutex> guard(barrier->lock);
    if (!barrier->done.wait_for(guard, std::chrono::seconds(30),
                                [&] { return barrier->finished; })) {
        return false;
    }
    return barrier->ok;
}

uint64_t hiresResyncs(void)
{
    std::lock_guard<std::mutex> guard(queueLock);
    return resyncs;
}
