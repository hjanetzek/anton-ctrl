/*
 * ElectraWidget.cpp - the Lua widget item (ElectraWidget.h).
 */
#include "ElectraWidget.h"
#include "ElectraReplay.h"

#include <QLineF>
#include <QMouseEvent>
#include <QPainter>

/* a tap: released within this long, and not moved further (item pixels) */
static const int tapMs = 500;
static const qreal tapDistance = 12;

ElectraWidget::ElectraWidget(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    setAntialiasing(true);
    setAcceptedMouseButtons(Qt::LeftButton);
    /* the frame decides every pixel: no background from Qt */
    setFillColor(Qt::transparent);
}

void ElectraWidget::setFrame(const QByteArray &frame)
{
    frameData = frame;
    ElectraReplay::Header header;
    isValid = ElectraReplay::readHeader(frameData, &header);
    width_ = isValid ? header.width : 0;
    height_ = isValid ? header.height : 0;
    emit frameChanged();
    update();
}

void ElectraWidget::setGeneration(int generation)
{
    if (generation != frameGeneration) {
        frameGeneration = generation;
        emit generationChanged();
    }
}

void ElectraWidget::setTheme(const QVariantMap &theme)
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

void ElectraWidget::setPreserveAspect(bool on)
{
    if (on != aspect) {
        aspect = on;
        emit preserveAspectChanged();
        update();
    }
}

void ElectraWidget::paint(QPainter *painter)
{
    ElectraReplay::Stats stats;
    if (isValid) {
        ElectraReplay::paint(*painter, frameData, QRectF(0, 0, width(), height()), colours, aspect,
                             &stats);
    }
    ops = stats.ops;
    unknown = stats.unknown;
    emit painted();
}

QPointF ElectraWidget::toLogical(qreal x, qreal y) const
{
    ElectraReplay::Header header;
    if (!ElectraReplay::readHeader(frameData, &header)) {
        return QPointF(x, y);
    }
    return ElectraReplay::toLogical(header, QRectF(0, 0, width(), height()), aspect,
                                    QPointF(x, y));
}

void ElectraWidget::emitTouch(int event, const QPointF &position)
{
    const QPointF logical = toLogical(position.x(), position.y());
    emit touched(event, logical.x(), logical.y(), 0);
}

void ElectraWidget::mousePressEvent(QMouseEvent *event)
{
    pressedAt = event->position();
    pressedFor.start();
    moved = false;
    secondTap = false;
    emitTouch(Down, event->position());
    event->accept();
}

void ElectraWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (QLineF(pressedAt, event->position()).length() > tapDistance) {
        moved = true;
    }
    emitTouch(Move, event->position());
    event->accept();
}

void ElectraWidget::mouseReleaseEvent(QMouseEvent *event)
{
    emitTouch(Up, event->position());
    if (!moved && pressedFor.isValid() && pressedFor.elapsed() <= tapMs) {
        emitTouch(secondTap ? DoubleClick : Click, event->position());
    }
    secondTap = false;
    event->accept();
}

/* Qt's second press of a double click comes as this instead of a press */
void ElectraWidget::mouseDoubleClickEvent(QMouseEvent *event)
{
    pressedAt = event->position();
    pressedFor.start();
    moved = false;
    secondTap = true;
    emitTouch(Down, event->position());
    event->accept();
}
