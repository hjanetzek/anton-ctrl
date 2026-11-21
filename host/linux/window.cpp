/*
 * window.cpp - the SDL2 window (see window.h).
 *
 * The window is drawn in software into one RGB888 picture at the logical
 * size (the panel and the screen), uploaded as a texture and scaled to the
 * window with the aspect kept. The screen part is the firmware's frame,
 * fetched when the firmware thread has published a newer one.
 *
 * Mouse:
 *   left button on the screen   touch (down, move, up)
 *   left button on a knob       knob touch while held; dragging up/down
 *                               turns it (Shift: fine)
 *   wheel over a knob           turn it (Shift: fine)
 *   left button on a button     press while held
 * Keys:
 *   1-6, Q W E R T Y            knobs 1-6 (top row), 7-12 (bottom row):
 *                               select, touched while the key is down
 *   arrows, wheel elsewhere     turn the selected knob (Shift: fine)
 *   F1 F2 F3                    left top, middle, bottom button
 *   F4 F5 F6                    right top, middle, bottom button
 *   F12                         a PNG of the window (window-N.png)
 *   Ctrl+Q                      quit
 */
#include "window.h"
#include "control.h"
#include "hostapi.h"
#include "hosthires.h"

#include <SDL.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <math.h>
#include <mutex>
#include <stdio.h>
#include <string.h>
#include <vector>


const char windowHelp[] =
    "window: mouse on the screen = touch; on a knob = knob touch, drag up/down or wheel = turn;\n"
    "  on a button = press. Keys 1-6, Q-Y = knobs 1-12 (held = touched), arrows = turn the\n"
    "  selected knob, Shift = fine steps; F1-F3 left buttons (top to bottom), F4-F6 right\n"
    "  buttons; F12 = window-N.png; Ctrl+Q = quit\n";

/* --- the panel's geometry, in logical pixels --- */

static const int screenW = 1024, screenH = 600;
static const int screenX = 140, screenY = 40;
static const int logicalW = screenX * 2 + screenW;  /* 1304 */
static const int logicalH = screenY + screenH + 230; /* 870 */
static const int knobRadius = 34;
static const int buttonW = 80, buttonH = 56;

static void knobCentre(int knob, int &x, int &y)
{
    int column = knob % 6, row = knob / 6;
    x = screenX + (int)((column + 0.5) * screenW / 6);
    y = screenY + screenH + 60 + row * 100;
}

static void buttonRect(int button, int &x, int &y)
{
    /* 0-2 left top to bottom, 3-5 right top to bottom, beside the screen */
    int column = button / 3, row = button % 3;
    x = column == 0 ? (screenX - buttonW) / 2 : screenX + screenW + (screenX - buttonW) / 2;
    y = screenY + 60 + row * (screenH - 120 - buttonH) / 2;
}

/* --- drawing into the RGB888 picture --- */

/* sized in windowOpen(): a static initialiser's allocation would count as
 * the firmware's heap (hostmemory.cpp) */
static std::vector<uint8_t> picture;

static inline void put(int x, int y, uint32_t rgb)
{
    if (x < 0 || y < 0 || x >= logicalW || y >= logicalH) {
        return;
    }
    uint8_t *p = &picture[((size_t)y * logicalW + x) * 3];
    p[0] = rgb >> 16;
    p[1] = rgb >> 8;
    p[2] = rgb;
}

static void fillRect(int x, int y, int w, int h, uint32_t rgb)
{
    for (int j = y; j < y + h; j++) {
        for (int i = x; i < x + w; i++) {
            put(i, j, rgb);
        }
    }
}

static void disc(int cx, int cy, int r, uint32_t rgb)
{
    for (int dy = -r; dy <= r; dy++) {
        int w = (int)sqrt((double)r * r - dy * dy);
        for (int dx = -w; dx <= w; dx++) {
            put(cx + dx, cy + dy, rgb);
        }
    }
}

static void ring(int cx, int cy, int r, int thickness, uint32_t rgb)
{
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 <= r * r && d2 > (r - thickness) * (r - thickness)) {
                put(cx + dx, cy + dy, rgb);
            }
        }
    }
}

static void line(int x0, int y0, int x1, int y1, int thickness, uint32_t rgb)
{
    int steps = (int)fmax(fabs((double)(x1 - x0)), fabs((double)(y1 - y0)));
    for (int i = 0; i <= steps; i++) {
        int x = x0 + (steps ? (x1 - x0) * i / steps : 0);
        int y = y0 + (steps ? (y1 - y0) * i / steps : 0);
        disc(x, y, thickness / 2, rgb);
    }
}

static std::vector<uint16_t> panelFrame;
static uint64_t panelGeneration = 0;

static void compose(const HostPanelState &state, int selectedKnob)
{
    fillRect(0, 0, logicalW, logicalH, 0x1C1C1E);
    /* the screen, with a bezel */
    fillRect(screenX - 4, screenY - 4, screenW + 8, screenH + 8, 0x050505);
    for (int y = 0; y < screenH; y++) {
        uint8_t *p = &picture[((size_t)(screenY + y) * logicalW + screenX) * 3];
        const uint16_t *s = &panelFrame[(size_t)y * screenW];
        for (int x = 0; x < screenW; x++, p += 3) {
            uint16_t c = s[x];
            uint8_t r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, b = c & 0x1F;
            p[0] = (r << 3) | (r >> 2);
            p[1] = (g << 2) | (g >> 4);
            p[2] = (b << 3) | (b >> 2);
        }
    }
    if (state.touching) {
        ring(screenX + state.touchX, screenY + state.touchY, 12, 2, 0xFFD000);
    }
    /* the knobs: a dark cap, a pointer at the angle, a ring when touched,
     * a dot under the selected one */
    for (int k = 0; k < 12; k++) {
        int cx, cy;
        knobCentre(k, cx, cy);
        bool touched = state.knobTouched & (1 << k);
        disc(cx, cy, knobRadius, 0x3A3A3E);
        disc(cx, cy, knobRadius - 6, 0x2A2A2E);
        double angle = state.knobAngle[k] * 2 * M_PI / 8192.0;
        line(cx, cy, cx + (int)((knobRadius - 8) * sin(angle)),
             cy - (int)((knobRadius - 8) * cos(angle)), 4, 0xE8E8E8);
        if (touched) {
            ring(cx, cy, knobRadius + 5, 3, 0x30A0FF);
        }
        if (k == selectedKnob) {
            disc(cx, cy + knobRadius + 12, 3, 0xE8E8E8);
        }
    }
    /* the buttons */
    for (int b = 0; b < 6; b++) {
        int x, y;
        buttonRect(b, x, y);
        bool down = state.buttons & (1 << b);
        fillRect(x, y, buttonW, buttonH, down ? 0xD0D0D0 : 0x3A3A3E);
        fillRect(x + 3, y + 3, buttonW - 6, buttonH - 6, down ? 0xF0F0F0 : 0x2A2A2E);
    }
}

/* --- the window --- */

static SDL_Window *window = nullptr;
static SDL_Renderer *renderer = nullptr;
static SDL_Texture *texture = nullptr;
/* the hi-res display (--hires N): drawn over the screen's place */
static SDL_Texture *hiresTexture = nullptr;
static std::vector<uint32_t> hiresFrame;
static uint64_t hiresGeneration = 0;
static int hiresN = 0;
static std::atomic<bool> open{ false };
static int selectedKnob = 0;
static int screenshots = 0;

/* the mouse's business */
enum class Grab { None, Screen, Knob, Button };
static Grab grab = Grab::None;
static int grabIndex = -1;
static int grabLastY = 0;

/* scripted events due later (winput click, key): pushed by the window
 * thread when their time comes, so the firmware keeps running meanwhile */
struct DelayedEvent {
    std::chrono::steady_clock::time_point due;
    SDL_Event event;
};
static std::mutex delayedLock;
static std::vector<DelayedEvent> delayed;

static void pushLater(const SDL_Event &e, int ms)
{
    std::lock_guard<std::mutex> guard(delayedLock);
    delayed.push_back({ std::chrono::steady_clock::now() + std::chrono::milliseconds(ms), e });
}

static void pushDue(void)
{
    std::lock_guard<std::mutex> guard(delayedLock);
    auto now = std::chrono::steady_clock::now();
    for (size_t i = 0; i < delayed.size();) {
        if (delayed[i].due <= now) {
            SDL_PushEvent(&delayed[i].event);
            delayed.erase(delayed.begin() + i);
        } else {
            i++;
        }
    }
}

/* the control port's requests, served by the window thread */
static std::mutex requestLock;
static std::condition_variable requestDone;
static std::string screenshotRequest, screenshotResult;
static bool screenshotPending = false;

bool windowIsOpen(void)
{
    return open;
}

bool windowOpen(double scale)
{
    picture.assign((size_t)logicalW * logicalH * 3, 0);
    panelFrame.assign((size_t)screenW * screenH, 0);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "window: SDL_Init: %s\n", SDL_GetError());
        return false;
    }
    /* not larger than the desktop (a hi-res window asks for N times) */
    SDL_Rect usable;
    bool hiresWanted = false;
#ifdef HOST_WITH_HIRES
    hiresWanted = hiresScale() > 0;
#endif
    if (hiresWanted && SDL_GetDisplayUsableBounds(0, &usable) == 0 && usable.w > 0
        && usable.h > 0) {
        double fit = fmin((double)usable.w / logicalW, (double)usable.h / logicalH);
        if (scale > fit) {
            scale = fit;
        }
    }
    window = SDL_CreateWindow("Electra One mk1", SDL_WINDOWPOS_UNDEFINED,
                              SDL_WINDOWPOS_UNDEFINED, (int)(logicalW * scale),
                              (int)(logicalH * scale), 0);	/* not resizable (for now) */
    if (!window) {
        fprintf(stderr, "window: SDL_CreateWindow: %s\n", SDL_GetError());
        return false;
    }
    renderer = SDL_CreateRenderer(window, -1, 0);
    if (!renderer) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer) {
        fprintf(stderr, "window: SDL_CreateRenderer: %s\n", SDL_GetError());
        return false;
    }
    /* no SDL_RenderSetLogicalSize: SDL (sdl2-compat on SDL3 in particular)
     * would then convert mouse coordinates itself, and toLogical() would
     * scale them a second time. viewport() is the one mapping, used for
     * drawing and for input alike. */
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING,
                                logicalW, logicalH);
    if (!texture) {
        fprintf(stderr, "window: SDL_CreateTexture: %s\n", SDL_GetError());
        return false;
    }
#ifdef HOST_WITH_HIRES
    hiresN = hiresScale();
    if (hiresN > 0) {
        hiresFrame.assign((size_t)screenW * hiresN * screenH * hiresN, 0xFF000000u);
        hiresTexture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                         SDL_TEXTUREACCESS_STREAMING, screenW * hiresN,
                                         screenH * hiresN);
        if (!hiresTexture) {
            fprintf(stderr, "window: SDL_CreateTexture (hi-res): %s\n", SDL_GetError());
            return false;
        }
    }
#endif
    open = true;
    fprintf(stderr, "host: window %dx%d (scale %.2f, video driver %s)\n%s",
            (int)(logicalW * scale), (int)(logicalH * scale), scale,
            SDL_GetCurrentVideoDriver(), windowHelp);
    return true;
}

void windowClose(void)
{
    open = false;
    if (texture) {
        SDL_DestroyTexture(texture);
    }
    if (hiresTexture) {
        SDL_DestroyTexture(hiresTexture);
    }
    if (renderer) {
        SDL_DestroyRenderer(renderer);
    }
    if (window) {
        SDL_DestroyWindow(window);
    }
    SDL_Quit();
}

/* which part of the panel is at logical x, y */
static Grab hit(int x, int y, int &index)
{
    if (x >= screenX && x < screenX + screenW && y >= screenY && y < screenY + screenH) {
        index = -1;
        return Grab::Screen;
    }
    for (int k = 0; k < 12; k++) {
        int cx, cy;
        knobCentre(k, cx, cy);
        if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= (knobRadius + 6) * (knobRadius + 6)) {
            index = k;
            return Grab::Knob;
        }
    }
    for (int b = 0; b < 6; b++) {
        int bx, by;
        buttonRect(b, bx, by);
        if (x >= bx && x < bx + buttonW && y >= by && y < by + buttonH) {
            index = b;
            return Grab::Button;
        }
    }
    index = -1;
    return Grab::None;
}

static void queue(HostInputEvent::Type type, int a, int b = 0, int c = 0)
{
    HostInputEvent e;
    e.type = type;
    e.a = a;
    e.b = b;
    e.c = c;
    hostInputQueue(e);
}

static int stepFor(bool fine)
{
    return fine ? hostKnobFineStep : hostKnobStep;
}

static void mouseDown(int x, int y)
{
    grab = hit(x, y, grabIndex);
    switch (grab) {
        case Grab::Screen:
            queue(HostInputEvent::TouchDown, x - screenX, y - screenY);
            break;
        case Grab::Knob:
            selectedKnob = grabIndex;
            grabLastY = y;
            queue(HostInputEvent::PotTouch, grabIndex, 1);
            break;
        case Grab::Button:
            queue(HostInputEvent::Button, grabIndex, 1);
            break;
        default:
            break;
    }
}

static void mouseMove(int x, int y, bool fine)
{
    if (grab == Grab::Screen) {
        queue(HostInputEvent::TouchMove, x - screenX, y - screenY);
    } else if (grab == Grab::Knob) {
        /* up turns clockwise: a step per 4 pixels (fine: an eighth) */
        int dy = grabLastY - y;
        if (dy / 4 != 0) {
            queue(HostInputEvent::Pot, grabIndex, (dy / 4) * stepFor(fine) / 4, 0);
            grabLastY -= (dy / 4) * 4;
        }
    }
}

static void mouseUp(void)
{
    switch (grab) {
        case Grab::Screen:
            queue(HostInputEvent::TouchUp, 0);
            break;
        case Grab::Knob:
            queue(HostInputEvent::PotTouch, grabIndex, 0);
            break;
        case Grab::Button:
            queue(HostInputEvent::Button, grabIndex, 0);
            break;
        default:
            break;
    }
    grab = Grab::None;
}

static int knobForKey(SDL_Keycode key)
{
    static const SDL_Keycode keys[12] = { SDLK_1, SDLK_2, SDLK_3, SDLK_4, SDLK_5, SDLK_6,
                                          SDLK_q, SDLK_w, SDLK_e, SDLK_r, SDLK_t, SDLK_y };
    for (int i = 0; i < 12; i++) {
        if (keys[i] == key) {
            return i;
        }
    }
    /* German layout: Z where Y is */
    return key == SDLK_z ? 11 : -1;
}

static void key(const SDL_KeyboardEvent &e)
{
    bool down = e.type == SDL_KEYDOWN;
    SDL_Keycode k = e.keysym.sym;
    bool fine = e.keysym.mod & KMOD_SHIFT;
    if (down && k == SDLK_q && (e.keysym.mod & KMOD_CTRL)) {
        quitRequested = true;
        return;
    }
    int knob = knobForKey(k);
    if (knob >= 0) {
        if (!e.repeat) {
            if (down) {
                selectedKnob = knob;
            }
            queue(HostInputEvent::PotTouch, knob, down ? 1 : 0);
        }
        return;
    }
    if (k >= SDLK_F1 && k <= SDLK_F6) {
        if (!e.repeat) {
            queue(HostInputEvent::Button, k - SDLK_F1, down ? 1 : 0);
        }
        return;
    }
    if (!down) {
        return;
    }
    if (k == SDLK_UP || k == SDLK_RIGHT) {
        queue(HostInputEvent::Pot, selectedKnob, stepFor(fine), 1);
    } else if (k == SDLK_DOWN || k == SDLK_LEFT) {
        queue(HostInputEvent::Pot, selectedKnob, -stepFor(fine), 1);
    } else if (k == SDLK_F12) {
        char file[64];
        snprintf(file, sizeof file, "window-%d.png", ++screenshots);
        if (hostWritePng(file, picture.data(), logicalW, logicalH)) {
            fprintf(stderr, "window: %s\n", file);
        }
    }
}

/* where the logical picture lies in the renderer's output (pixels): scaled
 * with its aspect kept, centred */
static void viewport(double &scale, double &ox, double &oy)
{
    int w, h;
    SDL_GetRendererOutputSize(renderer, &w, &h);
    scale = fmin((double)w / logicalW, (double)h / logicalH);
    ox = (w - logicalW * scale) / 2;
    oy = (h - logicalH * scale) / 2;
}

/* output pixels per window point (HiDPI: the output may be in pixels, mouse
 * events are in points) */
static void pointsToPixels(double &fx, double &fy)
{
    int w, h, ww, wh;
    SDL_GetRendererOutputSize(renderer, &w, &h);
    SDL_GetWindowSize(window, &ww, &wh);
    fx = (double)w / (ww ? ww : 1);
    fy = (double)h / (wh ? wh : 1);
}

/* window points to logical pixels */
static void toLogical(int wx, int wy, int &x, int &y)
{
    double scale, ox, oy, fx, fy;
    viewport(scale, ox, oy);
    pointsToPixels(fx, fy);
    x = (int)floor((wx * fx - ox) / scale);
    y = (int)floor((wy * fy - oy) / scale);
}

/* logical pixels to window points (the centre of the logical pixel) */
static void fromLogical(int x, int y, int &wx, int &wy)
{
    double scale, ox, oy, fx, fy;
    viewport(scale, ox, oy);
    pointsToPixels(fx, fy);
    wx = (int)floor((ox + (x + 0.5) * scale) / fx);
    wy = (int)floor((oy + (y + 0.5) * scale) / fy);
}

/* a logical rectangle in output pixels */
static SDL_FRect toOutput(double x, double y, double w, double h)
{
    double scale, ox, oy;
    viewport(scale, ox, oy);
    return SDL_FRect{ (float)(ox + x * scale), (float)(oy + y * scale), (float)(w * scale),
                      (float)(h * scale) };
}

static void handle(const SDL_Event &e)
{
    int x, y;
    switch (e.type) {
        case SDL_QUIT:
            quitRequested = true;
            break;
        case SDL_MOUSEBUTTONDOWN:
            if (e.button.button == SDL_BUTTON_LEFT) {
                toLogical(e.button.x, e.button.y, x, y);
                mouseDown(x, y);
            }
            break;
        case SDL_MOUSEMOTION:
            toLogical(e.motion.x, e.motion.y, x, y);
            mouseMove(x, y, SDL_GetModState() & KMOD_SHIFT);
            break;
        case SDL_MOUSEBUTTONUP:
            if (e.button.button == SDL_BUTTON_LEFT) {
                mouseUp();
            }
            break;
        case SDL_MOUSEWHEEL: {
            int mx, my, index;
            SDL_GetMouseState(&mx, &my);
            toLogical(mx, my, x, y);
            int knob = hit(x, y, index) == Grab::Knob ? index : selectedKnob;
            int clicks = e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1);
            if (clicks) {
                queue(HostInputEvent::Pot, knob,
                      clicks * stepFor(SDL_GetModState() & KMOD_SHIFT), 1);
            }
            break;
        }
        case SDL_KEYDOWN:
        case SDL_KEYUP:
            key(e.key);
            break;
        case SDL_USEREVENT: {
            /* a scripted wheel turn at a logical place (winput wheel) */
            int knob, index;
            int lx = (int)(intptr_t)e.user.data1 >> 16, ly = (int)(intptr_t)e.user.data1 & 0xFFFF;
            knob = hit(lx, ly, index) == Grab::Knob ? index : selectedKnob;
            queue(HostInputEvent::Pot, knob, e.user.code * stepFor((intptr_t)e.user.data2 != 0), 1);
            break;
        }
        default:
            break;
    }
}

void windowRun(void)
{
    auto lastDraw = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    while (!quitRequested) {
        pushDue();
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            handle(e);
        }
        auto now = std::chrono::steady_clock::now();
        bool screenshot;
        {
            std::lock_guard<std::mutex> guard(requestLock);
            screenshot = screenshotPending;
        }
        if (screenshot || now - lastDraw > std::chrono::milliseconds(16)) {
            lastDraw = now;
            hostPanelFetch(panelFrame.data(), &panelGeneration);
            compose(hostPanelState(), selectedKnob);
            SDL_UpdateTexture(texture, nullptr, picture.data(), logicalW * 3);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
            SDL_FRect whole = toOutput(0, 0, logicalW, logicalH);
            SDL_RenderCopyF(renderer, texture, nullptr, &whole);
#ifdef HOST_WITH_HIRES
            if (hiresTexture) {
                /* the screen's place, scaled like the panel: a window of N
                 * times the logical size shows every hi-res pixel (touch
                 * maps back through toLogical: divided by N) */
                if (hiresFetch(hiresFrame.data(), &hiresGeneration)) {
                    SDL_UpdateTexture(hiresTexture, nullptr, hiresFrame.data(),
                                      screenW * hiresN * 4);
                }
                SDL_FRect place = toOutput(screenX, screenY, screenW, screenH);
                SDL_RenderCopyF(renderer, hiresTexture, nullptr, &place);
                HostPanelState state = hostPanelState();
                if (state.touching) {
                    SDL_SetRenderDrawColor(renderer, 0xFF, 0xD0, 0x00, 255);
                    SDL_FRect mark = toOutput(screenX + state.touchX - 8,
                                              screenY + state.touchY - 8, 16, 16);
                    SDL_RenderDrawRectF(renderer, &mark);
                }
            }
#endif
            SDL_RenderPresent(renderer);
        }
        if (screenshot) {
            std::lock_guard<std::mutex> guard(requestLock);
            screenshotResult = hostWritePng(screenshotRequest.c_str(), picture.data(), logicalW,
                                            logicalH)
                                   ? ""
                                   : "error: cannot write " + screenshotRequest;
            screenshotPending = false;
            requestDone.notify_all();
        }
        SDL_Delay(2);
    }
}

std::string windowScreenshot(const char *file)
{
    if (!open) {
        return "error: no window";
    }
    std::unique_lock<std::mutex> guard(requestLock);
    screenshotRequest = file;
    screenshotPending = true;
    /* the window composes with the frame the firmware thread published, so
     * publish the current one first */
    guard.unlock();
    hostPanelPublish();
    guard.lock();
    if (!requestDone.wait_for(guard, std::chrono::seconds(2), [] { return !screenshotPending; })) {
        return "error: the window did not answer";
    }
    return screenshotResult;
}

/* winput click X Y [MS] | press X Y | release X Y | move X Y | wheel X Y N [fine]
 *        | key NAME | keydown NAME | keyup NAME   (X Y: logical window pixels) */
std::string windowInput(const char *arguments)
{
    if (!open) {
        return "error: no window";
    }
    char verb[16] = "", name[32] = "";
    int x = 0, y = 0, n = 0, fine = 0;
    sscanf(arguments, "%15s", verb);
    auto pushMouse = [&](Uint32 type, int lx, int ly, int later = 0) {
        SDL_Event e = {};
        int wx, wy;
        fromLogical(lx, ly, wx, wy);
        if (type == SDL_MOUSEMOTION) {
            e.type = type;
            e.motion.x = wx;
            e.motion.y = wy;
            e.motion.state = SDL_BUTTON_LMASK;
        } else {
            e.type = type;
            e.button.button = SDL_BUTTON_LEFT;
            e.button.state = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
            e.button.x = wx;
            e.button.y = wy;
        }
        if (later > 0) {
            pushLater(e, later);
        } else {
            SDL_PushEvent(&e);
        }
    };
    auto pushKey = [&](Uint32 type, const char *keyName, int later = 0) -> bool {
        SDL_Keycode k = SDL_GetKeyFromName(keyName);
        if (k == SDLK_UNKNOWN) {
            return false;
        }
        SDL_Event e = {};
        e.type = type;
        e.key.state = type == SDL_KEYDOWN ? SDL_PRESSED : SDL_RELEASED;
        e.key.keysym.sym = k;
        if (later > 0) {
            pushLater(e, later);
        } else {
            SDL_PushEvent(&e);
        }
        return true;
    };
    if (!strcmp(verb, "click") || !strcmp(verb, "press") || !strcmp(verb, "release")
        || !strcmp(verb, "move")) {
        n = 100;
        if (sscanf(arguments, "%*s %d %d %d", &x, &y, &n) < 2) {
            return "error: winput click|press|release|move X Y [MS]";
        }
        if (!strcmp(verb, "move")) {
            pushMouse(SDL_MOUSEMOTION, x, y);
        } else if (!strcmp(verb, "press")) {
            pushMouse(SDL_MOUSEBUTTONDOWN, x, y);
        } else if (!strcmp(verb, "release")) {
            pushMouse(SDL_MOUSEBUTTONUP, x, y);
        } else {
            pushMouse(SDL_MOUSEBUTTONDOWN, x, y);
            pushMouse(SDL_MOUSEBUTTONUP, x, y, n > 0 ? n : 1);
        }
        return "";
    }
    if (!strcmp(verb, "wheel")) {
        if (sscanf(arguments, "%*s %d %d %d %d", &x, &y, &n, &fine) < 3) {
            return "error: winput wheel X Y N [fine]";
        }
        /* SDL takes the wheel's place from the mouse state, which a pushed
         * event does not move: carried in a user event */
        SDL_Event e = {};
        e.type = SDL_USEREVENT;
        e.user.code = n;
        e.user.data1 = (void *)(intptr_t)((x << 16) | (y & 0xFFFF));
        e.user.data2 = (void *)(intptr_t)fine;
        SDL_PushEvent(&e);
        return "";
    }
    if (!strcmp(verb, "key") || !strcmp(verb, "keydown") || !strcmp(verb, "keyup")) {
        if (sscanf(arguments, "%*s %31s", name) != 1) {
            return "error: winput key NAME";
        }
        bool ok = true;
        if (strcmp(verb, "keyup")) {
            ok = pushKey(SDL_KEYDOWN, name);
        }
        if (ok && strcmp(verb, "keydown")) {
            /* a key: released 120 ms later */
            ok = pushKey(SDL_KEYUP, name, strcmp(verb, "key") ? 0 : 120);
        }
        return ok ? "" : std::string("error: unknown key ") + name;
    }
    return "error: winput click|press|release|move|wheel|key|keydown|keyup ...";
}

/* a pixel of the composed window, RRGGBB (read without a lock: a test aid,
 * the picture is redrawn 60 times a second and a pixel is 3 bytes) */
std::string windowPixel(int x, int y)
{
    if (!open || x < 0 || y < 0 || x >= logicalW || y >= logicalH) {
        return "error: wpixel X Y (0-1303, 0-869, window mode)";
    }
    const uint8_t *p = &picture[((size_t)y * logicalW + x) * 3];
    char reply[8];
    snprintf(reply, sizeof reply, "%02X%02X%02X", p[0], p[1], p[2]);
    return reply;
}
