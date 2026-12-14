/*
 * hostwidgets.cpp - the Lua widgets of libanton (L3,
 * hostapi.h, docs/display-list.md): a Custom control's paint
 * callback recorded as a display list instead of drawn, and its touch and
 * knob callbacks run without a window. Firmware thread; built with the
 * firmware's flags.
 *
 * Recording: the control's paint callback runs in its own context's Lua
 * state (any context: the one on screen or one in the background) with a
 * recorder installed (luaGraphics.h, LuaGraphicsRecorder): every graphics.*
 * drawing call arrives here with the script's arguments, in the control's
 * coordinates, and is kept as a call. Text is laid out as the firmware lays
 * it out (TextAtlas::drawString: the face's advances, the alignment in the
 * width), so a replayer puts every glyph where the unit does and a script's
 * own layout (getTextWidth, getTextHeight, which read the same tables)
 * holds. The calls are then written as the display list; above the op cap
 * (per-pixel drawing) the frame is instead rasterised by the 1x renderer
 * (host/ra8876: the same calls replayed on an off-screen canvas of the
 * display memory, the window's state put back afterwards) and written as
 * one bitmap op.
 */
#include "hostapi.h"
#include "Hardware.h"
#include "FrameBuffer.h"
#include "Fonts/Faces.h"
#include "HiResGraphics.h"
#include "LookAndFeel.h"
#include "Colours.h"
#include "luaGraphics.h"
#include "luaHooks.h"
#include "luaCallbacks.h"
#include "Model/PresetContexts.h"
#include "Model/Preset.h"
#include "ChangeAccumulator.h"
#include "settings.h"
#include "Model/SurfaceOrigin.h"

#include <map>
#include <string.h>
#include <string>
#include <vector>

/* --- the format (docs/display-list.md) --- */

namespace
{

enum Opcode : uint16_t {
    opSave = 0x01,
    opRestore = 0x02,
    opClipRect = 0x03,
    opSetColour = 0x04,
    opSetTextBackground = 0x05,
    opClear = 0x06,
    opPixel = 0x10,
    opLine = 0x11,
    opRect = 0x12,
    opFillRect = 0x13,
    opRoundRect = 0x14,
    opFillRoundRect = 0x15,
    opTriangle = 0x16,
    opFillTriangle = 0x17,
    opEllipse = 0x1A,
    opFillEllipse = 0x1B,
    opFillCurve = 0x1C,
    opArc = 0x1D,
    opText = 0x20,
    opBitmap = 0x30,
};

const uint8_t formatVersion = 1;
const uint8_t headerLength = 16;
const uint16_t flagBitmap = 1;
const uint16_t flagTruncated = 2;

/* the palette: the Electra One's named colours (the Lua globals) and the control's
 * background */
const uint8_t paletteNone = 0xFF;
const uint8_t paletteBackground = 16;
const uint32_t namedColours[] = { 0xFFFFFF, 0xF45C51, 0xF49500, 0x529DEC, 0x03A598, 0xC44795 };

uint8_t paletteOf(uint32_t rgb)
{
    for (uint8_t i = 0; i < sizeof namedColours / sizeof namedColours[0]; i++) {
        if (namedColours[i] == rgb) {
            return i;
        }
    }
    return paletteNone;
}

uint32_t rgb888Of565(uint32_t c)
{
    unsigned r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, b = c & 0x1F;
    return ((r << 3) | (r >> 2)) << 16 | ((g << 2) | (g >> 4)) << 8 | ((b << 3) | (b >> 2));
}

/* little-endian */
class Writer
{
public:
    std::string out;

    void u8(uint8_t v)
    {
        out += (char)v;
    }
    void u16(uint16_t v)
    {
        u8(v & 0xFF);
        u8(v >> 8);
    }
    void u32(uint32_t v)
    {
        u16(v & 0xFFFF);
        u16(v >> 16);
    }
    void f32(float v)
    {
        uint32_t bits;
        memcpy(&bits, &v, sizeof bits);
        u32(bits);
    }
    void pad()
    {
        while (out.size() % 4) {
            u8(0);
        }
    }
    /* an op: its header now, its length written by end() */
    size_t begin(uint16_t opcode)
    {
        u16(opcode);
        u16(0);
        size_t at = out.size();
        u32(0);
        return at;
    }
    void end(size_t at)
    {
        pad();
        uint32_t length = (uint32_t)(out.size() - at - 4);
        for (int i = 0; i < 4; i++) {
            out[at + i] = (char)((length >> (8 * i)) & 0xFF);
        }
    }
};

/* a recorded graphics call */
struct Call {
    uint16_t op;
    float v[6];
    uint32_t colour; /* opSetColour, opSetTextBackground: 0xRRGGBB */
    /* opText */
    std::string text;
    int width = 0;
    uint8_t align = 0, face = 0, size = 0, spacing = 0;
};

/* so many calls are kept at most (a runaway script); the rest are dropped
 * and the frame says so */
const size_t hardLimit = 1u << 20;

class Recorder : public LuaGraphicsRecorder
{
public:
    std::vector<Call> calls;
    size_t drawing = 0; /* the drawing calls among them */
    bool truncated = false;

    void setColour(uint32_t rgb) override
    {
        Call c = {};
        c.op = opSetColour;
        c.colour = rgb;
        add(c, false);
    }
    void setBackgroundColour(uint32_t rgb) override
    {
        Call c = {};
        c.op = opSetTextBackground;
        c.colour = rgb;
        add(c, false);
    }
    void pixel(int x, int y) override
    {
        shape(opPixel, { (float)x, (float)y });
    }
    void line(int x1, int y1, int x2, int y2) override
    {
        shape(opLine, { (float)x1, (float)y1, (float)x2, (float)y2 });
    }
    void rect(bool fill, int x, int y, int width, int height) override
    {
        shape(fill ? opFillRect : opRect, { (float)x, (float)y, (float)width, (float)height });
    }
    void roundRect(bool fill, int x, int y, int width, int height, int radius) override
    {
        shape(fill ? opFillRoundRect : opRoundRect,
              { (float)x, (float)y, (float)width, (float)height, (float)radius });
    }
    void triangle(bool fill, int x1, int y1, int x2, int y2, int x3, int y3) override
    {
        shape(fill ? opFillTriangle : opTriangle,
              { (float)x1, (float)y1, (float)x2, (float)y2, (float)x3, (float)y3 });
    }
    void ellipse(bool fill, int x, int y, int radiusX, int radiusY) override
    {
        shape(fill ? opFillEllipse : opEllipse,
              { (float)x, (float)y, (float)radiusX, (float)radiusY });
    }
    void curve(int x, int y, int radius, int segment) override
    {
        shape(opFillCurve, { (float)x, (float)y, (float)radius, (float)(segment & 3) });
    }
    void arc(double x, double y, double radius, double fromDegrees, double toDegrees,
             double thickness) override
    {
        shape(opArc, { (float)x, (float)y, (float)radius, (float)fromDegrees, (float)toDegrees,
                       (float)thickness });
    }
    void print(int x, int y, const char *text, size_t length, int width, int align, int face,
               int size, int spacing) override
    {
        Call c = {};
        c.op = opText;
        c.v[0] = (float)x;
        c.v[1] = (float)y;
        /* as printText takes it: up to the first NUL */
        c.text.assign(text, strnlen(text, length));
        c.width = width;
        c.align = (uint8_t)align;
        c.face = (uint8_t)face;
        c.size = (uint8_t)size;
        c.spacing = (uint8_t)spacing;
        add(c, true);
    }

private:
    void shape(uint16_t op, std::initializer_list<float> values)
    {
        Call c = {};
        c.op = op;
        int i = 0;
        for (float v : values) {
            c.v[i++] = v;
        }
        add(c, true);
    }
    void add(const Call &c, bool draws)
    {
        if (calls.size() >= hardLimit) {
            truncated = true;
            return;
        }
        calls.push_back(c);
        if (draws) {
            drawing++;
        }
    }
};

/* the face printText uses (TextUser::fontFor, private there) */
const FontFace &faceFor(uint8_t size, uint8_t face, uint8_t spacing)
{
    return fontUser[spacing < 2 ? spacing : 0][face < 2 ? face : 0][size < 4 ? size : 1];
}

uint16_t glyphIndex(uint8_t ch)
{
    return (ch >= fontFirstGlyph && ch <= fontLastGlyph) ? ch - fontFirstGlyph : 0;
}

void writeColour(Writer &w, uint16_t op, uint32_t rgb, uint8_t palette)
{
    size_t at = w.begin(op);
    w.u32(0xFF000000u | (rgb & 0xFFFFFF));
    w.u8(palette);
    w.end(at);
}

void writeText(Writer &w, const Call &c)
{
    const FontFace &font = faceFor(c.size, c.face, c.spacing);
    int family = 0, weight = 400, pixels = font.cell - 1;
    if (!hostDescribeFace(font, family, weight, pixels)) {
        family = 0, weight = 400, pixels = font.cell - 1;
    }
    /* TextAtlas::drawString's layout, in its uint16_t arithmetic */
    const uint16_t width = (uint16_t)c.width;
    uint16_t textWidth = 0;
    for (char ch : c.text) {
        textWidth += font.glyph[glyphIndex((uint8_t)ch)].advance;
    }
    if (textWidth > width) {
        textWidth = width;
    }
    uint16_t xPosition = 0;
    if (c.align == (uint8_t)TextAlign::center) {
        xPosition = (uint16_t)((width - textWidth) / 2);
    } else if (c.align == (uint8_t)TextAlign::right) {
        xPosition = (uint16_t)(width - textWidth);
    }
    size_t at = w.begin(opText);
    w.f32(c.v[0]);
    w.f32(c.v[1]);
    w.f32((float)c.width);
    w.u8(c.align);
    w.u8(c.face);
    w.u8(c.size);
    w.u8(c.spacing);
    w.f32((float)font.baseline);
    w.f32((float)font.cell);
    w.u16((uint16_t)family);
    w.u16((uint16_t)weight);
    w.f32((float)pixels);
    w.f32((float)textWidth);
    w.u32((uint32_t)c.text.size());
    uint16_t pen = 0;
    for (char ch : c.text) {
        w.f32((float)(uint16_t)(xPosition + pen));
        pen += font.glyph[glyphIndex((uint8_t)ch)].advance;
    }
    w.out += c.text;
    w.end(at);
}

void writeHeader(Writer &w, int width, int height, uint32_t ops, uint16_t flags)
{
    w.u8('E');
    w.u8('D');
    w.u8(formatVersion);
    w.u8(headerLength);
    w.u16((uint16_t)width);
    w.u16((uint16_t)height);
    w.u32(ops);
    w.u16(flags);
    w.u16(0);
}

/* The script's own panel colour: the colour of its first drawing when that
 * is a fill covering the whole control (fillRect or fillRoundRect from 0,0
 * at full size) in a dark colour (every channel at most 0x30: a panel, not
 * a lit button filling itself with an accent). Euclidean fills its cards
 * with 0x101010 or 0x000000 this way. 0xFFFFFFFF (none) otherwise. */
uint32_t panelColour(const Recorder &recorder, int width, int height)
{
    const uint32_t none = 0xFFFFFFFF;
    uint32_t colour = 0xFFFFFF; /* a paint starts in white */
    for (const Call &c : recorder.calls) {
        switch (c.op) {
            case opSetColour:
                colour = c.colour & 0xFFFFFF;
                continue;
            case opSetTextBackground:
            case opSave:
            case opRestore:
            case opClipRect:
                continue;
            case opFillRect:
            case opFillRoundRect: {
                bool covers = c.v[0] <= 0 && c.v[1] <= 0 && c.v[0] + c.v[2] >= width
                              && c.v[1] + c.v[3] >= height;
                bool dark = ((colour >> 16) & 0xFF) <= 0x30 && ((colour >> 8) & 0xFF) <= 0x30
                            && (colour & 0xFF) <= 0x30;
                return covers && dark ? colour : none;
            }
            default:
                return none;
        }
    }
    return none;
}

/* the ops of the calls; the count goes into the header */
std::string encodeCalls(const Recorder &recorder, int width, int height, uint32_t background)
{
    Writer w;
    writeHeader(w, width, height, 0, recorder.truncated ? flagTruncated : 0);
    uint32_t ops = 0;
    /* the control cleared to its background first, as CustomControl::paint
     * does; then the colour a paint starts with (white: there is no
     * window's state to inherit) */
    writeColour(w, opClear, background, paletteBackground);
    writeColour(w, opSetColour, 0xFFFFFF, paletteOf(0xFFFFFF));
    ops += 2;
    const uint32_t panel = panelColour(recorder, width, height);
    for (const Call &c : recorder.calls) {
        size_t at;
        switch (c.op) {
            case opSetColour:
            case opSetTextBackground:
                /* the control's background colour (black) and the script's
                 * own panel colour are tagged BACKGROUND too, so a host's
                 * theme can remap them */
                writeColour(w,
                            c.op,
                            c.colour,
                            ((c.colour & 0xFFFFFF) == (background & 0xFFFFFF)
                             || (c.colour & 0xFFFFFF) == panel)
                                ? paletteBackground
                                : paletteOf(c.colour));
                break;
            case opText:
                writeText(w, c);
                break;
            case opFillCurve:
                at = w.begin(c.op);
                w.f32(c.v[0]);
                w.f32(c.v[1]);
                w.f32(c.v[2]);
                w.u32((uint32_t)c.v[3]);
                w.end(at);
                break;
            default: {
                int n = 0;
                switch (c.op) {
                    case opPixel:
                        n = 2;
                        break;
                    case opLine:
                    case opRect:
                    case opFillRect:
                    case opEllipse:
                    case opFillEllipse:
                        n = 4;
                        break;
                    case opRoundRect:
                    case opFillRoundRect:
                        n = 5;
                        break;
                    default: /* triangles, arcs */
                        n = 6;
                        break;
                }
                at = w.begin(c.op);
                for (int i = 0; i < n; i++) {
                    w.f32(c.v[i]);
                }
                w.end(at);
                break;
            }
        }
        ops++;
    }
    for (int i = 0; i < 4; i++) {
        w.out[8 + i] = (char)((ops >> (8 * i)) & 0xFF);
    }
    return w.out;
}

/* the calls drawn by the 1x renderer onto an off-screen canvas (the
 * display memory's SDRAM_PAGE_8, which only the display benchmark uses),
 * read back as ARGB; the window's canvas, active window and colours are
 * put back afterwards */
std::vector<uint32_t> rasterise(const Recorder &recorder, int width, int height,
                                uint32_t background565)
{
    auto &screen = Hardware::screen;
    const uint32_t canvas = screen.getCanvasAddress();
    const uint16_t windowX = screen.getActiveWindowX(), windowY = screen.getActiveWindowY();
    const uint16_t windowW = screen.getActiveWindowWidth(),
                   windowH = screen.getActiveWindowHeight();
    const uint32_t colour = screen.Geometry::getColour();
    const uint32_t textBackground = screen.user().getTextBackgroundColour();
    const uint32_t target = SDRAM_PAGE_8;
    {
        /* nothing of it reaches a hi-res display */
        HiResGraphics::Suppress quiet(true);
        screen.setCanvasAddress(target);
        screen.setActiveWindowPosition(0, 0);
        screen.setActiveWindowSize((uint16_t)width, (uint16_t)height);
        screen.setColour(background565);
        screen.fillRect(0, 0, (uint16_t)width, (uint16_t)height);
        screen.setColour(Colours888::toRGB565(0xFFFFFF));
        screen.user().setTextBackgroundColour(0);
        for (const Call &c : recorder.calls) {
            const float *v = c.v;
            auto u = [](float f) { return (uint16_t)(int)f; };
            switch (c.op) {
                case opSetColour:
                    screen.setColour(Colours888::toRGB565(c.colour));
                    break;
                case opSetTextBackground:
                    screen.user().setTextBackgroundColour(Colours888::toRGB565(c.colour));
                    break;
                case opPixel:
                    screen.drawPixel(u(v[0]), u(v[1]));
                    break;
                case opLine:
                    screen.drawLine(u(v[0]), u(v[1]), u(v[2]), u(v[3]));
                    break;
                case opRect:
                    screen.drawRect(u(v[0]), u(v[1]), u(v[2]), u(v[3]));
                    break;
                case opFillRect:
                    screen.fillRect(u(v[0]), u(v[1]), u(v[2]), u(v[3]));
                    break;
                case opRoundRect:
                    screen.drawRoundRect(u(v[0]), u(v[1]), u(v[2]), u(v[3]), u(v[4]));
                    break;
                case opFillRoundRect:
                    screen.fillRoundRect(u(v[0]), u(v[1]), u(v[2]), u(v[3]), u(v[4]));
                    break;
                case opTriangle:
                    screen.drawTriangle(u(v[0]), u(v[1]), u(v[2]), u(v[3]), u(v[4]), u(v[5]));
                    break;
                case opFillTriangle:
                    screen.fillTriangle(u(v[0]), u(v[1]), u(v[2]), u(v[3]), u(v[4]), u(v[5]));
                    break;
                case opEllipse:
                    screen.drawElipse(u(v[0]), u(v[1]), u(v[2]), u(v[3]));
                    break;
                case opFillEllipse:
                    screen.fillElipse(u(v[0]), u(v[1]), u(v[2]), u(v[3]));
                    break;
                case opFillCurve:
                    screen.fillCurve(u(v[0]), u(v[1]), u(v[2]), (uint8_t)v[3]);
                    break;
                case opArc:
                    luaGraphicsDrawArc(v[0], v[1], v[2], v[3], v[4], v[5]);
                    break;
                case opText:
                    screen.user().printText(u(v[0]), u(v[1]), c.text.c_str(), (uint16_t)c.width,
                                            (TextAlign)c.align, screen.Geometry::getColour(),
                                            (TextSize)c.size, (TextFace)c.face,
                                            (TextSpacing)c.spacing);
                    break;
                default:
                    break;
            }
        }
        screen.setCanvasAddress(canvas);
        screen.setActiveWindowPosition(windowX, windowY);
        screen.setActiveWindowSize(windowW, windowH);
        screen.setColour(colour);
        screen.user().setTextBackgroundColour(textBackground);
    }
    std::vector<uint32_t> pixels((size_t)width * height);
    const uint8_t *memory = hostDisplayMemory();
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            const uint32_t address = target + ((uint32_t)y * SCREEN_WIDTH + x) * 2;
            const uint16_t c = memory[address] | (memory[address + 1] << 8);
            pixels[(size_t)y * width + x] = 0xFF000000u | rgb888Of565(c);
        }
    }
    return pixels;
}

std::string encodeBitmap(int width, int height, const std::vector<uint32_t> &pixels)
{
    Writer w;
    writeHeader(w, width, height, 1, flagBitmap);
    w.out.reserve(64 + pixels.size() * 4);
    size_t at = w.begin(opBitmap);
    w.f32(0);
    w.f32(0);
    w.f32((float)width);
    w.f32((float)height);
    w.u32((uint32_t)width);
    w.u32((uint32_t)height);
    w.u32(1); /* ARGB32 */
    for (uint32_t p : pixels) {
        w.u32(p);
    }
    w.end(at);
    return w.out;
}

/* the context of a slot (1-72) with a preset, and its control */
const Control *findControl(int slot, int controlId)
{
    if (slot < 1 || slot > 72 || controlId <= 0 || controlId >= 0x4000) {
        return nullptr;
    }
    PresetContext *context =
        presetContexts().find((uint8_t)((slot - 1) / 12), (uint8_t)((slot - 1) % 12));
    if (!context || !context->preset || !context->preset->isValid() || !context->L) {
        return nullptr;
    }
    const Control &control = context->preset->getControl((uint16_t)controlId);
    return control.isValid() ? &control : nullptr;
}

HostWidgetRepaintHook repaintHook = nullptr;

/* where each touch went down: slot, control, touch id -> x, y */
std::map<uint64_t, std::pair<int, int>> touchDown;

} // namespace

/* --- the firmware's hook (luaControl.cpp: control:repaint()) --- */

void hostControlRepaint(int slot, uint16_t controlId)
{
    if (repaintHook) {
        repaintHook(slot, controlId);
    }
}

void hostSetWidgetRepaintHook(HostWidgetRepaintHook hook)
{
    repaintHook = hook;
}

int hostWidgetRecord(int slot, int controlId, int opCap, HostWidgetFrame *frame)
{
    const Control *control = findControl(slot, controlId);
    if (!control) {
        return -1;
    }
    if (!hasPaintCallback(*control)) {
        return -2;
    }
    const Rectangle bounds = control->getBounds();
    int width = bounds.getWidth(), height = bounds.getHeight();
    width = width < 0 ? 0 : (width > SCREEN_WIDTH ? SCREEN_WIDTH : width);
    height = height < 0 ? 0 : (height > SCREEN_HEIGHT ? SCREEN_HEIGHT : height);

    Recorder recorder;
    {
        LuaGraphicsRecorder *previous = luaGraphicsRecorder;
        luaGraphicsRecorder = &recorder;
        runPaintCallback(*control);
        luaGraphicsRecorder = previous;
    }
    frame->page = control->getPageId();
    frame->ops = (int)recorder.drawing;
    const uint32_t background565 = LookAndFeel::backgroundColour;
    if (opCap > 0 && recorder.drawing > (size_t)opCap && width > 0 && height > 0) {
        frame->bitmap = true;
        frame->list = encodeBitmap(width, height, rasterise(recorder, width, height,
                                                            background565));
    } else {
        frame->bitmap = false;
        frame->list = encodeCalls(recorder, width, height, rgb888Of565(background565));
    }
    return 0;
}

int hostWidgetTouch(int slot, int controlId, int type, int x, int y, int id)
{
    const Control *control = findControl(slot, controlId);
    if (!control) {
        return -1;
    }
    if (!hasTouchCallback(*control)) {
        return -2;
    }
    const uint64_t key = ((uint64_t)slot << 32) | ((uint64_t)controlId << 8) | (uint8_t)id;
    if (type == 1) {
        touchDown[key] = { x, y };
    }
    auto down = touchDown.find(key);
    const int downX = down != touchDown.end() ? down->second.first : x;
    const int downY = down != touchDown.end() ? down->second.second : y;
    runTouchCallback(*control, type, id, x, y, downX, downY);
    /* the gesture's last event: a tap's CLICK or DOUBLECLICK follows its UP
     * and still reads where it went down */
    if (type == 5 || type == 6) {
        touchDown.erase(key);
    }
    return 0;
}

/* knob turns given in knob steps (events 4 and 5): what the unit's
 * ChangeAccumulator makes of them for the control's value on that knob,
 * one accumulator per slot, control and knob as one per component there */
typedef ChangeAccumulator<POT_SWEEP_COUNTS, POT_ENCODER_DETENT_COUNTS> KnobAccumulator;
std::map<uint64_t, KnobAccumulator> knobAccumulators;

int hostWidgetPot(int slot, int controlId, int pot, int event, int delta)
{
    const Control *control = findControl(slot, controlId);
    if (!control) {
        return -1;
    }
    bool input = false;
    for (const auto &entry : control->inputs) {
        if (entry.getPotId() == pot) {
            input = true;
        }
    }
    if (!input) {
        return -3;
    }
    const uint64_t knobKey = ((uint64_t)slot << 32) | ((uint64_t)controlId << 8) | (uint8_t)pot;
    if (event == 4 || event == 5) {
        /* a turn in knob steps (1/64 turn, fine 1/512) through the scaling a
         * turn of the unit's knob gets (PotBroadcaster -> computeRate): the
         * value the knob drives (CustomControl::handleForPot: its input's)
         * spans its range in POT_SWEEP_DEGREES, or steps once per
         * POT_ENCODER_DETENT_DEGREES when it is short or absent */
        if (!hasPotCallback(*control)) {
            return -2;
        }
        uint8_t handle = 0;
        for (const auto &entry : control->inputs) {
            if (entry.getPotId() == pot) {
                handle = entry.getValueId();
            }
        }
        const bool hasValue = handle < control->values.size();
        const uint16_t numValues = hasValue ? control->getValue(handle).getPotSteps() : 0;
        const float sensitivity =
            hasValue ? control->getValue(handle).getSensitivity() : ControlValue::DefaultSensitivity;
        const int32_t perStep = POT_COUNTS_PER_REVOLUTION / ((event == 5) ? 512 : 64);
        int32_t counts = delta * perStep;
        int32_t change = 0;
        KnobAccumulator &rate = knobAccumulators[knobKey];
        while (counts != 0) {
            const int32_t chunk = counts > 4096 ? 4096 : (counts < -4096 ? -4096 : counts);
            change += rate.compute((int16_t)chunk, numValues, sensitivity, false);
            counts -= chunk;
        }
        if (change != 0) {
            runPotCallback(*control, (uint8_t)pot, LuaPotEvent::change,
                           (int16_t)(change > 32767 ? 32767 : (change < -32768 ? -32768 : change)));
        }
        return 0;
    }
    const LuaPotEvent kind = (LuaPotEvent)event;
    if (kind == LuaPotEvent::touchUp) {
        /* the unit forgets the movement banked towards the next step at a
         * touch's end (PotBroadcaster: resetStepCount) */
        knobAccumulators.erase(knobKey);
    }
    /* CustomControl::handlePotTouch: a touch callback takes the touches
     * over; without one the turn callback hears them */
    if (kind != LuaPotEvent::change && hasPotTouchCallback(*control)) {
        runPotTouchCallback(*control, (uint8_t)pot, kind);
        return 0;
    }
    if (!hasPotCallback(*control)) {
        return -2;
    }
    runPotCallback(*control, (uint8_t)pot, kind,
                   kind == LuaPotEvent::change ? (int16_t)delta : (int16_t)0);
    return 0;
}

int hostWidgetSwitch(int slot, int controlId, int pot, bool down)
{
    const Control *control = findControl(slot, controlId);
    if (!control) {
        return -1;
    }
    bool input = false;
    for (const auto &entry : control->inputs) {
        if (entry.getPotId() == pot) {
            input = true;
        }
    }
    if (!input) {
        return -3;
    }
    if (!hasSwitchCallback(*control)) {
        return -2;
    }
    /* as a knob's push (hostSurfaceSwitchPot), whatever page it is on */
    SurfaceOrigin::Scope origin(SurfaceOrigin::sysex);
    runSwitchCallback(*control, (uint8_t)pot, down);
    return 0;
}
