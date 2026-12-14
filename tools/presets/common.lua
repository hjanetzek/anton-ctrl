-- What every preset of the bank shares: reading the controls, the formatters,
-- the MIDI CC output and the scope's drawing. The modulation itself runs in
-- Anton's engine (the `modulation` module, 1 kHz, no Lua per sample); this
-- script only sets it up when a control changes and draws the scope.

local floor, abs, max, min = math.floor, math.abs, math.max, math.min
local format = string.format

local DEV = 1 -- the device of the virtual parameters
local ready = false

-- a control's value as shown (the virtual parameters hold value - LOW)
local function param(id)
    return parameterMap.get(DEV, PT_VIRTUAL, id) + (LOW[id] or 0)
end

local function clamp(x, lo, hi)
    return max(lo, min(hi, x))
end

-- the divisions offered for SYNC, longest first, in beats (quarter notes)
local DIVISIONS = {
    { "4 bars", 16 }, { "2 bars", 8 }, { "1 bar", 4 }, { "1/2.", 3 }, { "1/2", 2 },
    { "1/2T", 4 / 3 }, { "1/4.", 1.5 }, { "1/4", 1 }, { "1/4T", 2 / 3 }, { "1/8.", 0.75 },
    { "1/8", 0.5 }, { "1/8T", 1 / 3 }, { "1/16.", 0.375 }, { "1/16", 0.25 }, { "1/16T", 1 / 6 },
}

-- RATE 0..1000: 0.02 Hz to 20 Hz, evenly in octaves
local function rateHz(x)
    return 0.02 * 1000 ^ (x / 1000)
end

-- the times of an envelope 0..1000: 1 ms to 10 s
local function seconds(x)
    return 0.001 * 10000 ^ (x / 1000)
end

-- the formatters the controls name

function fmtRate(valueObject, value)
    local hz = rateHz(value)
    return hz < 10 and format("%.2f Hz", hz) or format("%.1f Hz", hz)
end

function fmtPercent(valueObject, value)
    return format("%d%%", value)
end

function fmtSigned(valueObject, value)
    return value == 0 and "0%" or format("%+d%%", value)
end

function fmtSemitones(valueObject, value)
    return value == 0 and "0 st" or format("%+d st", value)
end

function fmtTime(valueObject, value)
    local s = seconds(value)
    if s < 0.1 then
        return format("%.1f ms", s * 1000)
    elseif s < 1 then
        return format("%d ms", floor(s * 1000 + 0.5))
    end
    return format("%.2f s", s)
end

function fmtDegrees(valueObject, value)
    return format("%d deg", value)
end

-- the MIDI CC output: a hidden control whose message is the controller (its
-- number and its device's channel set from CC NUM and CC CH), driven by a
-- twin of the modulation that sends 0..1 of the lane's range
local function setCcRoute(controlId, deviceId, number, channel)
    controls.get(controlId):getValue("value"):getMessage():setParameterNumber(number)
    devices.get(deviceId):setChannel(channel)
end

-- what the twin needs to send the lane's -1..1 as 0..1 of the controller
local function unipolarTwin(options)
    local twin = {}
    for k, v in pairs(options) do
        twin[k] = v
    end
    twin.depth = (options.depth or 1) / 2
    twin.offset = 0.5 + (options.offset or 0) / 2
    return twin
end

-- the scope

local GRID = 0x303030
local DIMMED = 0x606060

local function valueY(v, top, height, bipolar)
    local u = bipolar and (v + 1) / 2 or v
    return floor(top + (1 - clamp(u, 0, 1)) * (height - 1) + 0.5)
end

local function frame(c, bipolar)
    local b = c:getBounds()
    local w, h = b[WIDTH], b[HEIGHT]
    graphics.setColor(GRID)
    graphics.drawRect(0, 0, w, h)
    if bipolar then
        graphics.drawLine(1, floor(h / 2), w - 2, floor(h / 2))
    end
    return w, h
end

-- a polyline of f(i) for i = 0..n across the width (nil: a gap)
local function polyline(x, top, w, h, n, bipolar, f)
    local px, py
    for i = 0, n do
        local v = f(i)
        if v then
            local xx = floor(x + i * (w - 1) / n + 0.5)
            local yy = valueY(v, top, h, bipolar)
            if px then
                graphics.drawLine(px, py, xx, yy)
            end
            px, py = xx, yy
        else
            px = nil
        end
    end
    return px, py
end

-- the modulation's output over the last windowMs, the newest at the right
-- (m:valueAt is pure: a paint may ask it)
local function trace(m, x, top, w, h, bipolar, windowMs, now)
    local n = floor(w / 4)
    local px, py = polyline(x, top, w, h, n, bipolar, function(i)
        return m:valueAt(now - windowMs * (1 - i / n))
    end)
    if px then
        graphics.fillCircle(px, py, 3)
    end
end

local function needsAnton(c)
    local b = c:getBounds()
    graphics.setColor(WHITE)
    graphics.print(0, floor(b[HEIGHT] / 2) - 8, "Needs Anton (modulation engine)", b[WIDTH],
                   ALIGN_CENTER)
end

local function running(m)
    return m ~= nil and m:isRunning()
end

local function stopModulation(m)
    if running(m) then
        m:stop()
    end
end
