-- step i's parameters: base + i
local NOTE, VEL, ON, PROB, RATCHET = 0, 16, 32, 48, 64
local LENGTH, DIV, SWING, TRANSPOSE, GATE, CHANNEL, SEED = 81, 82, 83, 84, 85, 86, 87
-- the Mini's: the step selected on Chance, its probability and ratchets;
-- the buttons Random and Clear
local STEP_SEL, PROB_SEL, RATCH_SEL = 110, 111, 112
local RANDOM, CLEAR = 120, 121

-- the controls of each layout: the mk2's three pages; the Mini's six
-- (Notes 1-8 and 9-16, Vel 1-8 and 9-16: step i's knob base + i - 1;
-- Chance; Setup), four buttons a page from 300 (Random, Clear, Prev, Next)
local ID = layoutIds{
    mk2 = { probe = 90, widgets = { 90 } },
    mini = { probe = 290, widgets = { 290 }, notes = 201, vels = 217, step = 288,
             buttons = 300, pages = 6 },
}

local BRIGHT, DIM, OFF = 0x529DEC, 0x2C5A88, 0x262626
local NOTE_ON, VEL_ON, STEP_OFF = 0x529DEC, 0xF49500, 0x5A5A5A

local pat = nil -- the pattern: sixteen steps of notes

local function stepsNow()
    local steps = {}
    local gate = param(GATE) / 100
    for i = 1, param(LENGTH) do
        local velocity = param(VEL + i)
        steps[i] = { note = param(NOTE + i), velocity = max(1, velocity),
                     active = param(ON + i) > 0 and velocity > 0,
                     probability = param(PROB + i) / 100, ratchet = param(RATCHET + i),
                     gate = gate }
    end
    return steps
end

local function isOn(i)
    return param(ON + i) > 0 and param(VEL + i) > 0
end

-- the Mini: a step's knobs (its note's, its velocity's) in its colour when
-- on, grey when off (the mk2 has its on pads)
local shownOn = {}

local function showSteps()
    if not ID.mini then
        return
    end
    for i = 1, 16 do
        local on = isOn(i)
        if shownOn[i] ~= on then
            shownOn[i] = on
            controls.get(ID.notes + i - 1):setColor(on and NOTE_ON or STEP_OFF)
            controls.get(ID.vels + i - 1):setColor(on and VEL_ON or STEP_OFF)
        end
    end
end

local function update()
    showSteps()
    local options = { steps = stepsNow(), division = SEQ_DIVISIONS[param(DIV) + 1],
                      swing = param(SWING) / 100, transpose = param(TRANSPOSE),
                      device = NOTES, channel = param(CHANNEL), seed = param(SEED) }
    if pat == nil then
        options.onStep = repaintWidget
        pat = modulation.pattern(options)
    else
        pat:set(options)
    end
    repaintWidget()
end

function onParam(valueObject, value)
    if ready then
        update()
    end
end

-- the Mini's Chance page: Prob and Ratch are the step selected's
function onSelect(valueObject, value)
    if ready then
        local i = param(STEP_SEL)
        setParam(PROB_SEL, param(PROB + i))
        setParam(RATCH_SEL, param(RATCHET + i))
        repaintWidget()
    end
end

function onSelected(valueObject, value)
    if ready then
        local i = param(STEP_SEL)
        setParam(PROB + i, param(PROB_SEL))
        setParam(RATCHET + i, param(RATCH_SEL))
    end
end

-- a step on or off (the Mini: a push on its note's or velocity's knob, or
-- on Step); one whose velocity is 0 turned on gets 100
local function toggle(i)
    if param(ON + i) > 0 and param(VEL + i) > 0 then
        setParam(ON + i, 0)
    else
        setParam(ON + i, 1)
        if param(VEL + i) == 0 then
            setParam(VEL + i, 100)
        end
    end
end

-- Random: new notes, a minor pentatonic over two octaves from the lowest
-- note's C; Clear: every step off (all off already: every step on)
local PENTATONIC = { 0, 3, 5, 7, 10, 12, 15, 17, 19, 22 }

local function randomNotes()
    local lowest = 127
    for i = 1, 16 do
        lowest = min(lowest, param(NOTE + i))
    end
    local root = min(103, lowest - lowest % 12)
    for i = 1, 16 do
        setParam(NOTE + i, root + PENTATONIC[math.random(#PENTATONIC)])
    end
end

local function clearSteps()
    local any = false
    for i = 1, 16 do
        any = any or param(ON + i) > 0
    end
    for i = 1, 16 do
        setParam(ON + i, any and 0 or 1)
    end
end

local function startMini()
    for i = 1, 16 do
        onPush(ID.notes + i - 1, function()
            toggle(i)
        end)
        onPush(ID.vels + i - 1, function()
            toggle(i)
        end)
    end
    onPush(ID.step, function()
        toggle(param(STEP_SEL))
    end)
    contextButton(buttonIds(ID.buttons, ID.pages, 0), RANDOM, randomNotes)
    contextButton(buttonIds(ID.buttons, ID.pages, 1), CLEAR, clearSteps)
    pageButtons(ID.buttons, ID.pages)
    onSelect()
end

-- the widget: a column a step, its note as the height of its bar and its
-- name, its velocity as the colour, probability as the part of the bar
-- drawn solid, ratchets as ticks above it; the step playing framed (only
-- while the transport rolls); steps past the length dark

local function paintSteps(c)
    if not modulation or not modulation.pattern then
        needsAnton(c)
        return
    end
    local w, h = frame(c, false)
    local length = param(LENGTH)
    local current = nil
    if pat ~= nil and rolling() then
        current = pat:position()
    end
    local lowest, highest = 127, 0
    for i = 1, 16 do
        lowest = min(lowest, param(NOTE + i))
        highest = max(highest, param(NOTE + i))
    end
    local span = max(12, highest - lowest)
    local cell = (w - 8) / 16
    local top, bottom = 22, h - 22
    for i = 1, 16 do
        local x = floor(4 + (i - 1) * cell)
        local bw = floor(cell) - 4
        local note, velocity = param(NOTE + i), param(VEL + i)
        local on = param(ON + i) > 0 and velocity > 0 and i <= length
        local y = floor(bottom - (note - lowest) / span * (bottom - top - 8) - 8)
        if i > length then
            graphics.setColor(OFF)
            graphics.drawRect(x, top, bw, bottom - top)
        elseif on then
            -- probability: the solid part of the bar, the rest outlined
            local solid = floor((bottom - y) * param(PROB + i) / 100)
            graphics.setColor(velocity >= 100 and BRIGHT or DIM)
            graphics.drawRect(x, y, bw, bottom - y)
            graphics.fillRect(x, bottom - solid, bw, solid)
            for r = 1, param(RATCHET + i) - 1 do
                graphics.fillRect(x + r * floor(bw / 4), y - 6, 3, 4)
            end
        else
            graphics.setColor(DIM)
            graphics.drawLine(x, bottom - 1, x + bw, bottom - 1)
        end
        local selected = ID.mini and i == param(STEP_SEL)
        graphics.setColor(selected and GREEN or (i <= length and WHITE or DIMMED))
        graphics.print(x, bottom + 4, noteName(note), bw, ALIGN_CENTER)
        if selected then
            -- the step Chance's knobs edit
            graphics.fillRect(x, h - 4, bw, 2)
        end
        if current == i then
            graphics.setColor(WHITE)
            graphics.drawRect(x - 2, top - 4, bw + 4, bottom - top + 22)
        end
    end
    graphics.setColor(BRIGHT)
    graphics.print(8, 4, format("Step Seq  %d x %s  ch %d", length,
                                SEQ_DIVISIONS[param(DIV) + 1], param(CHANNEL)),
                   floor(w / 2), ALIGN_LEFT)
end

function preset.onReady()
    if startSequencer(ID.widgets, paintSteps) then
        if ID.mini then
            startMini()
        end
        update()
    end
end
