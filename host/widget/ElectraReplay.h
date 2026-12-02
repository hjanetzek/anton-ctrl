/*
 * ElectraReplay.h - a Lua widget's display list (docs/electra-display-list.md)
 * drawn with QPainter: the ElectraWidget item's replayer. Public Qt API only;
 * nothing of libzynelectra or the firmware (the list is all it needs).
 *
 * The same drawing as the Python replayer (zynlibs/zynelectra/
 * zynelectra_widget.py) and as the emulator's hi-res display draws the 1x
 * operations (host/hires/hires.cpp): the Electra's pixel model - a pixel
 * (x, y) is the square from (x, y) to (x + 1, y + 1), outlines and lines one
 * pixel wide through the pixel centres - at whatever scale the painter has,
 * anti-aliased; text in vector faces at the firmware's glyph positions.
 */
#pragma once

#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QRectF>

class QPainter;

namespace ElectraReplay
{

/* the header of a display list */
struct Header {
    int version = 0;
    int width = 0;  /* logical: the control's Electra pixels */
    int height = 0;
    quint32 count = 0; /* ops, as the header says */
    int flags = 0;     /* 1: the frame is one bitmap (over the op cap) */
};

/* what a replay met */
struct Stats {
    int ops = 0;     /* ops read */
    int unknown = 0; /* ops skipped: an opcode this replayer does not know */
};

/* false when data is not a display list (or of a newer major format) */
bool readHeader(const QByteArray &data, Header *header);

/* draws data into target (the list's logical size scaled to it; with
 * preserveAspect uniformly, centred); palette: palette index -> colour
 * (theme tokens) in place of the list's own colours. False when data is not
 * a display list. */
bool paint(QPainter &painter, const QByteArray &data, const QRectF &target,
           const QHash<int, QColor> &palette = {}, bool preserveAspect = false,
           Stats *stats = nullptr);

/* where a point of target is in the list's logical coordinates (the
 * inverse of paint's mapping) */
QPointF toLogical(const Header &header, const QRectF &target, bool preserveAspect,
                  const QPointF &point);

} // namespace ElectraReplay
