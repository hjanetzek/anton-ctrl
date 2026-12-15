/*
 * AntonWidget.cpp - the Lua widget item (AntonWidget.h).
 */
#include "AntonWidget.h"
#include "AntonReplay.h"

#include <QLineF>
#include <QMouseEvent>
#include <QPainter>

/* a tap: released within this long, and not moved further (item pixels) */
static const int tapMs = 500;
static const qreal tapDistance = 12;
/* a long press: held this long without moving further than a tap may */
static const int longMs = 500;

AntonWidget::AntonWidget(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    setAntialiasing(true);
    setAcceptedMouseButtons(Qt::LeftButton);
    /* the frame decides every pixel: no background from Qt */
    setFillColor(Qt::transparent);
    longTimer.setSingleShot(true);
    longTimer.setInterval(longMs);
    connect(&longTimer, &QTimer::timeout, this, [this]() {
        longFired = true;
        emitTouch(Long, lastAt);
    });
}

void AntonWidget::setFrame(const QByteArray &frame)
{
    frameData = frame;
    AntonReplay::Header header;
    isValid = AntonReplay::readHeader(frameData, &header);
    width_ = isValid ? header.width : 0;
    height_ = isValid ? header.height : 0;
    emit frameChanged();
    update();
}

void AntonWidget::setGeneration(int generation)
{
    if (generation != frameGeneration) {
        frameGeneration = generation;
        emit generationChanged();
    }
}

void AntonWidget::setTheme(const QVariantMap &theme)
{
    paletteMap = theme;
    colours.clear();
    for (auto it = theme.constBegin(); it != theme.constEnd(); ++it) {
        bool number = false;
        const int index = it.key().toInt(&number);
        if (!number) {
            continue;
        }
        const QColor colour = it.value().value<QColor>();
        if (colour.isValid()) {
            colours.insert(index, colour);
        }
    }
    emit themeChanged();
    update();
}

void AntonWidget::setPreserveAspect(bool on)
{
    if (on != aspect) {
        aspect = on;
        emit preserveAspectChanged();
        update();
    }
}

void AntonWidget::paint(QPainter *painter)
{
    AntonReplay::Stats stats;
    if (isValid) {
        AntonReplay::paint(*painter, frameData, QRectF(0, 0, width(), height()), colours, aspect,
                             &stats);
    }
    ops = stats.ops;
    unknown = stats.unknown;
    emit painted();
}

QPointF AntonWidget::toLogical(qreal x, qreal y) const
{
    AntonReplay::Header header;
    if (!AntonReplay::readHeader(frameData, &header)) {
        return QPointF(x, y);
    }
    return AntonReplay::toLogical(header, QRectF(0, 0, width(), height()), aspect,
                                    QPointF(x, y));
}

void AntonWidget::emitTouch(int event, const QPointF &position)
{
    const QPointF logical = toLogical(position.x(), position.y());
    emit touched(event, logical.x(), logical.y(), 0);
}

void AntonWidget::mousePressEvent(QMouseEvent *event)
{
    pressedAt = event->position();
    lastAt = pressedAt;
    pressedFor.start();
    moved = false;
    secondTap = false;
    longFired = false;
    longTimer.start();
    emitTouch(Down, event->position());
    event->accept();
}

void AntonWidget::mouseMoveEvent(QMouseEvent *event)
{
    lastAt = event->position();
    if (QLineF(pressedAt, event->position()).length() > tapDistance) {
        moved = true;
        longTimer.stop();
    }
    emitTouch(Move, event->position());
    event->accept();
}

void AntonWidget::mouseReleaseEvent(QMouseEvent *event)
{
    longTimer.stop();
    emitTouch(Up, event->position());
    if (!longFired && !moved && pressedFor.isValid() && pressedFor.elapsed() <= tapMs) {
        emitTouch(secondTap ? DoubleClick : Click, event->position());
    }
    secondTap = false;
    event->accept();
}

/* Qt's second press of a double click comes as this instead of a press */
void AntonWidget::mouseDoubleClickEvent(QMouseEvent *event)
{
    pressedAt = event->position();
    lastAt = pressedAt;
    pressedFor.start();
    moved = false;
    secondTap = true;
    longFired = false;
    longTimer.start();
    emitTouch(Down, event->position());
    event->accept();
}
