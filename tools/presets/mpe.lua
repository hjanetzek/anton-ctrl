-- What the MPE presets share: every note has an id (Anton's note ids,
-- LUA-API.md "Anton extensions": midi.onNoteOn's trailing id,
-- midi.sendNoteOn's answer), its expressions (pitch in semitones, pressure,
-- timbre 0..1) go with the id (midi.onNoteExpression, midi.sendExpression),
-- and a note made from another names it (midi.parent). How the notes leave
-- is the host's: plain MIDI (pressure as poly pressure), zynthian's note
-- ring with the ids, MPE (member channels; the port map's encoding).

local NOTES = DEV + 1 -- the device the notes go out on (port 1, its channel set by Channel)

local NOTE_NAMES = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }

local function noteName(n)
    return NOTE_NAMES[n % 12 + 1] .. tostring(floor(n / 12) - 1)
end

function fmtNote(valueObject, value)
    return noteName(value)
end

function fmtOnOff(valueObject, value)
    return value > 0 and "On" or "Off"
end

-- Anton's note ids and expressions (a unit or an older Anton has none)
local function hasIds()
    return midi.sendExpression ~= nil and midi.parent ~= nil
end

local function notesPort()
    return devices.get(NOTES):getPort()
end

local function notesChannel()
    return devices.get(NOTES):getChannel()
end

-- the widgets, repainted when something they show changes (at most every
-- 40 ms: a stream of expressions does not repaint at its rate)
local widgets = {}
local dirty = false
local lastPaint = 0

local function repaintWidget()
    dirty = true
end

function timer.onTick()
    local now = schedule.now()
    if dirty and now - lastPaint >= 40 then
        dirty = false
        lastPaint = now
        for _, w in ipairs(widgets) do
            w:repaint()
        end
    end
end

local function needsIds(c)
    local b = c:getBounds()
    graphics.setColor(WHITE)
    graphics.print(0, floor(b[HEIGHT] / 2) - 8, "Needs Anton (note ids, API 22)", b[WIDTH],
                   ALIGN_CENTER)
end

-- a page shown again, on screen or in the background: drawn anew
function pages.onChange(newPage, oldPage)
    repaintWidget()
end

local function startWidgets(ids, paint)
    for _, id in ipairs(ids) do
        local w = controls.get(id)
        w:setPaintCallback(paint)
        widgets[#widgets + 1] = w
    end
    timer.setPeriod(20)
    timer.enable()
    ready = true
    repaintWidget()
    return hasIds()
end

-- a bar of v (0..1) at x, y
local function bar(x, y, w, h, v, color)
    graphics.setColor(GRID)
    graphics.drawRect(x, y, w, h)
    local fill = floor(clamp(v, 0, 1) * (w - 2) + 0.5)
    if fill > 0 then
        graphics.setColor(color)
        graphics.fillRect(x + 1, y + 1, fill, h - 2)
    end
end

-- a pitch offset (semitones, -range..range) as a bar from the middle
local function pitchBar(x, y, w, h, st, range, color)
    graphics.setColor(GRID)
    graphics.drawRect(x, y, w, h)
    local mid = x + floor(w / 2)
    graphics.drawLine(mid, y, mid, y + h - 1)
    local len = floor(clamp(st / range, -1, 1) * (w / 2 - 1) + 0.5)
    graphics.setColor(color)
    if len > 0 then
        graphics.fillRect(mid, y + 1, len, h - 2)
    elseif len < 0 then
        graphics.fillRect(mid + len, y + 1, -len, h - 2)
    end
end

-- the low 24 bits of an id, as the screen shows it (its origin is Anton's)
local function shortId(id)
    return format("%06X", (id or 0) % 0x1000000)
end
