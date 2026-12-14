-- The modulation engine's test fixture (tests/modulation.sim,
-- tests/modulation_test.py; docs/modulation.md).
--
--   1 CUTOFF  CC 74, 7 bit       a parameter target
--   2 FINE    CC 1, 14 bit       a parameter target
--   3 RES     NRPN 300, 14 bit   a parameter target
--   4 VIRT    virtual            not a target (no MIDI)
--   5 SCOPE   custom             its paint makes a modulation when asked
--                                (paint purity)
--   6 CMD     virtual            command(): the library tests' scenarios,
--                                each prints what it found ("MOD ...")
--   7 FUZZ    virtual, 14 bit    fuzz(): the value's bits pick a call of the
--                                API and its options (the fuzz harness's api
--                                target sets it), in pcall
--
-- At onReady: a 2 Hz unipolar sine on the pipe "lfo" (the running
-- modulation of the teardown and two-source tests).
-- (math.pi is 3.1415 in this firmware, as on the unit)
local TWO_PI = 6.283185307179586
local floor = math.floor

-- the shapes as LUA-API.md gives them, written again here
shapes = {
    sine = function(p) return math.sin(p * TWO_PI) end,
    triangle = function(p, w)
        if p < w then return -1 + 2 * p / w end
        return 1 - 2 * (p - w) / (1 - w)
    end,
    saw = function(p) return 2 * p - 1 end,
    ramp = function(p) return 1 - 2 * p end,
    square = function(p, w) return (p < w) and 1 or -1 end,
}

-- the largest difference between an LFO's valueAt and the formula, and
-- between its latest sample (at its own time stamp) and the formula
function verify(shape, rate, phase, width, depth, offset, bipolar)
    local t0 = schedule.now() - 5000.25
    local m = modulation.lfo{ shape = shape, rate = rate, phase = phase, width = width,
                              depth = depth, offset = offset, bipolar = bipolar, start = t0 }
    local function formula(t)
        local p = ((t - t0) / 1000 * rate + phase) % 1
        local g = shapes[shape](p, width)
        if not bipolar then g = (g + 1) / 2 end
        return offset + depth * g
    end
    local worst = 0
    for k = 0, 2000, 37 do
        local t = t0 + k + 0.5
        worst = math.max(worst, math.abs(m:valueAt(t) - formula(t)))
    end
    local v, at = m:value()
    local sampled = math.abs(v - formula(at))
    m:stop()
    return worst, sampled
end

function near(a, b, eps)
    return math.abs(a - b) <= (eps or 1e-4)
end

lfo = modulation and modulation.lfo{ shape = "sine", rate = 2, bipolar = false,
                                     target = { pipe = "lfo" } }

local paintMakes = false
local made = nil
local paints = 0

local function scopePaint(c)
    paints = paints + 1
    graphics.setColor(WHITE)
    graphics.print(4, 4, "SCOPE " .. paints, 138, LEFT, REGULAR, SMALL)
    if paintMakes then
        made = modulation.lfo{ rate = 1, target = { pipe = "painted" } }
        print("MOD painted made=" .. tostring(made ~= nil))
    end
end

function preset.onReady()
    local scope = controls.get(5)
    if scope then
        scope:setPaintCallback(scopePaint)
    end
end

local function stats(tag)
    local s = modulation.stats()
    print(string.format("MOD %s active=%d all=%d samples=%d sent=%d coalesced=%d errors=%d",
                        tag, s.active, s.allActive, s.samples, s.sent, s.coalesced, s.errors))
end

extra = {}

function command(valueObject, value)
    value = floor(value)
    if value == 0 or not modulation then
        return
    end
    if value == 1 then
        stats("stats")
    elseif value == 2 then
        -- a callback that never returns: the watchdog cuts it, the engine runs on
        extra.loop = modulation.lfo{ rate = 1, target = { fn = function(v)
            loops = (loops or 0) + 1
            while true do end
        end, rate = 1 } }
        print("MOD loop made")
    elseif value == 3 then
        -- a saw over CUTOFF's whole range, its MIDI out at most 50 a second
        extra.saw = modulation.lfo{ shape = "saw", rate = 2, bipolar = false,
                                    target = { control = 1, mode = "set", rate = 50 } }
        print("MOD saw made")
    elseif value == 4 then
        -- a square on the beat: CUTOFF 127 on every beat, 0 on its second half
        extra.beat = modulation.lfo{ shape = "square", sync = "1/4", bipolar = false,
                                     target = { control = 1, mode = "set", rate = 1000 } }
        print("MOD beat made")
    elseif value == 5 then
        print("MOD stopped " .. modulation.stopAll())
        lfo = nil
        extra = {}
    elseif value == 6 then
        paintMakes = true
        made = nil
        controls.get(5):repaint()
    elseif value == 7 then
        paintMakes = false
        print("MOD made=" .. tostring(made ~= nil) .. " running="
              .. tostring(made ~= nil and made:isRunning()))
        if made then made:stop() end
        made = nil
    elseif value == 8 then
        -- an envelope on CUTOFF, every note on the source's input
        extra.env = modulation.envelope{ attack = 0, decay = 0.2, note = true,
                                         target = { control = 1, mode = "set", rate = 1000 } }
        print("MOD envelope made")
    elseif value == 9 then
        print("MOD loops=" .. tostring(loops or 0))
    end
end

-- the fuzz harness's api target (tests/fuzz/fuzz_api.cpp): any value picks
-- a call and its options, good and bad; errors are caught
local fuzzShapes = { "sine", "triangle", "saw", "ramp", "square", "random", "smooth", "table",
                     "x" }
local fuzzSyncs = { false, false, false, "1/4", "1/8T", "2 bars", 0, 3.5, "4/4.", "bad" }
local fuzzTargets = {
    false, { pipe = "fz" }, { control = 1 }, { pipe = "fy" }, { control = 3, rate = 30 },
    { control = 4 },
    { control = 2, mode = "set", rate = 1000 }, { fn = function() end, rate = 100 },
    { device = 1, type = PT_NRPN, number = 300 }, { { pipe = "a" }, { control = 3 } },
    { pipe = "" }, { control = 99 },
}
local fuzzMade = {}
local fuzzCalls, fuzzOk = 0, 0

local function fuzzOne(v)
    fuzzCalls = fuzzCalls + 1
    local function pick(list, bits)
        return list[(bits % rawlen(list)) + 1]
    end
    local options = {
        shape = pick(fuzzShapes, v >> 2),
        rate = ((v >> 5) % 13 == 0) and 0 or 0.1 + ((v >> 5) % 16) * 0.37,
        sync = pick(fuzzSyncs, v >> 6) or nil,
        phase = (v % 5) - 2.5,
        depth = ((v >> 3) % 4) - 1.5,
        width = (v % 11) / 10,
        bipolar = (v & 4) ~= 0,
        glide = (v % 3) / 2,
        start = schedule.now() - (v % 1000),
        sustain = ((v >> 7) % 3 == 0) and nil or ((v >> 7) % 3) / 2,
        attack = (v % 4) / 100,
        note = ((v >> 9) % 3 == 0) and true or nil,
        target = pick(fuzzTargets, v >> 8) or nil,
        table = ((v >> 10) % 2 == 0) and { 0, 1, -1 } or nil,
        values = ((v >> 11) % 4 ~= 0) and { 0.1, 0.5, 0.9 } or nil,
    }
    if options.shape == "table" and not options.table then
        options.table = nil
    end
    local kind = v % 3
    if kind ~= 0 then
        options.shape, options.table = nil, nil
    end
    local maker = (kind == 0) and modulation.lfo or (kind == 1) and modulation.envelope
                  or modulation.steps
    local ok, m = pcall(maker, options)
    if ok and m then
        fuzzMade[rawlen(fuzzMade) + 1] = m
        fuzzOk = fuzzOk + 1
    end
    local any = fuzzMade[(v % math.max(1, rawlen(fuzzMade))) + 1]
    if any then
        pcall(any.set, any, { rate = (v % 9) + 0.5, sync = pick(fuzzSyncs, v >> 4) or nil })
        pcall(any.trigger, any, (v % 3) / 2)
        pcall(any.release, any)
        pcall(any.valueAt, any, schedule.now() + (v % 100))
        pcall(any.value, any)
        if (v % 4) == 0 then
            pcall(any.stop, any)
        end
    end
    -- the note patterns (luaPattern.cpp): made, edited, filled from the
    -- generators, rendered, stopped, removed, good options and bad
    if modulation.pattern then
        local divisions = { "1/16", "1/8T", "1/4.", "1/32", 0.3, "1/x", 99 }
        local ok, p = pcall(modulation.pattern, {
            steps = ((v >> 3) % 9 == 0) and 0 or (v % 70),
            division = pick(divisions, v >> 4), swing = ((v >> 5) % 5) / 5,
            device = ((v >> 6) % 4 == 0) and 5 or 1, transpose = (v % 200) - 100,
            octave = (v % 23) - 11, seed = v, mute = (v & 2) ~= 0 })
        if ok and p then
            fuzzMade[rawlen(fuzzMade) + 1] = p
        end
        local any = fuzzMade[(v % math.max(1, rawlen(fuzzMade))) + 1]
        if any and any.fill then
            pcall(any.set, any, { step = (v % 70), note = v % 140, ratchet = v % 6,
                                  probability = ((v >> 2) % 3) / 2, tie = (v & 8) ~= 0,
                                  offset = ((v >> 4) % 5) / 4 - 0.5, gate = ((v >> 6) % 5) / 3 })
            -- the generators raise on bad options too: inside the pcall
            pcall(function() any:fill(modulation.euclid{ hits = v % 9, steps = (v % 64) + 1, rotate = v % 7 }) end)
            pcall(function() any:fill(modulation.arp{ mode = pick({ "up", "down", "updown", "random", "order", "x" }, v),
                                                      octaves = (v % 4) + 1, notes = { v % 128, (v >> 3) % 128 } }) end)
            pcall(function() any:fill(modulation.random{ steps = (v % 64) + 1, density = (v % 11) / 10, seed = v }) end)
            pcall(any.render, any, v % 50, v % 70, 60 + v % 200)
            pcall(any.set, any, { division = pick(divisions, v), channel = (v % 17), swing = "60%" })
            if (v % 3) == 0 then pcall(any.stop, any) elseif (v % 3) == 1 then pcall(any.start, any) end
            if (v % 5) == 0 then pcall(any.remove, any) end
        end
    end
    if rawlen(fuzzMade) > 12 or (v % 97) == 0 then
        modulation.stopAll()
        fuzzMade = {}
    end
end

-- a value function runs once a map pass with the latest value: six calls
-- from each, the value's bits stirred
function fuzz(valueObject, value)
    local v = math.floor(value)
    -- 0: the preset's load (a value function runs with its default)
    if not modulation or v == 0 then
        return
    end
    for i = 1, 6 do
        fuzzOne(v)
        v = (v * 40503 + i * 977) % 16384
    end
    print("MOD fuzz calls=" .. fuzzCalls .. " made=" .. fuzzOk)
end
