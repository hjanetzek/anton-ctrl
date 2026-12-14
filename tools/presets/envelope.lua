local SCOPE = 40
local ATTACK, DECAY, SUSTAIN, RELEASE, VELO, CHAN, TRIG = 1, 2, 3, 4, 5, 6, 7
local CC, CC_NUM, CC_CH, CC_OUT, CC_DEVICE = 8, 9, 10, 13, 2
local LEGATO = 11

local env = nil -- the modulation: the lane, and the CC (0..1 as the lane) when on
local made = nil -- the channel and the CC route it was made for
local options = nil

local function envOptions()
    return { attack = seconds(param(ATTACK)), decay = seconds(param(DECAY)),
             sustain = param(SUSTAIN) / 100, release = seconds(param(RELEASE)),
             velocity = param(VELO) / 100, legato = param(LEGATO) > 0 }
end

local function update()
    options = envOptions()
    local channel = param(CHAN) -- 0: any
    local cc = param(CC) > 0
    local key = channel .. "/" .. (cc and (param(CC_NUM) .. "/" .. param(CC_CH)) or "off")
    if key ~= made or not running(env) then
        stopModulation(env)
        local made_ = {}
        for k, v in pairs(options) do
            made_[k] = v
        end
        made_.note = true
        made_.channel = channel > 0 and channel or nil
        made_.target = { { pipe = "Env" } }
        if cc then
            setCcRoute(CC_OUT, CC_DEVICE, param(CC_NUM), param(CC_CH))
            made_.target[2] = { control = CC_OUT, mode = "set" }
        end
        env = modulation.envelope(made_)
        made = key
    else
        env:set(options)
    end
end

function onParam(valueObject, value)
    if ready then
        update()
    end
end

-- TRIG: held, the envelope's attack to sustain; let go, its release
function onTrigger(valueObject, value)
    if ready and running(env) then
        if value > 0 then
            env:trigger(1)
        else
            env:release()
        end
    end
end

-- the scope: the envelope's shape (its times in octaves: each segment the
-- wider the longer), the lane over the last three seconds over it

local function segment(s)
    return 0.15 + math.log(s / 0.001, 10) / 4
end

local function outline(w, h)
    local o = options
    local a, d, r = segment(o.attack), segment(o.decay), segment(o.release)
    local hold = (a + d + r) / 3
    local scale = (w - 5) / (a + d + hold + r)
    local x0 = 2
    local x1 = x0 + a * scale
    local x2 = x1 + d * scale
    local x3 = x2 + hold * scale
    local x4 = x3 + r * scale
    local top, height = 2, h - 4
    local yS = valueY(o.sustain, top, height, false)
    local y0, y1 = valueY(0, top, height, false), valueY(1, top, height, false)
    graphics.drawLine(floor(x0), y0, floor(x1), y1)
    graphics.drawLine(floor(x1), y1, floor(x2), yS)
    graphics.drawLine(floor(x2), yS, floor(x3), yS)
    graphics.drawLine(floor(x3), yS, floor(x4), y0)
end

local scope = nil

local function paintScope(c)
    if not modulation then
        needsAnton(c)
        return
    end
    local w, h = frame(c, false)
    if options then
        graphics.setColor(running(env) and DIMMED or GREEN)
        outline(w, h)
    end
    if running(env) then
        graphics.setColor(GREEN)
        trace(env, 2, 2, w - 4, h - 4, false, 3000, schedule.now())
    end
    graphics.setColor(GREEN)
    local channel = param(CHAN)
    graphics.print(8, 6, "Env  " .. (channel > 0 and ("Ch " .. channel) or "Any channel"),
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
