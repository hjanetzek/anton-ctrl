/*
 * ScreenItem.cpp - see ScreenItem.h.
 */
#include "ScreenItem.h"

#include "hostapi.h"
#include "hosthires.h"
#include "hiresqt.h"

#include <QQuickWindow>
#include <QSGSimpleTextureNode>

static const int screenW = 1024, screenH = 600;
static ScreenItem *theInstance = nullptr;

ScreenItem::ScreenItem(QQuickItem *parent)
    : QQuickItem(parent), staging(screenW, screenH, QImage::Format_RGB16)
{
    setFlag(ItemHasContents, true);
    setAcceptedMouseButtons(Qt::LeftButton);
    hires = hiresScale() > 0;
    theInstance = this;
    /* the firmware thread publishes at most 60 times a second; looking 120
     * times a second keeps the latency under a frame */
    connect(&pollTimer, &QTimer::timeout, this, &ScreenItem::poll);
    pollTimer.start(8);
}

ScreenItem *ScreenItem::instance(void)
{
    return theInstance;
}

void ScreenItem::itemChange(ItemChange change, const ItemChangeData &value)
{
    if (change == ItemSceneChange && value.window) {
        connect(value.window, &QQuickWindow::beforeSynchronizing, this,
                &ScreenItem::onBeforeSynchronizing, Qt::DirectConnection);
        connect(value.window, &QQuickWindow::afterRendering, this,
                &ScreenItem::onAfterRendering, Qt::DirectConnection);
    }
    QQuickItem::itemChange(change, value);
}

/* GUI thread: a newer frame, if there is one, for the next sync */
void ScreenItem::poll(void)
{
    QImage next;
    if (hires) {
        next = hiresFetchImage(&generation);
    } else if (hostPanelFetch((uint16_t *)staging.bits(), &generation)) {
        next = staging;
    }
    if (next.isNull()) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(frameLock);
        frame = next;
        fresh = true;
    }
    update();
}

void ScreenItem::onBeforeSynchronizing(void)
{
    frameClock.start();
}

void ScreenItem::onAfterRendering(void)
{
    if (!frameClock.isValid()) {
        return;
    }
    double ms = frameClock.nsecsElapsed() / 1e6;
    std::lock_guard<std::mutex> guard(statsLock);
    stats.frames++;
    if (uploading) {
        stats.uploads++;
        stats.uploadSum += ms;
        stats.uploadMax = qMax(stats.uploadMax, ms);
    } else {
        stats.plainSum += ms;
        stats.plainMax = qMax(stats.plainMax, ms);
    }
    uploading = false;
}

/* render thread, the GUI thread blocked: the texture is replaced only for
 * a new frame */
QSGNode *ScreenItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *)
{
    auto *node = static_cast<QSGSimpleTextureNode *>(old);
    if (!node) {
        node = new QSGSimpleTextureNode();
        node->setOwnsTexture(true);
        node->setFiltering(QSGTexture::Linear);
    }
    QImage image;
    {
        std::lock_guard<std::mutex> guard(frameLock);
        if (fresh) {
            image = frame;
            fresh = false;
        }
    }
    if (!image.isNull()) {
        QElapsedTimer clock;
        clock.start();
        QSGTexture *texture = window()->createTextureFromImage(image);
        double ms = clock.nsecsElapsed() / 1e6;
        node->setTexture(texture);
        std::lock_guard<std::mutex> guard(statsLock);
        stats.textureSum += ms;
        uploading = true;
    }
    if (!node->texture()) {
        delete node;
        return nullptr;
    }
    node->setRect(boundingRect());
    return node;
}

QString ScreenItem::takeStats(void)
{
    std::lock_guard<std::mutex> guard(statsLock);
    Stats s = stats;
    stats = Stats();
    uint64_t plain = s.frames - s.uploads;
    return QString("frames %1 uploads %2 upload-frame-ms avg %3 max %4 texture-ms avg %5 "
                   "plain-frame-ms avg %6 max %7")
        .arg(s.frames)
        .arg(s.uploads)
        .arg(s.uploads ? s.uploadSum / s.uploads : 0, 0, 'f', 3)
        .arg(s.uploadMax, 0, 'f', 3)
        .arg(s.uploads ? s.textureSum / s.uploads : 0, 0, 'f', 3)
        .arg(plain ? s.plainSum / plain : 0, 0, 'f', 3)
        .arg(s.plainMax, 0, 'f', 3);
}

QPoint ScreenItem::toScreen(const QPointF &position) const
{
    int x = width() > 0 ? (int)(position.x() * screenW / width()) : 0;
    int y = height() > 0 ? (int)(position.y() * screenH / height()) : 0;
    return QPoint(qBound(0, x, screenW - 1), qBound(0, y, screenH - 1));
}

static void queue(HostInputEvent::Type type, const QPoint &point)
{
    HostInputEvent e = {};
    e.type = type;
    e.a = point.x();
    e.b = point.y();
    hostInputQueue(e);
}

void ScreenItem::mousePressEvent(QMouseEvent *event)
{
    queue(HostInputEvent::TouchDown, toScreen(event->position()));
    event->accept();
}

void ScreenItem::mouseMoveEvent(QMouseEvent *event)
{
    queue(HostInputEvent::TouchMove, toScreen(event->position()));
    event->accept();
}

void ScreenItem::mouseReleaseEvent(QMouseEvent *event)
{
    queue(HostInputEvent::TouchUp, toScreen(event->position()));
    event->accept();
}
