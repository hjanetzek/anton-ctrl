-- LANE LFO: an LFO in Lua on a data pipe (a lane), Anton's own stand-in for
-- the community's LFO presets in the tests CI runs (tests/anton_test.py,
-- tests/engine_test.py; the layout is made by tools/make_ci_fixtures.py).
--
--   page LFO:    1 RATE (Hz x 100)  2 DEPTH (/127)  3 SHAPE (SINE, TRIANGLE,
--                SQUARE, SAW)  4 PHASE (/128 of a cycle)  5 SMOOTH (a one
--                pole's %)  6 SCOPE (a widget, paint only: a cycle of the
--                shape at DEPTH)
--   page Config: 10 CC OUT (the LFO as a CC too)  11 CHANNEL  12 CC (touch
--                only, no knobs)
--
-- 50 samples a second from the timer, the phase taken from the clock (a
-- late tick does not bend it), to the pipe config.pipeName ("output" unless
-- the slot's data names another); -1..1. The data (persistJson) is read
-- at the load and written only by setPipeName(), so a state's data is what
-- was persisted.
--
-- Copyright (C) 2026 the Anton authors. Free software under the GNU General
-- Public License, version 3 (GPL-3.0-only), as the rest of Anton.

local TWO_PI = 6.283185307179586 -- (math.pi is 3.1415 here, as on the unit)
local RATE, DEPTH, SHAPE, PHASE, SMOOTH, SCOPE = 1, 2, 3, 4, 5, 6
local CC_OUT, CHANNEL, CC = 10, 11, 12
local config = { pipeName = "output" }
local output = nil
local start = schedule.now()
local smoothed = 0
local lastCc = -1

local function value(id)
    return controls.get(id):getValue("value"):getValue()
end

-- the shape at phase 0..1: -1..1
local function shape(kind, phase)
    if kind == 0 then
        return math.sin(phase * TWO_PI)
    elseif kind == 1 then
        return 1 - 4 * math.abs(((phase + 0.25) % 1) - 0.5)
    elseif kind == 2 then
        return phase < 0.5 and 1 or -1
    end
    return 2 * phase - 1
end

local function openPipe()
    if output then
        pipe.release(output)
    end
    output = pipe.acquire(config.pipeName)
end

function setPipeName(name)
    config.pipeName = name
    persistJson(json.encode(config))
    openPipe()
end

local function paintScope(c)
    local b = c:getBounds()
    local kind, depth = value(SHAPE), value(DEPTH) / 127
    local mid = b[4] // 2
    graphics.setColor(0x303030)
    graphics.drawLine(0, mid, b[3] - 1, mid)
    graphics.setColor(BLUE)
    local px, py = 0, mid
    for x = 0, b[3] - 1, 2 do
        local y = mid - math.floor(shape(kind, x / b[3]) * depth * (mid - 2) + 0.5)
        if x > 0 then
            graphics.drawLine(px, py, x, y)
        end
        px, py = x, y
    end
end

timer.setPeriod(20)

function timer.onTick()
    if not output then
        return
    end
    local t = (schedule.now() - start) / 1000
    local phase = (t * value(RATE) / 100 + value(PHASE) / 128) % 1
    local v = shape(value(SHAPE), phase) * value(DEPTH) / 127
    local k = value(SMOOTH) / 100
    smoothed = smoothed * k + v * (1 - k)
    v = math.max(-1, math.min(1, smoothed))
    pipe.send(output, v)
    if value(CC_OUT) > 0 then
        local cc = math.floor((v + 1) * 63.5 + 0.5)
        if cc ~= lastCc then
            lastCc = cc
            midi.sendControlChange(PORT_1, value(CHANNEL), value(CC), cc)
        end
    end
end

function preset.onReady()
    local text = recallJson()
    if text then
        local ok, saved = pcall(json.decode, text)
        if ok and type(saved) == "table" and type(saved.pipeName) == "string" then
            config = saved
        end
    end
    openPipe()
    local scope = controls.get(SCOPE)
    scope:setPaintCallback(paintScope)
    scope:repaint()
    timer.enable()
end
