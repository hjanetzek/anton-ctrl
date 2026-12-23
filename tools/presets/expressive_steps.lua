-- Expressive Steps: eight steps played by Anton's engine on the transport,
-- each note with its own expression (no Lua per step: the pattern's steps
-- carry it, docs/patterns.md "Expression"): a pressure swell over the note
-- (Swell: its peak), a glide of every second note's pitch (Glide, in
-- semitones), and the timbre of every note it sounds moved by an LFO
-- (Wobble, its depth; Rate: its speed; the modulation's
-- {expression = "timbre"} target).

local ROOT, DIV, CHANNEL, SWELL, GLIDE, WOBBLE, RATE = 1, 2, 3, 4, 5, 6, 7
local WIDGET = 40

local SEQ_DIVISIONS = { "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32" }
local SCALE = { 0, 3, 7, 10, 12, 10, 7, 3 } -- a minor seventh up and down

local pattern = nil
local wobble = nil
local current = nil -- the step playing (onStep)

-- the steps: each note's pressure curve (rising to Swell, falling back) and,
-- every second note, a glide from its key to Glide semitones off it
local function stepList()
    local root, swell, glide = param(ROOT), param(SWELL) / 100, param(GLIDE)
    local list = {}
    for i, offset in ipairs(SCALE) do
        local s = { note = clamp(root + offset, 0, 127), velocity = 100, gate = 0.8 }
        if swell > 0 then
            s.pressure = { 0.1, swell, 0.2 }
        end
        if glide ~= 0 and i % 2 == 0 then
            s.pitch = { 0, glide }
        end
        list[i] = s
    end
    return list
end

local function onStep(step, bar)
    current = step
    repaintWidget()
end

local function update()
    local options = { steps = stepList(), division = SEQ_DIVISIONS[param(DIV) + 1],
                      device = NOTES, channel = param(CHANNEL) }
    if pattern == nil then
        options.onStep = onStep
        pattern = modulation.pattern(options)
    else
        pattern:set(options)
    end
    local depth = param(WOBBLE) / 100
    local hz = 0.1 * 100 ^ (param(RATE) / 100) -- 0.1 to 10 Hz
    if wobble == nil then
        wobble = modulation.lfo{ shape = "sine", rate = hz, depth = depth / 2,
                                 offset = 0.5, bipolar = true,
                                 target = { expression = "timbre" } }
    else
        wobble:set{ rate = hz, depth = depth / 2 }
    end
    repaintWidget()
end

function onParam(valueObject, value)
    if ready and hasIds() then
        update()
    end
end

function fmtWobbleRate(valueObject, value)
    return format("%.2f Hz", 0.1 * 100 ^ (value / 100))
end

local function paintSteps(c)
    if not hasIds() or not modulation or not modulation.pattern then
        needsIds(c)
        return
    end
    local w, h = frame(c, false)
    local list = stepList()
    local n = #list
    local cell = (w - 16) / n
    local top, bottom = 28, h - 24
    graphics.setColor(WHITE)
    graphics.print(8, 4, format("Expressive Steps  %s  ch %d  swell %d%%  glide %+d st",
                                SEQ_DIVISIONS[param(DIV) + 1], param(CHANNEL), param(SWELL),
                                param(GLIDE)), w - 16, ALIGN_LEFT)
    for i, s in ipairs(list) do
        local x = floor(8 + (i - 1) * cell)
        local bw = floor(cell) - 6
        graphics.setColor(i == current and WHITE or GRID)
        graphics.drawRect(x, top, bw, bottom - top)
        -- the pressure curve over the note
        if s.pressure then
            graphics.setColor(ORANGE)
            polyline(x + 1, top + 1, bw - 2, bottom - top - 2, 2, false, function(k)
                return s.pressure[k + 1]
            end)
        end
        -- the glide: a line from the middle to its end
        if s.pitch then
            graphics.setColor(BLUE)
            local mid = floor((top + bottom) / 2)
            local endY = floor(mid - clamp(s.pitch[2] / 12, -1, 1) * (bottom - top) / 2 + 0.5)
            graphics.drawLine(x + 1, mid, x + bw - 2, endY)
        end
        graphics.setColor(i == current and GREEN or WHITE)
        graphics.print(x, bottom + 4, noteName(s.note), bw, ALIGN_CENTER)
    end
end

function preset.onReady()
    if startWidgets({ WIDGET }, paintSteps) and modulation and modulation.pattern then
        update()
    end
end
