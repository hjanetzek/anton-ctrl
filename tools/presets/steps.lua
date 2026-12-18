local STEPS, LENGTH, DIV, GLIDE = 16, 17, 18, 19
local CC, CC_NUM, CC_CH, CC_DEVICE = 20, 21, 22, 2

-- the controls of each layout: the mk2's one page; the Mini's four (Steps
-- 1-8, Steps 9-16, Pattern, MIDI CC), its buttons from 300 (Prev, Next), a
-- push on Send CC turning it on or off
local ID = layoutIds{
    mk2 = { probe = 40, scopes = { 40 }, cc = 23 },
    mini = { probe = 240, scopes = { 240 }, cc = 223, buttons = 300, pages = 4,
             toggles = { [220] = CC } },
}
local CC_OUT = ID.cc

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
        -- the lane and the plugin's output 3 (anton.lv2's CV out, unipolar)
        o.target = { { pipe = "Steps" }, { output = 3, name = "Steps" } }
        if cc then
            setCcRoute(CC_OUT, CC_DEVICE, param(CC_NUM), param(CC_CH))
            o.target[3] = { control = CC_OUT, mode = "set" }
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

local scopes = {}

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
    for _, s in ipairs(scopes) do
        s:repaint()
    end
end

function preset.onReady()
    for _, id in ipairs(ID.scopes) do
        local s = controls.get(id)
        s:setPaintCallback(paintScope)
        scopes[#scopes + 1] = s
    end
    if not modulation then
        info.setText("Needs Anton")
        return
    end
    ready = true
    if ID.mini then
        startMiniLayout(ID)
    end
    update()
    timer.setPeriod(40)
    timer.enable()
end
