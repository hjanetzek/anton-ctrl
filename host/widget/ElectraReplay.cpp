/*
 * ElectraReplay.cpp - the display list drawn with QPainter (ElectraReplay.h,
 * docs/electra-display-list.md).
 */
#include "ElectraReplay.h"

#include <QFont>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPointF>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <vector>

namespace ElectraReplay
{

namespace
{

enum Opcode : quint16 {
    opSave = 0x01,
    opRestore = 0x02,
    opClipRect = 0x03,
    opSetColour = 0x04,
    opSetTextBackground = 0x05,
    opClear = 0x06,
    opPixel = 0x10,
    opLine = 0x11,
    opRect = 0x12,
    opFillRect = 0x13,
    opRoundRect = 0x14,
    opFillRoundRect = 0x15,
    opTriangle = 0x16,
    opFillTriangle = 0x17,
    opEllipse = 0x1A,
    opFillEllipse = 0x1B,
    opFillCurve = 0x1C,
    opArc = 0x1D,
    opText = 0x20,
    opBitmap = 0x30,
};

const int formatVersion = 1;

/* little-endian reads from a payload, zero past its end */
class Reader
{
public:
    Reader(const uchar *data, quint32 length) : data(data), length(length)
    {
    }

    quint8 u8()
    {
        return at + 1 <= length ? data[at++] : (at = length, 0);
    }
    quint16 u16()
    {
        quint16 lo = u8();
        return lo | (quint16)(u8() << 8);
    }
    quint32 u32()
    {
        quint32 lo = u16();
        return lo | ((quint32)u16() << 16);
    }
    float f32()
    {
        quint32 bits = u32();
        float value;
        std::memcpy(&value, &bits, sizeof value);
        return std::isfinite(value) ? value : 0.0f;
    }
    const uchar *here() const
    {
        return data + at;
    }
    quint32 left() const
    {
        return length - at;
    }
    void skip(quint32 n)
    {
        at = std::min(length, at + n);
    }

private:
    const uchar *data;
    quint32 length;
    quint32 at = 0;
};

/* the vector faces standing for the firmware's (hosthires.h
 * hostHiResFont*): family 1 is Open Sans SemiCondensed on the unit, drawn
 * as Open Sans narrowed */
const char *const families[] = { "Liberation Sans", "Open Sans", "DejaVu Sans Mono", "Open Sans" };
const qreal stretches[] = { 1.0, 0.875, 1.0, 1.0 };

QFont fontFor(int family, int weight, float pixelSize)
{
    static std::map<quint64, QFont> fonts;
    /* held to 1-1024 pixels (a list's size can be anything: lround of a
     * huge one is unspecified, and Qt would rasterise it) */
    const int size = (int)std::lround(std::clamp(pixelSize, 1.0f, 1024.0f));
    const quint64 key = ((quint64)family << 40) | ((quint64)weight << 20) | (quint64)size;
    auto found = fonts.find(key);
    if (found != fonts.end()) {
        return found->second;
    }
    QFont font(QString::fromLatin1(families[family >= 0 && family < 4 ? family : 0]));
    font.setPixelSize(size);
    font.setWeight((QFont::Weight)std::clamp(weight, 1, 1000));
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setKerning(false);
    fonts.emplace(key, font);
    return font;
}

QColor colourOf(quint32 argb, int palette, const QHash<int, QColor> &themes)
{
    auto found = themes.constFind(palette);
    if (found != themes.constEnd()) {
        return found.value();
    }
    return QColor::fromRgba(argb);
}

QPen penOf(const QColor &colour, Qt::PenCapStyle cap = Qt::SquareCap)
{
    QPen pen(colour, 1.0);
    pen.setCapStyle(cap);
    pen.setJoinStyle(Qt::RoundJoin);
    return pen;
}

QPointF centre(float x, float y)
{
    return QPointF(x + 0.5, y + 0.5);
}

void line(QPainter &p, const QColor &colour, float x1, float y1, float x2, float y2)
{
    p.setPen(penOf(colour));
    p.setBrush(Qt::NoBrush);
    p.drawLine(centre(x1, y1), centre(x2, y2));
}

/* the mapping of paint(): logical -> target */
void mapping(const Header &h, const QRectF &target, bool preserveAspect, qreal &sx, qreal &sy,
             qreal &ox, qreal &oy)
{
    sx = target.width() / h.width;
    sy = target.height() / h.height;
    ox = target.x();
    oy = target.y();
    if (preserveAspect) {
        sx = sy = std::min(sx, sy);
        ox += (target.width() - h.width * sx) / 2;
        oy += (target.height() - h.height * sy) / 2;
    }
}

} // namespace

bool readHeader(const QByteArray &data, Header *header)
{
    if (data.size() < 16 || data[0] != 'E' || data[1] != 'D') {
        return false;
    }
    Reader r((const uchar *)data.constData() + 2, 14);
    Header h;
    h.version = r.u8();
    r.u8(); /* the header's length */
    h.width = r.u16();
    h.height = r.u16();
    h.count = r.u32();
    h.flags = r.u16();
    if (h.version < 1 || h.version > formatVersion) {
        return false;
    }
    *header = h;
    return true;
}

QPointF toLogical(const Header &header, const QRectF &target, bool preserveAspect,
                  const QPointF &point)
{
    if (header.width <= 0 || header.height <= 0 || target.isEmpty()) {
        return QPointF();
    }
    qreal sx, sy, ox, oy;
    mapping(header, target, preserveAspect, sx, sy, ox, oy);
    return QPointF((point.x() - ox) / sx, (point.y() - oy) / sy);
}

bool paint(QPainter &p, const QByteArray &data, const QRectF &target,
           const QHash<int, QColor> &palette, bool preserveAspect, Stats *stats)
{
    Header h;
    if (!readHeader(data, &h)) {
        return false;
    }
    Stats counted;
    if (h.width <= 0 || h.height <= 0 || target.isEmpty()) {
        if (stats) {
            *stats = counted;
        }
        return true;
    }
    const uchar *bytes = (const uchar *)data.constData();
    const quint32 size = (quint32)data.size();
    quint32 at = bytes[3] >= 16 ? bytes[3] : 16;

    qreal sx, sy, ox, oy;
    mapping(h, target, preserveAspect, sx, sy, ox, oy);
    p.save();
    p.translate(ox, oy);
    p.scale(sx, sy);
    p.setClipRect(QRectF(0, 0, h.width, h.height), Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    QColor colour(255, 255, 255);
    /* SAVE keeps the clip (the painter's) and the colour (here) */
    std::vector<QColor> saved;

    while (at + 8 <= size) {
        Reader head(bytes + at, 8);
        const quint16 op = head.u16();
        head.u16();
        const quint32 length = head.u32();
        at += 8;
        if (length > size - at) {
            break; /* runs past the end: the rest is not trusted */
        }
        Reader r(bytes + at, length);
        at += length;
        counted.ops++;
        switch (op) {
            case opSetColour: {
                const quint32 argb = r.u32();
                colour = colourOf(argb, r.u8(), palette);
                break;
            }
            case opSetTextBackground:
                /* what the unit's anti-aliasing blends onto: nothing here */
                break;
            case opClear: {
                const quint32 argb = r.u32();
                p.fillRect(QRectF(0, 0, h.width, h.height), colourOf(argb, r.u8(), palette));
                break;
            }
            case opSave:
                p.save();
                saved.push_back(colour);
                break;
            case opRestore:
                if (!saved.empty()) {
                    p.restore();
                    colour = saved.back();
                    saved.pop_back();
                }
                break;
            case opClipRect: {
                const float x = r.f32(), y = r.f32(), w = r.f32(), hh = r.f32();
                p.setClipRect(QRectF(x, y, w, hh), Qt::IntersectClip);
                break;
            }
            case opPixel: {
                const float x = r.f32(), y = r.f32();
                p.fillRect(QRectF(x, y, 1, 1), colour);
                break;
            }
            case opLine: {
                const float x1 = r.f32(), y1 = r.f32(), x2 = r.f32(), y2 = r.f32();
                line(p, colour, x1, y1, x2, y2);
                break;
            }
            case opRect:
            case opFillRect:
            case opRoundRect:
            case opFillRoundRect: {
                const float x = r.f32(), y = r.f32(), w = r.f32(), hh = r.f32();
                const bool round = op == opRoundRect || op == opFillRoundRect;
                const float radius = round ? r.f32() : 0.0f;
                const bool fill = op == opFillRect || op == opFillRoundRect;
                if (w <= 0 || hh <= 0) {
                    break;
                }
                if (radius <= 0) {
                    if (fill) {
                        p.fillRect(QRectF(x, y, w, hh), colour);
                    } else {
                        /* the four edges, a pixel wide, crisp */
                        p.fillRect(QRectF(x, y, w, 1), colour);
                        p.fillRect(QRectF(x, y + hh - 1, w, 1), colour);
                        p.fillRect(QRectF(x, y, 1, hh), colour);
                        p.fillRect(QRectF(x + w - 1, y, 1, hh), colour);
                    }
                    break;
                }
                const QRectF box(x, y, w, hh);
                const qreal most = std::min(w, hh) / 2.0;
                if (fill) {
                    const qreal rr = std::min((qreal)radius + 0.5, most);
                    QPainterPath path;
                    path.addRoundedRect(box, rr, rr);
                    p.fillPath(path, colour);
                } else {
                    const qreal rr = std::min((qreal)radius, most);
                    p.setPen(penOf(colour));
                    p.setBrush(Qt::NoBrush);
                    p.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), rr, rr);
                }
                break;
            }
            case opTriangle:
            case opFillTriangle: {
                float v[6];
                for (float &value : v) {
                    value = r.f32();
                }
                if (op == opTriangle) {
                    line(p, colour, v[0], v[1], v[2], v[3]);
                    line(p, colour, v[2], v[3], v[4], v[5]);
                    line(p, colour, v[4], v[5], v[0], v[1]);
                } else {
                    const QPointF points[3] = { centre(v[0], v[1]), centre(v[2], v[3]),
                                                centre(v[4], v[5]) };
                    p.setPen(penOf(colour));
                    p.setBrush(colour);
                    p.drawPolygon(points, 3);
                }
                break;
            }
            case opEllipse:
            case opFillEllipse: {
                const float cx = r.f32(), cy = r.f32(), rx = r.f32(), ry = r.f32();
                if (op == opEllipse) {
                    p.setPen(penOf(colour, Qt::FlatCap));
                    p.setBrush(Qt::NoBrush);
                    p.drawEllipse(centre(cx, cy), (qreal)rx, (qreal)ry);
                } else {
                    p.setPen(Qt::NoPen);
                    p.setBrush(colour);
                    p.drawEllipse(centre(cx, cy), rx + 0.5, ry + 0.5);
                }
                break;
            }
            case opFillCurve: {
                const float cx = r.f32(), cy = r.f32(), radius = r.f32();
                const int segment = (int)(r.u32() & 3);
                const QPointF c = centre(cx, cy);
                const qreal a = radius + 0.5;
                /* the quarter, its centre row and column included (0 lower
                 * left, 1 upper left, 2 upper right, 3 lower right) */
                const bool left = segment == 0 || segment == 1;
                const bool upper = segment == 1 || segment == 2;
                const qreal x0 = left ? c.x() - a - 1 : c.x() - 0.5;
                const qreal x1 = left ? c.x() + 0.5 : c.x() + a + 1;
                const qreal y0 = upper ? c.y() - a - 1 : c.y() - 0.5;
                const qreal y1 = upper ? c.y() + 0.5 : c.y() + a + 1;
                p.save();
                p.setClipRect(QRectF(x0, y0, x1 - x0, y1 - y0), Qt::IntersectClip);
                p.setPen(Qt::NoPen);
                p.setBrush(colour);
                p.drawEllipse(c, a, a);
                p.restore();
                break;
            }
            case opArc: {
                const float cx = r.f32(), cy = r.f32(), radius = r.f32();
                const float from = r.f32(), to = r.f32();
                const qreal thickness = std::max(1.0f, r.f32());
                if (radius <= 0) {
                    break;
                }
                const qreal inner = std::max(0.0, radius - thickness / 2);
                const qreal outer = radius + thickness / 2;
                const qreal start = std::min(from, to);
                const qreal sweep = std::min((qreal)std::fabs(to - from), (qreal)360.0);
                const qreal mid = (inner + outer) / 2;
                QPen pen(colour, outer - inner);
                pen.setCapStyle(Qt::FlatCap);
                p.setPen(pen);
                p.setBrush(Qt::NoBrush);
                const QRectF box(cx + 0.5 - mid, cy + 0.5 - mid, 2 * mid, 2 * mid);
                /* Qt: degrees counter-clockwise from three o'clock; the
                 * Electra's clockwise from twelve */
                QPainterPath path;
                path.arcMoveTo(box, 90 - start);
                path.arcTo(box, 90 - start, -sweep);
                p.drawPath(path);
                break;
            }
            case opText: {
                const float x = r.f32(), y = r.f32();
                r.f32(); /* the width */
                r.u8();  /* align, face, size, spacing: the pens have them */
                r.u8();
                r.u8();
                r.u8();
                const float baseline = r.f32();
                r.f32(); /* the line height */
                const int family = r.u16();
                const int weight = r.u16();
                const float pixelSize = r.f32();
                r.f32(); /* the text's width */
                const quint32 n = r.u32();
                if ((quint64)n * 5 > r.left()) {
                    break;
                }
                const uchar *pens = r.here();
                const uchar *text = pens + 4 * n;
                const qreal stretch = stretches[family >= 0 && family < 4 ? family : 0];
                p.setFont(fontFor(family, weight, pixelSize));
                p.setPen(colour);
                for (quint32 i = 0; i < n; i++) {
                    const uchar ch = text[i];
                    /* the unit's fonts have 0x20-0x7E; any other byte (each
                     * of a UTF-8 sequence, a control character, DEL) is its
                     * space glyph (TextAtlas::glyphIndex): no ink, and the
                     * pens already advanced by a space */
                    if (ch <= 0x20 || ch > 0x7E) {
                        continue;
                    }
                    Reader pen(pens + 4 * i, 4);
                    p.save();
                    p.translate(x + pen.f32(), y + baseline);
                    if (stretch != 1.0) {
                        p.scale(stretch, 1.0);
                    }
                    p.drawText(QPointF(0, 0), QString(QChar(ch)));
                    p.restore();
                }
                break;
            }
            case opBitmap: {
                const float x = r.f32(), y = r.f32(), w = r.f32(), hh = r.f32();
                const quint32 pw = r.u32(), ph = r.u32(), format = r.u32();
                if (format != 1 || pw == 0 || ph == 0 || pw > 4096 || ph > 4096
                    || (quint64)pw * ph * 4 > r.left()) {
                    break;
                }
                QImage image(pw, ph, QImage::Format_ARGB32);
                const uchar *pixels = r.here();
                for (quint32 row = 0; row < ph; row++) {
                    QRgb *line = (QRgb *)image.scanLine(row);
                    for (quint32 i = 0; i < pw; i++) {
                        Reader px(pixels + 4 * ((quint64)row * pw + i), 4);
                        line[i] = px.u32();
                    }
                }
                p.save();
                p.setRenderHint(QPainter::SmoothPixmapTransform, false);
                p.drawImage(QRectF(x, y, w, hh), image);
                p.restore();
                break;
            }
            default:
                /* an op of a newer format: skipped by its length */
                counted.unknown++;
                break;
        }
    }
    for (size_t i = 0; i < saved.size(); i++) {
        p.restore();
    }
    p.restore();
    if (stats) {
        *stats = counted;
    }
    return true;
}

} // namespace ElectraReplay
