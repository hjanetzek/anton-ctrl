-- An LFO of the bank (Basic LFO, Dual LFO, Random): its controls by id
-- (cfg.ids; a missing one takes the default), its lane (cfg.lane), the
-- plugin's output it feeds too (cfg.output: anton.lv2's CV out, 1-2
-- bipolar), its colour, the hidden control and device of its MIDI CC output.

local SHAPES = { "sine", "triangle", "saw", "ramp", "square", "random", "smooth" }

local function newLfo(cfg)
    return { cfg = cfg, main = nil, twin = nil, route = nil, options = nil, retrig = false }
end

local function beatsOf(division)
    for _, d in ipairs(DIVISIONS) do
        if d[1] == division then
            return d[2]
        end
    end
    return 1
end

local function lfoOptions(l)
    local ids = l.cfg.ids
    local o = {}
    o.shape = ids.shape and SHAPES[param(ids.shape) + 1] or l.cfg.shape or "sine"
    o.rate = rateHz(param(ids.rate))
    o.sync = (param(ids.sync) > 0) and DIVISIONS[param(ids.div) + 1][1] or false
    local offset = ids.offset and param(ids.offset) / 100 or 0
    -- DEPTH is the share of the room the offset leaves: the lane stays in -1..1
    o.offset = offset
    o.depth = param(ids.depth) / 100 * (1 - abs(offset))
    o.phase = ids.phase and param(ids.phase) / 360 or 0
    o.width = ids.width and param(ids.width) / 100 or 0.5
    o.glide = ids.smooth and param(ids.smooth) / 100 or 0
    o.seed = ids.seed and param(ids.seed) or 1
    return o
end

local function with(options, extra)
    local t = {}
    for k, v in pairs(options) do
        t[k] = v
    end
    for k, v in pairs(extra) do
        t[k] = v
    end
    return t
end

local function lfoUpdate(l)
    local ids = l.cfg.ids
    local o = lfoOptions(l)
    l.options = o
    l.retrig = ids.retrig ~= nil and param(ids.retrig) == 1
    local cc = param(ids.cc) > 0
    local route = cc and (param(ids.ccNum) .. "/" .. param(ids.ccCh)) or "off"
    if route ~= l.route or not running(l.main) then
        -- made again, the lane and its twin from one start: they run in step
        stopModulation(l.main)
        stopModulation(l.twin)
        l.twin = nil
        local start = schedule.now()
        -- the lane, and the plugin's output (anton.lv2's CV out) when it has one
        local target = { { pipe = l.cfg.lane } }
        if l.cfg.output then
            target[2] = { output = l.cfg.output, name = l.cfg.name }
        end
        l.main = modulation.lfo(with(o, { start = start, target = target }))
        if cc then
            setCcRoute(l.cfg.ccControl, l.cfg.ccDevice, param(ids.ccNum), param(ids.ccCh))
            l.twin = modulation.lfo(with(unipolarTwin(o), {
                start = start, target = { control = l.cfg.ccControl, mode = "set" } }))
        end
        l.route = route
    else
        l.main:set(o)
        if l.twin then
            l.twin:set(unipolarTwin(o))
        end
    end
end

local function lfoRetrigger(l)
    if l.retrig and running(l.main) then
        l.main:trigger()
        if running(l.twin) then
            l.twin:trigger()
        end
    end
end

-- the scope: the lane over its last two cycles (the random shapes eight)
-- while it runs, else as many of what the controls make (from the same formulas; the random
-- shapes an example of their kind)

local function lfoHz(o)
    if o.sync then
        local _, _, bpm = modulation.position()
        return (bpm and bpm > 0 and bpm or 120) / 60 / beatsOf(o.sync)
    end
    return o.rate
end

-- a value -1..1 for each cycle k (an example of the random shapes: not
-- the engine's own sequence)
local function pseudo(seed, k)
    local x = (k * 1103515245 + seed * 12345 + 1) & 0x7FFFFFFF
    x = ((x ~ (x >> 13)) * 1274126177) & 0x7FFFFFFF
    x = x ~ (x >> 16)
    return (x % 2001) / 1000 - 1
end

local function ease(a, b, x)
    return a + (b - a) * (1 - math.cos(x * math.pi)) / 2
end

local function shapeAt(o, p)
    local k = floor(p)
    local f = p - k
    local w = clamp(o.width, 0.01, 0.99)
    local s = o.shape
    local g
    if s == "sine" then
        g = math.sin(f * 2 * math.pi)
    elseif s == "triangle" then
        g = (f < w) and (-1 + 2 * f / w) or (1 - 2 * (f - w) / (1 - w))
    elseif s == "saw" then
        g = 2 * f - 1
    elseif s == "ramp" then
        g = 1 - 2 * f
    elseif s == "square" then
        g = (f < w) and 1 or -1
    elseif s == "smooth" then
        g = ease(pseudo(o.seed, k), pseudo(o.seed, k + 1), f)
    else
        g = pseudo(o.seed, k)
        if o.glide > 0 and f < o.glide then
            g = ease(pseudo(o.seed, k - 1), g, f / o.glide)
        end
    end
    return o.offset + o.depth * g
end

local function lfoLabel(l)
    local o = l.options
    if not o then
        return l.cfg.name
    end
    local rate = o.sync or (o.rate < 10 and format("%.2f Hz", o.rate) or format("%.1f Hz", o.rate))
    return l.cfg.name .. "  " .. rate
end

local function lfoDraw(l, w, h, now, labelX, align)
    local o = l.options
    graphics.setColor(l.cfg.color)
    if o then
        local cycles = (o.shape == "random" or o.shape == "smooth") and 8 or 2
        if running(l.main) then
            trace(l.main, 2, 2, w - 4, h - 4, true, clamp(cycles * 1000 / lfoHz(o), 250, 10000), now)
        else
            local n = floor((w - 4) / 3)
            polyline(2, 2, w - 4, h - 4, n, true, function(i)
                return shapeAt(o, i / n * cycles + o.phase)
            end)
        end
    end
    graphics.print(labelX, 6, lfoLabel(l), floor(w / 2) - 12, align)
end
