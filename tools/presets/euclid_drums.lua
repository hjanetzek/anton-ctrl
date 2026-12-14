local WIDGET = 40
-- voice v (1-4): its controls from (v - 1) * 6: Hits, Steps, Rotate, Note, Vel, Prob
local HITS, STEPS, ROTATE, NOTE, VEL, PROB = 1, 2, 3, 4, 5, 6
local DIV, SWING, CHANNEL, SEED, MUTE = 25, 26, 27, 28, 28 -- Mute v: 28 + v

local VOICES = { "Kick", "Snare", "Hat", "Perc" }
local COLORS = { 0xF45C51, 0xF49500, 0x03A598, 0xC44795 }

local voices = {} -- each voice's pattern and its hits (true or false a step)

local function control(v, which)
    return (v - 1) * 6 + which
end

local function voiceSteps(v)
    local steps = param(control(v, STEPS))
    local hits = min(param(control(v, HITS)), steps)
    local list = modulation.euclid{ hits = hits, steps = steps,
                                    rotate = param(control(v, ROTATE)) % steps,
                                    note = param(control(v, NOTE)),
                                    velocity = param(control(v, VEL)), gate = 0.5 }
    local prob = param(control(v, PROB)) / 100
    local shape = {}
    for i, s in ipairs(list) do
        if s then
            s.probability = prob
        end
        shape[i] = s and true or false
    end
    return list, shape
end

local function update()
    local common = { division = SEQ_DIVISIONS[param(DIV) + 1], swing = param(SWING) / 100,
                     device = NOTES, channel = param(CHANNEL) }
    for v = 1, 4 do
        local list, shape = voiceSteps(v)
        local options = { steps = list, mute = param(MUTE + v) > 0,
                          seed = param(SEED) * 4 + v }
        for k, x in pairs(common) do
            options[k] = x
        end
        local voice = voices[v]
        if voice == nil then
            -- the first voice repaints the widget at each step
            options.onStep = (v == 1) and repaintWidget or nil
            voices[v] = { pattern = modulation.pattern(options), shape = shape }
        else
            voice.pattern:set(options)
            voice.shape = shape
        end
    end
    repaintWidget()
end

function onParam(valueObject, value)
    if ready then
        update()
    end
end

-- the widget: a ring a voice, its steps round it from the top clockwise,
-- the hits in its colour (dark when muted), the step playing white (only
-- while the transport rolls)

local function paintRings(c)
    if not modulation or not modulation.pattern then
        needsAnton(c)
        return
    end
    local w, h = frame(c, false)
    local isRolling = rolling()
    local radius = floor(min(w / 8, h / 2) - 18)
    for v = 1, 4 do
        local voice = voices[v]
        local cx, cy = floor(w * (2 * v - 1) / 8), floor(h / 2) + 6
        local muted = param(MUTE + v) > 0
        local color = muted and DIMMED or COLORS[v]
        graphics.setColor(GRID)
        graphics.drawCircle(cx, cy, radius)
        local current = nil
        if voice and isRolling then
            current = voice.pattern:position()
        end
        local shape = voice and voice.shape or {}
        local n = #shape
        for i = 1, n do
            local a = (i - 1) / n * 2 * math.pi
            local x = floor(cx + math.sin(a) * radius + 0.5)
            local y = floor(cy - math.cos(a) * radius + 0.5)
            if i == current then
                graphics.setColor(WHITE)
                graphics.fillCircle(x, y, 6)
            elseif shape[i] then
                graphics.setColor(color)
                graphics.fillCircle(x, y, 5)
            else
                graphics.setColor(DIMMED)
                graphics.fillCircle(x, y, 2)
            end
        end
        graphics.setColor(color)
        graphics.print(cx - radius, cy - 14, VOICES[v], 2 * radius, ALIGN_CENTER)
        graphics.setColor(WHITE)
        graphics.print(cx - radius, cy + 2, format("%d/%d %s", min(param(control(v, HITS)), n), n,
                                                  noteName(param(control(v, NOTE)))),
                       2 * radius, ALIGN_CENTER)
    end
end

function preset.onReady()
    if startSequencer(WIDGET, paintRings) then
        update()
    end
end
