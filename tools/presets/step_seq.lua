local WIDGET = 90
local NOTE, VEL, ON, PROB, RATCHET = 0, 16, 32, 48, 64 -- step i's control: base + i
local LENGTH, DIV, SWING, TRANSPOSE, GATE, CHANNEL, SEED = 81, 82, 83, 84, 85, 86, 87

local BRIGHT, DIM, OFF = 0x529DEC, 0x2C5A88, 0x262626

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

local function update()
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
        graphics.setColor(i <= length and WHITE or DIMMED)
        graphics.print(x, bottom + 4, noteName(note), bw, ALIGN_CENTER)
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
    if startSequencer(WIDGET, paintSteps) then
        update()
    end
end
