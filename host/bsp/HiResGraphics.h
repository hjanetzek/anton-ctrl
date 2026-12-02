/*
 * HiResGraphics.h - what a component's paintHiRes() draws with (PLAN.md
 * 3.12, step 2): the hi-res display's own drawing, in the component's
 * local 1x coordinates (floats), scaled by the host. Included by firmware
 * code under ELECTRA_HOST only; implemented in host/ra8876/hostshadow.cpp.
 *
 * RepaintManager::paintComponent() asks the component for paintHiRes()
 * first. When it answers true, what the component's paint() then draws at
 * 1x is not drawn again on the hi-res canvas (it still is in the exact
 * picture). The state comes from the component itself; only the drawing
 * is the fork's.
 *
 * Colours are the firmware's RGB565.
 */
#pragma once

#include <stdint.h>

#include "TextBase.h"

struct FontFace;
/* the vector face that stands for one of the firmware's (hosthires.h's
 * hostHiResFont* family, the CSS weight, the rasteriser's pixel size on the
 * unit); false for a face it does not know (hostshadow.cpp) */
bool hostDescribeFace(const FontFace &face, int &family, int &weight, int &pixelSize);

class HiResGraphics
{
public:
    /* the component's place on the screen and the canvas it is drawn on;
     * everything is clipped to that rectangle */
    HiResGraphics(uint32_t canvas, int16_t x, int16_t y, uint16_t width, uint16_t height);

    /* a hi-res display is running */
    static bool enabled(void);
    /* while on, the 1x drawing is not drawn again at N x */
    static void suppress(bool on);
    /* a hi-res display is running and what is drawn now goes to it: no
     * component's paintHiRes() or helper has taken over this drawing */
    static bool active(void);

    /* while it lives, the 1x drawing is not drawn again at N x (when on);
     * then as before. For a helper that has drawn its shape at N x itself
     * (LookAndFeel's smoothed corners, Lua's arcs). */
    class Suppress
    {
    public:
        explicit Suppress(bool on);
        ~Suppress();
        Suppress(const Suppress &) = delete;
        Suppress &operator=(const Suppress &) = delete;

    private:
        bool previous;
    };

    void fillRect(float x, float y, float width, float height, uint32_t colour);
    void fillRoundRect(float x, float y, float width, float height, float radius,
                       uint32_t colour);
    void strokeRoundRect(float x, float y, float width, float height, float radius,
                         float lineWidth, uint32_t colour);
    void line(float x1, float y1, float x2, float y2, float lineWidth, uint32_t colour);
    void fillEllipse(float cx, float cy, float rx, float ry, uint32_t colour);
    /* an arc of a circle from angle a0 to a1 (radians, as the firmware's
     * cos/sin with y down: 0 is to the right, growing clockwise), lineWidth
     * wide, centred on the radius; flat ends */
    void strokeArc(float cx, float cy, float radius, float a0, float a1, float lineWidth,
                   uint32_t colour);

    /* text as TextUser::printText lays it out (the same faces, widths and
     * positions), drawn with the vector faces */
    void text(int16_t x, int16_t y, const char *text, uint16_t width, TextAlign align,
              uint32_t colour, TextSize size = TextSize::medium,
              TextFace face = TextFace::regular,
              TextSpacing spacing = TextSpacing::proportional);
    /* the same, only what falls between local x from and to (nothing when
     * to <= from) */
    void textClipped(int16_t from, int16_t to, int16_t x, int16_t y, const char *text,
                     uint16_t width, TextAlign align, uint32_t colour, TextSize size,
                     TextFace face, TextSpacing spacing);

private:
    uint32_t canvas;
    int16_t originX, originY;
    uint16_t width, height;
};
