/*
 * ScreenItem.h - the panel's screen in the Qt Quick front end
 * (docs/qt-frontend-plan.md §3, Q0): the 1x frame the firmware thread
 * publishes (RGB565, shown as QImage::Format_RGB16 with no conversion) or,
 * with --hires N, the hi-res display's published canvas. A frame is
 * uploaded to the scene graph only when its generation changed, looked for
 * when the firmware or the hi-res renderer has published one. The mouse
 * is finger 0, mapped from the item's size to the 1024 x 600 screen.
 */
#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QQuickItem>
#include <atomic>
#include <mutex>
#include <stdint.h>

class ScreenItem : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT

public:
    explicit ScreenItem(QQuickItem *parent = nullptr);

    /* the item the window shows (one front end, one screen) */
    static ScreenItem *instance(void);

    /* the frame statistics since the last call, as text (wstats) */
    QString takeStats(void);

    /* GUI thread: a newer frame, if there is one, for the next sync (on a
     * publish: qtFrontendWake()) */
    void poll(void);

protected:
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void itemChange(ItemChange change, const ItemChangeData &value) override;

private:
    QPoint toScreen(const QPointF &position) const;
    void onBeforeSynchronizing(void);
    void onAfterRendering(void);

    QImage staging;          /* the 1x frame, fetched into */
    uint64_t generation = 0; /* of the frame shown */
    bool hires = false;

    std::mutex frameLock;    /* frame and fresh: GUI and render thread */
    QImage frame;
    bool fresh = false;

    /* measured on the render thread (the scene graph's) */
    QElapsedTimer frameClock;
    bool uploading = false;  /* this frame sets a new texture */
    std::mutex statsLock;
    struct Stats {
        uint64_t uploads = 0, frames = 0;
        double uploadSum = 0, uploadMax = 0;   /* sync to after rendering, ms */
        double plainSum = 0, plainMax = 0;     /* the same without a new texture */
        double textureSum = 0;                 /* createTextureFromImage alone */
    } stats;
};
