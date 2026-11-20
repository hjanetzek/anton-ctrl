/*
 * hostscreen.cpp - what the panel shows: the main window of the display
 * (Hardware::screen), as RGB888 rows, a PNG file or one pixel. PNG writing
 * with zlib as in cynthian/port host/core/hostdisplay.cpp, at 11dc641.
 */
#include "Hardware.h"
#include "hostapi.h"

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

bool hostScreenshot(const char *file)
{
    std::vector<uint8_t> raw((size_t)panelHeight * (1 + panelWidth * 3));
    for (int y = 0; y < panelHeight; y++) {
        uint8_t *row = &raw[(size_t)y * (1 + panelWidth * 3)];
        row[0] = 0; /* filter: none */
        for (int x = 0; x < panelWidth; x++) {
            rgb888(Hardware::screen.hostPanelPixel(x, y), row + 1 + x * 3);
        }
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
    uint8_t ihdr[13] = { 0, 0, (uint8_t)(panelWidth >> 8), (uint8_t)panelWidth,
                         0, 0, (uint8_t)(panelHeight >> 8), (uint8_t)panelHeight,
                         8, 2, 0, 0, 0 };
    chunk(f, "IHDR", ihdr, sizeof ihdr);
    chunk(f, "IDAT", packed.data(), (uint32_t)packedLength);
    chunk(f, "IEND", nullptr, 0);
    return fclose(f) == 0;
}
