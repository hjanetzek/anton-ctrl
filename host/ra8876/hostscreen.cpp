/*
 * hostscreen.cpp - what the panel shows: the main window of the display
 * (Hardware::screen), as RGB888 rows, a PNG file or one pixel. PNG writing
 * with zlib as in cynthian/port host/core/hostdisplay.cpp, at 11dc641.
 */
#include "Hardware.h"
#include "hostapi.h"
#include "hosthires.h"

#include <mutex>
#include <stdio.h>
#include <string.h>
#include <vector>
#include <zlib.h>

static const int panelWidth = 1024;
static const int panelHeight = 600;

static inline void rgb888(uint16_t c, uint8_t *out)
{
    uint8_t r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, b = c & 0x1F;
    out[0] = (uint8_t)((r << 3) | (r >> 2));
    out[1] = (uint8_t)((g << 2) | (g >> 4));
    out[2] = (uint8_t)((b << 3) | (b >> 2));
}

uint32_t hostPanelPixel(int x, int y)
{
    if (x < 0 || y < 0 || x >= panelWidth || y >= panelHeight) {
        return 0;
    }
    uint8_t c[3];
    rgb888(Hardware::screen.hostPanelPixel(x, y), c);
    return ((uint32_t)c[0] << 16) | (c[1] << 8) | c[2];
}

uint32_t hostPanelAddress(void)
{
    return Hardware::screen.hostMainWindowAddress();
}

void hostPanelSize(int *width, int *height)
{
    *width = panelWidth;
    *height = panelHeight;
}

static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t length)
{
    uint8_t header[8] = { (uint8_t)(length >> 24), (uint8_t)(length >> 16),
                          (uint8_t)(length >> 8),  (uint8_t)length,
                          (uint8_t)type[0],        (uint8_t)type[1],
                          (uint8_t)type[2],        (uint8_t)type[3] };
    fwrite(header, 1, 8, f);
    if (length) {
        fwrite(data, 1, length, f);
    }
    uLong crc = crc32(0, header + 4, 4);
    if (length) {
        /* crc32() with a null buffer returns its initial value */
        crc = crc32(crc, data, length);
    }
    uint8_t trailer[4] = { (uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8),
                           (uint8_t)crc };
    fwrite(trailer, 1, 4, f);
}

bool hostWritePng(const char *file, const uint8_t *rgb, int width, int height)
{
    std::vector<uint8_t> raw((size_t)height * (1 + width * 3));
    for (int y = 0; y < height; y++) {
        uint8_t *row = &raw[(size_t)y * (1 + width * 3)];
        row[0] = 0; /* filter: none */
        memcpy(row + 1, rgb + (size_t)y * width * 3, (size_t)width * 3);
    }
    uLongf packedLength = compressBound(raw.size());
    std::vector<uint8_t> packed(packedLength);
    if (compress2(packed.data(), &packedLength, raw.data(), raw.size(), 6) != Z_OK) {
        return false;
    }
    FILE *f = fopen(file, "wb");
    if (!f) {
        return false;
    }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t ihdr[13] = { 0, 0, (uint8_t)(width >> 8), (uint8_t)width,
                         0, 0, (uint8_t)(height >> 8), (uint8_t)height,
                         8, 2, 0, 0, 0 };
    chunk(f, "IHDR", ihdr, sizeof ihdr);
    chunk(f, "IDAT", packed.data(), (uint32_t)packedLength);
    chunk(f, "IEND", nullptr, 0);
    return fclose(f) == 0;
}

bool hostScreenshot(const char *file)
{
    std::vector<uint8_t> rgb((size_t)panelWidth * panelHeight * 3);
    for (int y = 0; y < panelHeight; y++) {
        for (int x = 0; x < panelWidth; x++) {
            rgb888(Hardware::screen.hostPanelPixel(x, y), &rgb[((size_t)y * panelWidth + x) * 3]);
        }
    }
    return hostWritePng(file, rgb.data(), panelWidth, panelHeight);
}

/* --- the panel for the window: a copy taken on the firmware thread --- */

static std::mutex frameLock;
static std::vector<uint16_t> frame;
static uint64_t frameGeneration = 0;

void hostPanelPublish(void)
{
    std::vector<uint16_t> pixels((size_t)panelWidth * panelHeight);
    for (int y = 0; y < panelHeight; y++) {
        Hardware::screen.hostPanelRow(y, &pixels[(size_t)y * panelWidth], panelWidth);
    }
    std::lock_guard<std::mutex> guard(frameLock);
    /* a new generation only for a picture that changed: a window uploads
     * a frame per generation, and an idle panel would cost an upload 60
     * times a second (docs/qt-frontend-plan.md, Q0) */
    if (frame.size() == pixels.size()
        && memcmp(frame.data(), pixels.data(), pixels.size() * 2) == 0) {
        return;
    }
    frame.swap(pixels);
    frameGeneration++;
}

bool hostPanelFetch(uint16_t *pixels, uint64_t *generation)
{
    std::lock_guard<std::mutex> guard(frameLock);
    if (frame.empty() || frameGeneration == *generation) {
        return false;
    }
    memcpy(pixels, frame.data(), frame.size() * 2);
    *generation = frameGeneration;
    return true;
}
