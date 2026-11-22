/*
 * hiresqt.h - the hi-res display's frame for a Qt consumer (the Qt Quick
 * front end, host/qt): the published canvas itself, implicitly shared,
 * with no copy - where hiresFetch() (hosthires.h) copies 4 N^2 bytes a
 * pixel into the caller's buffer.
 */
#pragma once

#include <QImage>
#include <stdint.h>

/* any thread: the newest published canvas (Format_RGB32), or a null image
 * when there is none newer than *generation */
QImage hiresFetchImage(uint64_t *generation);
