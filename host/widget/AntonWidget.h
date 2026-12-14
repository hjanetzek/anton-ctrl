/*
 * AntonWidget.h - a Lua widget of libanton in QML (the module
 * "AntonWidget", docs/display-list.md): a QQuickPaintedItem that
 * draws a widget's display list at its own size and device pixel ratio and
 * reports touches in the widget's logical coordinates. It never talks to
 * the library: the caller hands it the frames (anton_widget_frame's bytes) and
 * forwards its touches (anton_touch_control). Public Qt API only, so it loads
 * into any Qt 6 of the minor version it was built with or later (PySide6's
 * own, matched by soname).
 *
 *   import AntonWidget
 *   AntonWidget {
 *       frame: engine.widgetFrame(slot, control)   // QByteArray / bytes
 *       theme: { 16: "transparent", 1: zynthianTheme.red }
 *       onTouched: (event, x, y, id) => engine.touchControl(slot, control, event, x, y, id)
 *   }
 */
#pragma once

#include <QByteArray>
#include <QColor>
#include <QElapsedTimer>
#include <QTimer>
#include <QHash>
#include <QPointF>
#include <QQuickPaintedItem>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class AntonWidget : public QQuickPaintedItem
{
    Q_OBJECT
    QML_ELEMENT

    /* the display list (anton_widget_frame's bytes): a copy, kept until the
     * next one; setting it repaints */
    Q_PROPERTY(QByteArray frame READ frame WRITE setFrame NOTIFY frameChanged)
    /* the frame's generation, as the caller had it (informative: the item
     * repaints on every new frame) */
    Q_PROPERTY(int generation READ generation WRITE setGeneration NOTIFY generationChanged)
    /* palette index (the list's: 0-5 the Electra One's named colours, 16 the
     * control's background) -> colour: a theme's tokens in place of the
     * list's own colours. Keys are numbers or their text. */
    Q_PROPERTY(QVariantMap theme READ theme WRITE setTheme NOTIFY themeChanged)
    /* false (default): the logical size stretched to the item; true:
     * scaled uniformly, centred */
    Q_PROPERTY(bool preserveAspect READ preserveAspect WRITE setPreserveAspect NOTIFY
                   preserveAspectChanged)
    /* the frame's logical size (the control's Electra One pixels), 0 x 0 with
     * none */
    Q_PROPERTY(int logicalWidth READ logicalWidth NOTIFY frameChanged)
    Q_PROPERTY(int logicalHeight READ logicalHeight NOTIFY frameChanged)
    /* the frame is a display list this item can draw */
    Q_PROPERTY(bool valid READ valid NOTIFY frameChanged)
    /* what the last paint met: ops read, ops of a newer format skipped */
    Q_PROPERTY(int opCount READ opCount NOTIFY painted)
    Q_PROPERTY(int unknownOps READ unknownOps NOTIFY painted)

public:
    /* the events of touched(), as anton.h's ANTON_TOUCH_* */
    enum TouchEvent { Down = 1, Move = 2, Up = 3, Long = 4, Click = 5, DoubleClick = 6 };
    Q_ENUM(TouchEvent)

    explicit AntonWidget(QQuickItem *parent = nullptr);

    void paint(QPainter *painter) override;

    QByteArray frame() const
    {
        return frameData;
    }
    void setFrame(const QByteArray &frame);
    int generation() const
    {
        return frameGeneration;
    }
    void setGeneration(int generation);
    QVariantMap theme() const
    {
        return paletteMap;
    }
    void setTheme(const QVariantMap &theme);
    bool preserveAspect() const
    {
        return aspect;
    }
    void setPreserveAspect(bool on);
    int logicalWidth() const
    {
        return width_;
    }
    int logicalHeight() const
    {
        return height_;
    }
    bool valid() const
    {
        return isValid;
    }
    int opCount() const
    {
        return ops;
    }
    int unknownOps() const
    {
        return unknown;
    }

    /* a point of the item in the frame's logical coordinates */
    Q_INVOKABLE QPointF toLogical(qreal x, qreal y) const;

signals:
    void frameChanged();
    void generationChanged();
    void themeChanged();
    void preserveAspectChanged();
    void painted();
    /* a touch on the item, in the frame's logical coordinates: forward it
     * to anton_touch_control. Down, Move..., Up, then Click after the Up of a
     * tap (DoubleClick for the second tap of a double one); Long once while
     * the press is held 500 ms without moving further than a tap may
     * (Down, Move..., Long, Move..., Up, and no Click after it) */
    void touched(int event, qreal x, qreal y, int id);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;

private:
    void emitTouch(int event, const QPointF &position);

    QByteArray frameData;
    int frameGeneration = 0;
    QVariantMap paletteMap;
    QHash<int, QColor> colours;
    bool aspect = false;
    int width_ = 0, height_ = 0;
    bool isValid = false;
    int ops = 0, unknown = 0;
    /* the touch under way */
    QPointF pressedAt;
    QElapsedTimer pressedFor;
    bool moved = false;
    bool secondTap = false;
    /* the long press: started at the press, stopped by a move or the
     * release; once it fired the release is no tap */
    QTimer longTimer;
    QPointF lastAt;
    bool longFired = false;
};
