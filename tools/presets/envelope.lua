local ATTACK, DECAY, SUSTAIN, RELEASE, VELO, CHAN, TRIG = 1, 2, 3, 4, 5, 6, 7
local CC, CC_NUM, CC_CH, CC_DEVICE = 8, 9, 10, 2
local LEGATO = 11

-- the controls of each layout: the mk2's one page; the Mini's two
-- (Envelope, Notes), its buttons from 300 (Trigger, Prev, Next), a push on
-- Legato or Send CC turning it on or off
local ID = layoutIds{
    mk2 = { probe = 40, scopes = { 40 }, cc = 13 },
    mini = { probe = 240, scopes = { 240 }, cc = 213, buttons = 300, pages = 2,
             toggles = { [211] = LEGATO, [208] = CC } },
}
local CC_OUT = ID.cc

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
        -- the lane and the plugin's output 3 (anton.lv2's CV out, unipolar)
        made_.target = { { pipe = "Env" }, { output = 3, name = "Envelope" } }
        if cc then
            setCcRoute(CC_OUT, CC_DEVICE, param(CC_NUM), param(CC_CH))
            made_.target[3] = { control = CC_OUT, mode = "set" }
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
local triggered = 0

function onTrigger(valueObject, value)
    -- once a change (the Mini's Trigger is a pad on each page: their
    -- parameter calls this once for each)
    if value == triggered then
        return
    end
    triggered = value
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

local scopes = {}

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
    for _, s in ipairs(scopes) do
        s:repaint()
    end
end

-- the Mini's Trigger buttons pushed: held, the attack; let go, the release
local function startMini()
    startMiniLayout(ID)
    for _, id in ipairs(buttonIds(ID.buttons, ID.pages, 0)) do
        controls.get(id):setSwitchCallback(function(c, event)
            if event.type == 1 then
                onTrigger(nil, 1)
            elseif event.type == 3 then
                onTrigger(nil, 0)
            end
        end)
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
        startMini()
    end
    update()
    timer.setPeriod(40)
    timer.enable()
end
