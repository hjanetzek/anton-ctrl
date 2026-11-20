/*
 * RA8876.cpp - the RA8876 display controller on the host (see RA8876.h).
 *
 * Phase 2 of PLAN.md: the state and the display memory with its memory port
 * (setAddress, readRAM*, writeRAM*, the bulk transfers), which the firmware
 * also uses as storage (VramStore, BitmapPool, the font atlases). The
 * drawing primitives and the BTE draw nothing yet: that is phase 3, the
 * software renderer. The method semantics follow
 * firmware-mk1/lib/RA8876/RA8876.cpp.
 */
#include "RA8876.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/* the display memory: 16 MB of SDRAM on the unit (W9812G6KH, 128 Mbit) */
static const uint32_t memorySize = 16 * 1024 * 1024;

uint32_t RA8876::statusWaitTimeouts = 0;
size_t RA8876::bulkWriteChunk = 0;
uint32_t RA8876::writeClock = RA8876_SPI_SPEED;
uint32_t RA8876::readClock = RA8876_SPI_READ_SPEED;
void (*RA8876::hostFrameCallback)(RA8876 *display) = nullptr;

uint8_t *RA8876::hostMemory(void)
{
    /* mapped, not allocated: it is the display's memory, not the
     * firmware's heap (which the RAM model counts) */
    static uint8_t *memory = (uint8_t *)mmap(nullptr,
                                             memorySize,
                                             PROT_READ | PROT_WRITE,
                                             MAP_PRIVATE | MAP_ANONYMOUS,
                                             -1,
                                             0);
    return memory;
}

uint32_t RA8876::hostMemorySize(void)
{
    return memorySize;
}

RA8876::RA8876(int csPin, int resetPin)
    : activeWindowX(0),
      activeWindowY(0),
      activeWindowWidth(0),
      activeWindowHeight(0),
      foregroundColor(0),
      m_csPin(csPin),
      m_resetPin(resetPin),
      m_width(0),
      m_height(0),
      m_memoryMode(DEFAULT_BPP),
      m_textColor(0xFFFF),
      m_textScaleX(1),
      m_textScaleY(1),
      m_fontSource(RA8876_FONT_SOURCE_INTERNAL),
      m_fontSize(RA8876_FONT_SIZE_16),
      m_fontFlags(0),
      canvasAddress(0),
      canvasWidth(0),
      mainWindowAddress(0),
      mainWindowWidth(0),
      cursorX(0),
      cursorY(0),
      bteChromaColor(0),
      backlight(0),
      memoryAddress(0),
      portPhase(0)
{
}

/* the chip answers at once: no PLL, SDRAM or panel to wait for */
bool RA8876::init(void)
{
    m_width = 1024;
    m_height = 600;
    canvasWidth = m_width;
    mainWindowWidth = m_width;
    activeWindowX = 0;
    activeWindowY = 0;
    activeWindowWidth = m_width;
    activeWindowHeight = m_height;
    m_memoryMode = DEFAULT_BPP;
    hostMemory();
    return true;
}

void RA8876::initExternalFontRom(int spiIf, enum ExternalFontRom chip)
{
    (void)spiIf;
}

void RA8876::colorBarTest(bool enabled)
{
}

void RA8876::setTextMode(void)
{
}

void RA8876::setGraphicsMode(void)
{
}

void RA8876::setForegroundColor(uint32_t color)
{
    foregroundColor = color;
}

uint32_t RA8876::getForegroundColor(void)
{
    return foregroundColor;
}

/* --- drawing: phase 3 --- */

void RA8876::drawPixel(uint16_t x, uint16_t y)
{
    setAddress(x + activeWindowX, y + activeWindowY);
    writeRAM16(foregroundColor);
}

void RA8876::drawLine(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
}

void RA8876::drawRect(uint16_t x1, uint16_t y1, uint16_t width, uint16_t height)
{
}

void RA8876::fillRect(uint16_t x1, uint16_t y1, uint16_t width, uint16_t height)
{
}

void RA8876::drawRoundRect(uint16_t x1,
                           uint16_t y1,
                           uint16_t width,
                           uint16_t height,
                           uint16_t radius)
{
}

void RA8876::fillRoundRect(uint16_t x1,
                           uint16_t y1,
                           uint16_t width,
                           uint16_t height,
                           uint16_t radius)
{
}

void RA8876::drawTriangle(uint16_t x1,
                          uint16_t y1,
                          uint16_t x2,
                          uint16_t y2,
                          uint16_t x3,
                          uint16_t y3)
{
}

void RA8876::fillTriangle(uint16_t x1,
                          uint16_t y1,
                          uint16_t x2,
                          uint16_t y2,
                          uint16_t x3,
                          uint16_t y3)
{
}

void RA8876::drawCircle(uint16_t x, uint16_t y, uint16_t radius)
{
}

void RA8876::fillCircle(uint16_t x, uint16_t y, uint16_t radius)
{
}

void RA8876::drawElipse(uint16_t x, uint16_t y, uint16_t radius1, uint16_t radius2)
{
}

void RA8876::fillElipse(uint16_t x, uint16_t y, uint16_t radius1, uint16_t radius2)
{
}

void RA8876::fillCurve(uint16_t x, uint16_t y, uint16_t radius, uint8_t segment)
{
}

void RA8876::clearScreen(uint32_t color)
{
    setForegroundColor(color);
    fillRect(0, 0, m_width, m_height);
}

/* --- text: the firmware renders its own fonts (TextAtlas) --- */

void RA8876::setCursor(uint16_t x, uint16_t y)
{
    cursorX = x;
    cursorY = y;
}

uint16_t RA8876::getCursorX(void)
{
    return cursorX;
}

uint16_t RA8876::getCursorY(void)
{
    return cursorY;
}

void RA8876::loadCGRAMFonts(void)
{
}

void RA8876::setCGRAMAddress(uint32_t address)
{
}

void RA8876::selectInternalFont(enum FontSize size, enum FontEncoding enc)
{
    m_fontSource = RA8876_FONT_SOURCE_INTERNAL;
    m_fontSize = size;
}

void RA8876::selectCGRAMFont(void)
{
}

void RA8876::selectExternalFont(enum ExternalFontFamily family,
                                enum FontSize size,
                                enum FontEncoding enc,
                                FontFlags flags)
{
    m_fontSource = RA8876_FONT_SOURCE_EXT_ROM;
    m_fontSize = size;
    m_fontFlags = flags;
}

uint16_t RA8876::getTextSizeY(void)
{
    return ((m_fontSize + 2) * 8) * m_textScaleY;
}

void RA8876::setTextScale(uint8_t xScale, uint8_t yScale)
{
    m_textScaleX = xScale < 1 ? 1 : (xScale > 4 ? 4 : xScale);
    m_textScaleY = yScale < 1 ? 1 : (yScale > 4 ? 4 : yScale);
}

void RA8876::setTextScale(uint8_t scale)
{
    setTextScale(scale, scale);
}

void RA8876::setTextColor(uint32_t color)
{
    m_textColor = color;
}

void RA8876::setCharacterSpacing(uint8_t numPixels)
{
}

uint8_t RA8876::internalFontEncoding(enum FontEncoding enc)
{
    return 0;
}

void RA8876::printFixed(uint16_t x, uint16_t y, const uint16_t *text, size_t size)
{
}

void RA8876::printProportional(uint16_t x,
                               uint16_t y,
                               const uint16_t *text,
                               size_t size)
{
}

size_t RA8876::write(const uint16_t *buffer, size_t size)
{
    return size;
}

void RA8876::writeChar(uint16_t c)
{
}

/* --- frame buffers and windows --- */

void RA8876::setCanvasAddress(uint32_t address)
{
    canvasAddress = address;
}

uint32_t RA8876::getCanvasAddress(void)
{
    return canvasAddress;
}

void RA8876::setMainWindowControlRegister(void)
{
}

void RA8876::setMainWindowAddress(uint32_t address)
{
    mainWindowAddress = address;
    if (hostFrameCallback) {
        hostFrameCallback(this);
    }
}

void RA8876::setMainWindowOrigin(uint16_t x, uint16_t y)
{
}

void RA8876::setMainWindowWidth(uint16_t width)
{
    mainWindowWidth = width;
}

void RA8876::setActiveWindowPosition(uint16_t x, uint16_t y)
{
    activeWindowX = x;
    activeWindowY = y;
}

void RA8876::setActiveWindowSize(uint16_t width, uint16_t height)
{
    activeWindowWidth = width;
    activeWindowHeight = height;
}

uint16_t RA8876::getActiveWindowX(void)
{
    return activeWindowX;
}

uint16_t RA8876::getActiveWindowY(void)
{
    return activeWindowY;
}

uint16_t RA8876::getActiveWindowWidth(void)
{
    return activeWindowWidth;
}

uint16_t RA8876::getActiveWindowHeight(void)
{
    return activeWindowHeight;
}

/* --- BTE: phase 3 --- */

void RA8876::bteFill(uint32_t destAddress,
                     uint16_t destX,
                     uint16_t destY,
                     uint16_t destWidth,
                     uint16_t destHeight)
{
}

void RA8876::bteCopy(uint32_t srcAddress,
                     uint16_t srcX,
                     uint16_t srcY,
                     uint32_t destAddress,
                     uint16_t destX,
                     uint16_t destY,
                     uint16_t width,
                     uint16_t height)
{
}

void RA8876::bteCopyChroma(uint32_t srcAddress,
                           uint16_t srcX,
                           uint16_t srcY,
                           uint32_t destAddress,
                           uint16_t destX,
                           uint16_t destY,
                           uint16_t width,
                           uint16_t height)
{
}

void RA8876::bteCopyRop(uint32_t src0Address,
                        uint16_t src0X,
                        uint16_t src0Y,
                        uint32_t src1Address,
                        uint16_t src1X,
                        uint16_t src1Y,
                        uint32_t destAddress,
                        uint16_t destX,
                        uint16_t destY,
                        uint16_t width,
                        uint16_t height,
                        uint8_t rop)
{
}

void RA8876::bteCopyNoWait(uint32_t srcAddress,
                           uint16_t srcX,
                           uint16_t srcY,
                           uint32_t destAddress,
                           uint16_t destX,
                           uint16_t destY,
                           uint16_t width,
                           uint16_t height)
{
    bteCopy(srcAddress, srcX, srcY, destAddress, destX, destY, width, height);
}

void RA8876::bteExpansion(uint32_t srcAddress,
                          uint16_t srcX,
                          uint16_t srcY,
                          uint32_t destAddress,
                          uint16_t destX,
                          uint16_t destY,
                          uint16_t width,
                          uint16_t height,
                          uint32_t color)
{
}

void RA8876::setBteChromaColor(uint32_t color)
{
    bteChromaColor = color;
}

/* --- the memory port ---
 *
 * The cursor registers CURH0..CURV1 hold a linear byte address in the
 * linear mode and x, y on the canvas in the block modes (datasheet 19.6). */

void RA8876::setAddress(uint16_t x, uint16_t y)
{
    memoryAddress = ((uint32_t)y << 16) | x;
    portPhase = 0;
}

void RA8876::setAddress(uint32_t address)
{
    memoryAddress = address;
    portPhase = 0;
}

uint16_t RA8876::getAddressX(void)
{
    return memoryAddress & 0xFFFF;
}

uint16_t RA8876::getAddressY(void)
{
    return memoryAddress >> 16;
}

/* the byte the port is at, and advance it by n bytes */
static uint32_t portAddress(uint32_t cursor,
                            RA8876::MemoryMode mode,
                            uint32_t canvasAddress,
                            uint16_t canvasWidth)
{
    if (mode == RA8876::LinearBpp8) {
        return cursor;
    }
    uint32_t bpp = (mode == RA8876::Bpp8) ? 1 : (mode == RA8876::Bpp16) ? 2 : 3;
    uint32_t x = cursor & 0xFFFF;
    uint32_t y = cursor >> 16;
    return canvasAddress + (y * canvasWidth + x) * bpp;
}

void RA8876::writeData(uint8_t x)
{
    writeData(&x, 1);
}

uint8_t RA8876::readData(void)
{
    uint8_t x;
    readDataBulk(&x, 1);
    return x;
}

uint8_t RA8876::readRAM8(void)
{
    return readData();
}

void RA8876::writeRAM8(uint8_t byte)
{
    writeData(byte);
}

/* 16 and 32 bit values: little endian, as the library sends them */
uint16_t RA8876::readRAM16(void)
{
    uint8_t buffer[2];
    readRamBulk(buffer, 2);
    return buffer[0] | (buffer[1] << 8);
}

void RA8876::writeRAM16(uint16_t value)
{
    uint8_t buffer[2] = { (uint8_t)value, (uint8_t)(value >> 8) };
    writeRamBulk(buffer, 2);
}

uint32_t RA8876::readRAM32(void)
{
    uint8_t buffer[4];
    readRamBulk(buffer, 4);
    return buffer[0] | (buffer[1] << 8) | (buffer[2] << 16) | ((uint32_t)buffer[3] << 24);
}

void RA8876::writeRAM32(uint32_t value)
{
    uint8_t buffer[4] = {
        (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)
    };
    writeRamBulk(buffer, 4);
}

/* a run of bytes at the port: linear, or pixels along a canvas row */
static void transfer(uint32_t &cursor,
                     uint8_t &phase,
                     RA8876::MemoryMode mode,
                     uint32_t canvasAddress,
                     uint16_t canvasWidth,
                     uint8_t *data,
                     const uint8_t *source,
                     size_t length)
{
    uint8_t *memory = RA8876::hostMemory();
    uint32_t size = RA8876::hostMemorySize();
    if (mode == RA8876::LinearBpp8) {
        for (size_t i = 0; i < length; i++, cursor++) {
            if (cursor < size) {
                if (source) {
                    memory[cursor] = source[i];
                } else {
                    data[i] = memory[cursor];
                }
            } else if (!source) {
                data[i] = 0;
            }
        }
        return;
    }
    uint32_t bpp = (mode == RA8876::Bpp8) ? 1 : (mode == RA8876::Bpp16) ? 2 : 3;
    /* a pixel is bpp bytes; the port keeps its place inside one */
    for (size_t i = 0; i < length; i++) {
        uint32_t a = portAddress(cursor, mode, canvasAddress, canvasWidth) + phase;
        if (a < size) {
            if (source) {
                memory[a] = source[i];
            } else {
                data[i] = memory[a];
            }
        } else if (!source) {
            data[i] = 0;
        }
        if (++phase >= bpp) {
            phase = 0;
            cursor++;
        }
    }
}

void RA8876::armMemoryWrite(void)
{
}

void RA8876::writeData(const uint8_t *p_src, size_t length)
{
    if (p_src && length) {
        transfer(memoryAddress, portPhase, m_memoryMode, canvasAddress, canvasWidth, nullptr, p_src, length);
    }
}

void RA8876::readDataBulk(uint8_t *p_dst, size_t length)
{
    if (p_dst && length) {
        transfer(memoryAddress, portPhase, m_memoryMode, canvasAddress, canvasWidth, p_dst, nullptr, length);
    }
}

void RA8876::writeRamBulk(const uint8_t *data, size_t length)
{
    writeData(data, length);
}

void RA8876::readRamBulk(uint8_t *data, size_t length)
{
    readDataBulk(data, length);
}

/* --- backlight, registers, state --- */

void RA8876::setBacklight(boolean on)
{
    backlight = on ? 255 : 0;
}

void RA8876::setBacklightbrightness(uint16_t brightness)
{
    backlight = brightness;
}

void RA8876::writeReg(uint8_t reg, uint8_t x)
{
    switch (reg) {
        case RA8876_REG_AW_COLOR:
            /* the memory mode, as setMemoryMode sets it (BitmapPool) */
            if (x & 0x04) {
                m_memoryMode = LinearBpp8;
            } else if ((x & 0x03) == 0) {
                m_memoryMode = Bpp8;
            } else if ((x & 0x03) == 1) {
                m_memoryMode = Bpp16;
            } else {
                m_memoryMode = Bpp24;
            }
            break;
        case RA8876_REG_MRWDP:
            writeData(x);
            break;
        default:
            break;
    }
}

void RA8876::setMemoryMode(MemoryMode mode)
{
    m_memoryMode = mode;
}

void RA8876::saveState(void)
{
    if (!savedState.locked) {
        savedState.locked = true;
        savedState.CURH0 = memoryAddress & 0xFFFF;
        savedState.CURV0 = memoryAddress >> 16;
    }
}

void RA8876::restoreState(void)
{
    if (savedState.locked) {
        memoryAddress = ((uint32_t)savedState.CURV0 << 16) | savedState.CURH0;
        portPhase = 0;
        savedState.locked = false;
    }
}

bool RA8876::isStateLocked(void)
{
    return savedState.locked;
}
