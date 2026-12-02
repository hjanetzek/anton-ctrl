-- the Lua widgets of the zynelectra library's tests (tests/zynelectra_test.py,
-- tests/widget_test.py; L3, docs/electra-display-list.md)
--   1 PIXELS  per-pixel drawing: over the op cap, one bitmap
--   2 PAD     touch and knob callbacks; its paint shows its values and the
--             last event each callback heard (the tests read them back from
--             the frame's text ops)
--   3 PLAIN   a Custom control without a paint callback

local function pixels(c)
    for y = 0, 49 do
        for x = 0, 99 do
            graphics.setColor(graphics.rgb(x * 2.5, y * 5, 128))
            graphics.drawPixel(x + 20, y + 20)
        end
    end
end

local function pad(c)
    local on = c:getValue("value"):getValue()
    local level = c:getValue("level"):getValue()
    graphics.setColor(on > 0 and GREEN or 0x303030)
    graphics.fillRoundRect(4, 4, 138, 60, 6)
    graphics.setColor(WHITE)
    graphics.print(4, 70, "ON " .. on .. " LEVEL " .. level, 138, CENTER, BOLD, SMALL)
    graphics.print(4, 90, c.touchText or "T -", 138, LEFT, REGULAR, SMALL)
    graphics.print(4, 110, c.potText or "P -", 138, LEFT, REGULAR, SMALL)
    if c.touchX then
        graphics.setColor(RED)
        graphics.fillCircle(c.touchX, c.touchY, 4)
    end
end

local function padTouch(c, e)
    c.touchText = string.format("T %d %d %d %d %d %d", e.type, e.id, e.x, e.y, e.touchDownX,
                                e.touchDownY)
    if e.type == DOWN or e.type == MOVE then
        c.touchX, c.touchY = e.x, e.y
    end
    if e.type == CLICK then
        local value = c:getValue("value")
        value:setValue(value:getValue() > 0 and 0 or 1)
    end
    c:repaint()
end

local function padPot(c, e)
    c.potText = string.format("P %d %d %s %d", e.type, e.id, e.valueId, e.delta)
    if e.type == 2 then
        local level = c:getValue("level")
        level:setValue(math.max(0, math.min(127, level:getValue() + e.delta)))
    end
    c:repaint()
end

local function padPotTouch(c, e)
    c.potText = string.format("PT %d %d %s", e.type, e.id, e.valueId)
    c:repaint()
end

function preset.onReady()
    controls.get(1):setPaintCallback(pixels)
    local p = controls.get(2)
    p:setPaintCallback(pad)
    p:setTouchCallback(padTouch)
    p:setPotCallback(padPot)
    p:setPotTouchCallback(padPotTouch)
end
