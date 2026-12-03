/*
 * fuzz_display.cpp - the C++ display-list replayer (host/widget/ElectraReplay,
 * the ElectraWidget item's; docs/electra-display-list.md) on arbitrary bytes:
 * a bad list must be refused or drawn, never crash. Into a QImage, without
 * a QQuickItem (QGuiApplication on the offscreen platform, for the fonts).
 *
 * The input: a byte choosing the target (bits 0-1: its size, 2: aspect
 * preserved, 3: a theme palette, 4: a fractional offset), then the list.
 */
#include "fuzz.h"

#include "ElectraReplay.h"

#include <QGuiApplication>
#include <QImage>
#include <QPainter>

#include <stdlib.h>

FUZZ_TARGET(display)(const uint8_t *data, size_t size)
{
    static QGuiApplication *app = nullptr;
    if (!app) {
        setenv("QT_QPA_PLATFORM", "offscreen", 0);
        static int argc = 1;
        static char name[] = "fuzz_display";
        static char *argv[] = { name, nullptr };
        app = new QGuiApplication(argc, argv);
    }
    if (size < 1) {
        return 0;
    }
    const int choice = data[0];
    const QByteArray list((const char *)data + 1, (int)(size - 1));
    static const QSize sizes[] = { QSize(146, 56), QSize(300, 200), QSize(1, 1), QSize(1024, 600) };
    QImage image(sizes[choice & 3], QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::black);
    QPainter painter(&image);
    QRectF target(QPointF(0, 0), QSizeF(image.size()));
    if (choice & 16) {
        target.translate(0.37, 0.61);
    }
    QHash<int, QColor> palette;
    if (choice & 8) {
        for (int i = 0; i < 16; i++) {
            palette.insert(i, QColor::fromHsv(i * 20, 200, 200));
        }
    }
    ElectraReplay::Header header;
    if (ElectraReplay::readHeader(list, &header)) {
        ElectraReplay::toLogical(header, target, choice & 4, QPointF(10, 10));
    }
    ElectraReplay::Stats stats;
    ElectraReplay::paint(painter, list, target, palette, choice & 4, &stats);
    painter.end();
    return 0;
}
