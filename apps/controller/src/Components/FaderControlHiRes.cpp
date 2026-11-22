/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*
* This product includes software developed by the
* Electra One Project (http://electra.one/).
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.
*/

/**
 * @file FaderControlHiRes.cpp
 *
 * @brief The fader and the dial drawn for the host build's hi-res display.
 *
 * Host build only (ELECTRA_HOST; empty on the unit). The layout is
 * paint()'s, computed the same way from the same metrics - the track's row
 * and height, where the bar starts and ends, where the value and the name
 * stand - so state, bounds and touch stay the firmware's. What differs is
 * the drawing, after the web editor's previews: the track and the bar as
 * anti-aliased rounded rectangles (rx 3) instead of corners smoothed with
 * pixels, and the dial's ring as true arcs instead of a curve keyed out of
 * FRAME_MASK. Text is laid out by the firmware's fonts and drawn with the
 * vector faces they were cut from.
 *
 * Taken from FaderControl.cpp and LookAndFeel::paintKnob at 93ad374.
 */

#ifdef ELECTRA_HOST

#include "FaderControl.h"
#include "ControlMetrics.h"
#include "HiResGraphics.h"
#include "LookAndFeel.h"

#include <math.h>

/* the editor's corner radius for tracks and bars */
static const float trackRadius = 3.0f;

bool FaderControl::paintHiRes(Graphics &g, HiResGraphics &hires)
{
    const ListData *items = list.getList();
    const int16_t min = value.getMin();
    const int16_t max = value.getMax();
    const int16_t val = value.get();
    ListDataItem item = items ? items->getByValue(val) : ListDataItem();

    /* A value shown as a bitmap stays with the 1x drawing. */
    if (items && !item.isBitmapEmpty()) {
        return (false);
    }

    const uint32_t colour = items ? colourOf(item) : control.getColour565();
    const uint16_t width = getWidth();
    const uint16_t height = getHeight();
    const uint32_t backgroundColour = getUseAltBackground()
                                          ? LookAndFeel::altBackgroundColour
                                          : LookAndFeel::backgroundColour;
    const Control::Font font = getValueFont();
    const Control::Variant variant = control.getVariant();
    char text[ControlValue::MaxLabelLength + 1];

    hires.fillRect(0, 0, width, height, backgroundColour);

    if (variant == Control::Variant::ValueOnly) {
        resolveValueText(text, sizeof(text), val, item, items, true);
        hires.text(0,
                   valueLabelYCentredOn(g, trackCentre()),
                   text,
                   width,
                   TextAlign::center,
                   Colours565::white,
                   font.size,
                   font.face,
                   font.spacing);
    } else if (variant == Control::Variant::Dial) {
        uint16_t dialHeight =
            controlMetrics.faderDialHidesName
                ? height
                : LookAndFeel::knobSizeForInkHeight(
                      (height > controlMetrics.graphicsBottomInset)
                          ? (uint16_t)(height
                                       - controlMetrics.graphicsBottomInset)
                          : 0,
                      std::min(width, height));

        paintKnobHiRes(hires,
                       (width - dialHeight) / 2,
                       dialHeight,
                       colour,
                       min,
                       max,
                       val,
                       control.getMode() == Control::Mode::Unipolar);

        resolveValueText(text, sizeof(text), val, item, items, true);
        hires.text(0,
                   valueLabelYCentredOn(g, LookAndFeel::knobCentre(dialHeight)),
                   text,
                   width,
                   TextAlign::center,
                   Colours565::white,
                   font.size,
                   font.face,
                   font.spacing);
    } else {
        const bool thin = (variant == Control::Variant::Thin)
                          || (items && controlMetrics.faderListForcesThin);
        const uint16_t barHeight = thin ? controlMetrics.faderThinBarHeight
                                        : controlMetrics.faderBarHeight;
        const uint16_t inset =
            thin ? controlMetrics.faderThinInset : controlMetrics.faderInset;
        const uint16_t trackY =
            (height > inset) ? (uint16_t)(height - inset) : 0;
        int16_t barX = 0;

        if (control.getMode() == Control::Mode::Bipolar) {
            barX = map(std::max((int16_t)0, min), min, max, 0, width);
        }

        const int16_t barWidth =
            (int16_t)(map(val, min, max, 0, width) - barX);

        paintTrackHiRes(
            hires, width, colour, trackY, barHeight, barX, barWidth);

        if (!thin && controlMetrics.faderValueFloats) {
            resolveValueText(text, sizeof(text), val, item, items, false);

            const Control::Font fitted = floatingValueFont(g, barHeight);
            const uint16_t y =
                labelYCentredOn(g, fitted, trackY + (barHeight / 2));
            const uint32_t track = Colours565::darker(colour, 0.3f);
            const int16_t barEnd = (int16_t)(barX + barWidth);
            const int16_t from = std::max(
                (int16_t)0, (barX < barEnd) ? barX : barEnd);
            const int16_t to =
                std::max((int16_t)0, (barX < barEnd) ? barEnd : barX);
            const uint16_t textWidth =
                (width > textPositionFromRight)
                    ? (uint16_t)(width - textPositionFromRight)
                    : 0;

            /* Split where the bar ends, as printTextSplit does: in the colour
             * that reads on what is under each part. */
            hires.textClipped(0,
                              from,
                              0,
                              y,
                              text,
                              textWidth,
                              TextAlign::right,
                              Colours565::textColourOn(track),
                              fitted.size,
                              fitted.face,
                              fitted.spacing);
            hires.textClipped(from,
                              to,
                              0,
                              y,
                              text,
                              textWidth,
                              TextAlign::right,
                              Colours565::textColourOn(colour),
                              fitted.size,
                              fitted.face,
                              fitted.spacing);
            hires.textClipped(to,
                              width,
                              0,
                              y,
                              text,
                              textWidth,
                              TextAlign::right,
                              Colours565::textColourOn(track),
                              fitted.size,
                              fitted.face,
                              fitted.spacing);
        } else {
            resolveValueText(text, sizeof(text), val, item, items, true);
            hires.text(0,
                       valueLabelY(g, trackY),
                       text,
                       width,
                       TextAlign::center,
                       Colours565::white,
                       font.size,
                       font.face,
                       font.spacing);
        }
    }

    if ((variant != Control::Variant::Dial)
        || !controlMetrics.faderDialHidesName) {
        hires.text(0,
                   height - controlMetrics.nameInset,
                   getName(),
                   width,
                   TextAlign::center,
                   Colours565::white,
                   TextSize::medium);
    }

    /* ControlComponent::paint() */
    if (getActive()) {
        hires.fillRect(0, height - 2, width, 2, 0x4228);
    }
    if (getSelected()) {
        hires.fillRect(0, 0, width, 2, selectedColour);
        hires.fillRect(0, height - 2, width, 2, selectedColour);
        hires.fillRect(0, 0, 2, height, selectedColour);
        hires.fillRect(width - 2, 0, 2, height, selectedColour);
    }

    return (true);
}

void FaderControl::paintTrackHiRes(HiResGraphics &hires,
                                   uint16_t width,
                                   uint32_t colour,
                                   uint16_t trackY,
                                   uint16_t trackHeight,
                                   int16_t barX,
                                   int16_t barWidth)
{
    if (width == 0) {
        return;
    }

    hires.fillRoundRect(0,
                        trackY,
                        width,
                        trackHeight,
                        trackRadius,
                        Colours565::darker(colour, 0.3f));

    /* Sorted ends: a bipolar fader below its zero runs leftwards. The end at
     * zero is square unless it is the track's own end. */
    const int16_t zero = constrain(barX, (int16_t)0, (int16_t)width);
    const int16_t end =
        constrain((int16_t)(barX + barWidth), (int16_t)0, (int16_t)width);
    const int16_t left = std::min(zero, end);
    const int16_t right = std::max(zero, end);

    if (right <= left) {
        return;
    }

    hires.fillRoundRect(
        left, trackY, right - left, trackHeight, trackRadius, colour);

    if ((zero != 0) && (zero != width)) {
        const float square = std::min((float)(right - left), trackRadius);
        hires.fillRect((zero == left) ? left : right - square,
                       trackY,
                       square,
                       trackHeight,
                       colour);
    }
}

void FaderControl::paintKnobHiRes(HiResGraphics &hires,
                                  uint16_t x,
                                  uint16_t size,
                                  uint32_t colour,
                                  int16_t min,
                                  int16_t max,
                                  int16_t val,
                                  bool unipolar)
{
    const uint32_t colourCenter = Colours565::darker(colour, 0.25f);
    const uint32_t colourOutline1 = Colours565::darker(colour, 0.15f);
    const uint32_t colourOutline = Colours565::darker(colour, 0.35f);
    const float start = LookAndFeel::angleTrackStart;
    const float end = LookAndFeel::angleTrackEnd;

    const bool zeroInside = !unipolar && (min < 0) && (max > 0);
    const float angle = map((float)val, min, max, start, end);
    const float angleZero =
        map(zeroInside ? 0.0f : (float)min, min, max, start, end);

    /* paintKnob's centre pixel, and its middle as a point */
    const uint16_t radius = LookAndFeel::knobCentre(size);
    const float cx = (size / 2) + x + 0.5f;
    const float cy = radius + 0.5f;
    const float inner = (float)(size / 3 - 1);

    /* the value: the ring between the centre's disc and the outline */
    if (angle != angleZero) {
        hires.strokeArc(cx,
                        cy,
                        (inner + radius) / 2.0f + 0.5f,
                        std::min(angle, angleZero),
                        std::max(angle, angleZero),
                        radius - inner,
                        colour);
    }

    /* the outline, over the track only */
    hires.strokeArc(cx, cy, radius - 1.0f, start, end, 1.0f, colourOutline);
    hires.strokeArc(cx, cy, (float)radius, start, end, 1.0f, colourOutline1);

    /* the line to the origin */
    hires.line(cx,
               cy,
               cx + cosf(angleZero) * radius,
               cy + sinf(angleZero) * radius,
               1.0f,
               (zeroInside && (val == 0)) ? colour : colourOutline);

    hires.fillEllipse(cx, cy, inner + 0.5f, inner + 0.5f, colourCenter);
}

#endif
