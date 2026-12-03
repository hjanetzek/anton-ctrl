-- the paint purity check's fixture (tests/zynelectra_test.py; include/zynelectra.h
-- "Paint purity")
--   1 IMPURE  a paint with side effects: another control's value set, MIDI
--             sent, the timer's period changed, group 1 relabelled; it
--             draws before and after them, and what it draws after shows
--             whether they ran
--   2 TARGET  a fader: the value IMPURE's paint sets
--   3 PURE    a paint that only reads and draws (and asks for its own
--             repaint once, which is harmless)

local paints = 0

local function impure(c)
    paints = paints + 1
    graphics.setColor(WHITE)
    graphics.print(4, 4, "BEFORE " .. paints, 138, LEFT, REGULAR, SMALL)
    local target = controls.get(2):getValue("value")
    target:setValue(paints)
    midi.sendControlChange(PORT_1, 1, 20, paints)
    timer.setPeriod(400 + paints)
    local group = groups.get(1)
    group:setLabel("G" .. paints)
    graphics.print(4, 24, "AFTER " .. target:getValue() .. " " .. timer.getPeriod(), 138,
                   LEFT, REGULAR, SMALL)
    graphics.print(4, 44, "LABEL " .. group:getLabel(), 138, LEFT, REGULAR, SMALL)
end

local function pure(c)
    local value = c:getValue("value"):getValue()
    graphics.setColor(GREEN)
    graphics.fillRect(4, 4, 60, 20)
    graphics.setColor(WHITE)
    graphics.print(4, 30, "PURE " .. value, 138, LEFT, REGULAR, SMALL)
    if not c.repainted then
        c.repainted = true
        c:repaint()
    end
end

function preset.onReady()
    controls.get(1):setPaintCallback(impure)
    controls.get(3):setPaintCallback(pure)
end
