-- tests/fixtures/detail: detail pages and the long press (an Anton
-- extension, docs/native-sequencer-plan.md §8, S1b-1), for tests/anton_test.py
-- (test_detail_pages) and tests/detail-page.sim.
--
-- Page 1 STEPS: the widget STEPS (control 1, a Custom control): a CLICK
-- toggles it (lit or not), a LONG opens the detail page STEP (page 2) over
-- the page; LEVEL (control 2, knob 4 of control set 1); CMD (control 3, a
-- virtual value) runs a script action per value, for the tests.
-- Page 2 STEP, a detail page ("detail": true in the preset): NOTE (a value
-- function and a formatter), VELO, GATE (knobs 2-4 of control set 2) and the
-- pad CLOSE, which closes the detail. Page 3 OTHER: an ordinary page.
local STEPS = 1
local lit = false

local NOTES = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }

function fmtNote(valueObject, value)
    return NOTES[value % 12 + 1] .. tostring(math.floor(value / 12) - 1)
end

function onNote(valueObject, value)
    print("detail note " .. value)
end

function onVelo(valueObject, value)
    print("detail velo " .. value)
end

function onGate(valueObject, value)
    print("detail gate " .. value)
end

function onClose(valueObject, value)
    if value > 0 then
        print("detail close " .. tostring(pages.closeDetail()))
    end
end

-- the detail shown, replaced or closed (0: none), whoever did it
function pages.onDetailChange(new, old)
    print(string.format("detail change %d %d", new, old))
end

local function shown()
    local page = pages.getDetail()
    return page and page:getId() or 0
end

-- one script action per value (0 does nothing): the tests set CMD
function onCmd(valueObject, value)
    if value == 1 then
        print("detail show " .. tostring(pages.showDetail(2)))
    elseif value == 2 then
        print("detail closed " .. tostring(pages.closeDetail()))
    elseif value == 3 then
        -- not a detail page: refused
        print("detail show3 " .. tostring(pages.showDetail(3)))
    elseif value == 4 then
        pages.display(3)
    elseif value == 5 then
        pages.display(1)
    elseif value == 6 then
        print("detail isDetail " .. tostring(pages.get(2):isDetail()) .. " "
              .. tostring(pages.get(1):isDetail()))
    end
    if value > 0 then
        print(string.format("detail cmd %d shown %d page %d", value, shown(),
                            pages.getActive():getId()))
    end
end

local function paintSteps(c)
    local b = c:getBounds()
    graphics.setColor(lit and 0x03A598 or 0x303030)
    graphics.fillRect(0, 0, b[3], b[4])
    graphics.setColor(WHITE)
    graphics.print(8, 18, lit and "STEP ON" or "STEP OFF", b[3] - 16, LEFT)
end

local function touchSteps(c, e)
    print(string.format("detail touch %d", e.type))
    if e.type == LONG then
        print("detail show " .. tostring(pages.showDetail(2)))
    elseif e.type == CLICK then
        lit = not lit
        c:repaint()
        print("detail lit " .. tostring(lit))
    end
end

function preset.onReady()
    local c = controls.get(STEPS)
    c:setPaintCallback(paintSteps)
    c:setTouchCallback(touchSteps)
    c:repaint()
    print("detail fixture ready LONG=" .. tostring(LONG))
end
