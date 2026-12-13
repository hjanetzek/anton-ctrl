local SCOPE = 40
local STEPS, LENGTH, DIV, GLIDE = 16, 17, 18, 19
local CC, CC_NUM, CC_CH, CC_OUT, CC_DEVICE = 20, 21, 22, 23, 2

-- the step lengths offered, shortest first, in beats (quarter notes)
local STEP_DIVISIONS = {
    { "1/32", 0.125 }, { "1/16T", 1 / 6 }, { "1/16", 0.25 }, { "1/16.", 0.375 },
    { "1/8T", 1 / 3 }, { "1/8", 0.5 }, { "1/8.", 0.75 }, { "1/4T", 2 / 3 }, { "1/4", 1 },
    { "1/4.", 1.5 }, { "1/2", 2 }, { "1 bar", 4 },
}

local seq = nil -- the modulation: the lane, and the CC when on
local made = nil
local values, beats = {}, 0.25

local function stepOptions()
    values = {}
    for i = 1, param(LENGTH) do
        values[i] = param(i) / 100
    end
    local division = STEP_DIVISIONS[param(DIV) + 1]
    beats = division[2]
    return { values = values, sync = division[1], glide = param(GLIDE) / 100 }
end

local function update()
    local o = stepOptions()
    local cc = param(CC) > 0
    local key = cc and (param(CC_NUM) .. "/" .. param(CC_CH)) or "off"
    if key ~= made or not running(seq) then
        stopModulation(seq)
        o.target = { { pipe = "Steps" } }
        if cc then
            setCcRoute(CC_OUT, CC_DEVICE, param(CC_NUM), param(CC_CH))
            o.target[2] = { control = CC_OUT, mode = "set" }
        end
        seq = modulation.steps(o)
        made = key
    else
        seq:set(o)
    end
end

function onParam(valueObject, value)
    if ready then
        update()
    end
end

-- the scope: a bar a step, the one playing lit (the transport's position,
-- as the engine reads it), the lane's value on it

local scope = nil

local function paintScope(c)
    if not modulation then
        needsAnton(c)
        return
    end
    local w, h = frame(c, false)
    local n = #values
    if n == 0 then
        return
    end
    local current = nil
    if running(seq) then
        local position = modulation.position()
        current = floor(position / beats) % n + 1
    end
    local slot = (w - 4) / STEPS
    local top, height = 22, h - 26
    for i = 1, n do
        local x = floor(2 + (i - 1) * slot + 2)
        local bw = floor(slot) - 4
        local y = valueY(values[i], top, height, false)
        -- the step playing lit, the others darker (all lit while stopped)
        graphics.setColor((current == nil or i == current) and PURPLE or 0x7A2C5D)
        graphics.fillRect(x, y, bw, top + height - y)
        if i == current then
            local v = seq:value()
            if v then
                graphics.setColor(WHITE)
                graphics.fillCircle(x + floor(bw / 2), valueY(v, top, height, false), 3)
            end
        end
    end
    graphics.setColor(PURPLE)
    graphics.print(8, 6, "Steps  " .. n .. " x " .. STEP_DIVISIONS[param(DIV) + 1][1],
                   floor(w / 2), ALIGN_LEFT)
end

function timer.onTick()
    scope:repaint()
end

function preset.onReady()
    scope = controls.get(SCOPE)
    scope:setPaintCallback(paintScope)
    if not modulation then
        info.setText("Needs Anton")
        return
    end
    ready = true
    update()
    timer.setPeriod(40)
    timer.enable()
end
