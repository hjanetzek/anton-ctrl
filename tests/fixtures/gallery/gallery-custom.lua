-- the gallery's custom controls (tools/make_gallery.py): every graphics.*
-- call, in fixed places, so a screenshot shows each
local W, H = 146, 146

local function shapes(c)
    graphics.setColor(0xF45C51)
    graphics.drawRect(4, 4, 60, 30)
    graphics.fillRect(70, 4, 60, 30)
    graphics.setColor(0x529DEC)
    graphics.drawRoundRect(4, 40, 60, 30, 8)
    graphics.fillRoundRect(70, 40, 60, 30, 8)
    graphics.setColor(0x03A598)
    graphics.drawTriangle(4, 110, 34, 76, 64, 110)
    graphics.fillTriangle(70, 110, 100, 76, 130, 110)
    graphics.setColor(0xFFFFFF)
    graphics.drawLine(4, 118, 140, 140)
    graphics.drawLine(4, 140, 140, 118)
    graphics.drawPixel(72, 129)
end

local function arcs(c)
    graphics.setColor(0xF49500)
    graphics.drawArc(36, 36, 30, 0, 90)
    graphics.drawArc(108, 36, 30, 45, 315, 6)
    graphics.setColor(0xC44795)
    graphics.drawCircle(36, 108, 28)
    graphics.fillCircle(108, 108, 28)
end

local function faces(c)
    local y = 4
    for _, face in ipairs({ FONT_REGULAR, FONT_BOLD }) do
        for _, spacing in ipairs({ SPACING_PROPORTIONAL, SPACING_MONOSPACED }) do
            graphics.setColor(0xFFFFFF)
            graphics.print(2, y, "Face 0123", W - 4, ALIGN_LEFT, face, MEDIUM, spacing)
            y = y + 30
        end
    end
end

local function sizes(c)
    local y = 2
    for _, size in ipairs({ SMALL, MEDIUM, LARGE }) do
        graphics.setColor(0xFFFFFF)
        graphics.print(2, y, "Ag 12", W - 4, ALIGN_CENTER, FONT_REGULAR, size)
        y = y + graphics.getTextHeight(FONT_REGULAR, size) + 6
    end
    graphics.print(2, y, "99", W - 4, ALIGN_RIGHT, FONT_BOLD, HUGE)
end

local function colours(c)
    local palette = { 0xF45C51, 0xF49500, 0x529DEC, 0x03A598, 0xC44795, 0xFFFFFF,
                      0x000000, 0x808080, 0x00FFFF, 0xFFFF00, 0x7F0000, 0x123456 }
    for i, colour in ipairs(palette) do
        local x = ((i - 1) % 3) * 48
        local y = ((i - 1) // 3) * 36
        graphics.setColor(colour)
        graphics.fillRect(x + 2, y + 2, 44, 32)
    end
    graphics.setColor(graphics.blend(0xF45C51, 0x529DEC, 0.5))
    graphics.fillRect(2, 146 - 6, 140, 4)
end

local function curves(c)
    graphics.setColor(0x529DEC)
    for segment = 0, 3 do
        graphics.fillCurve(40 + (segment % 2) * 60, 40 + (segment // 2) * 60, 30, segment)
    end
    graphics.setColor(0xFFFFFF)
    graphics.drawEllipse(72, 72, 60, 20)
    graphics.fillEllipse(72, 72, 20, 8)
end

local function wide(c)
    graphics.setColor(0xFFFFFF)
    graphics.print(0, 10, "Left aligned text", 480, ALIGN_LEFT, FONT_REGULAR, LARGE)
    graphics.print(0, 50, "Centred text", 480, ALIGN_CENTER, FONT_BOLD, LARGE)
    graphics.print(0, 90, "Right aligned text", 480, ALIGN_RIGHT, FONT_REGULAR, LARGE)
end

local function grid(c)
    graphics.setColor(0x313131)
    for x = 0, 480, 20 do graphics.drawLine(x, 0, x, 145) end
    for y = 0, 145, 20 do graphics.drawLine(0, y, 479, y) end
    graphics.setColor(0xF45C51)
    graphics.drawLine(0, 0, 479, 145)
    graphics.drawLine(0, 145, 479, 0)
end

local painters = { [1] = shapes, [2] = arcs, [3] = faces, [4] = sizes, [5] = colours,
                   [6] = curves, [7] = wide, [8] = grid }

function preset.onReady()
    for id, painter in pairs(painters) do
        controls.get(id):setPaintCallback(painter)
    end
    controls.get(9):setVisible(false)
    controls.get(10):setOverride("OVERRIDE")
    controls.get(11):setName("RENAMED")
    controls.get(12):setColor(0xFFFF00)
end
