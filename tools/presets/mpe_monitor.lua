-- MPE Monitor: the notes that come in, each with its id, and the
-- expressions that reach it (pressure from poly pressure; an MPE device's
-- member channels: pitch, pressure and timbre). Thru: the notes go on to the
-- Notes device, each made from the note it plays (midi.parent: its id),
-- its expressions after it.

local THRU, RANGE = 1, 2
local WIDGET = 40
local ROWS = 8

local notes = {}   -- by id: {id, key, channel, velocity, port, pitch, pressure, timbre, out}
local order = {}   -- the ids sounding, oldest first
local counts = { on = 0, off = 0, expression = 0, unknown = 0 }
local last = ""    -- the latest event, as the screen shows it

local function forget(id)
    notes[id] = nil
    for i, x in ipairs(order) do
        if x == id then
            table.remove(order, i)
            break
        end
    end
end

local function noteOn(midiInput, channel, key, velocity, id)
    if not id then
        return
    end
    counts.on = counts.on + 1
    local n = { id = id, key = key, channel = channel, velocity = velocity,
                port = midiInput.port, pitch = 0, pressure = 0, timbre = 0 }
    if notes[id] then
        forget(id)
    end
    notes[id] = n
    order[#order + 1] = id
    if param(THRU) > 0 and hasIds() then
        midi.parent(id)
        n.out = midi.sendNoteOn(notesPort(), notesChannel(), key, velocity)
        midi.parent()
    end
    last = format("on  %s %s ch %d vel %d", shortId(id), noteName(key), channel, velocity)
    repaintWidget()
end

local function noteOff(midiInput, channel, key, velocity, id)
    counts.off = counts.off + 1
    local n = id and notes[id]
    if n then
        if n.out then
            midi.sendNoteOff(notesPort(), notesChannel(), n.key, 0)
        end
        forget(id)
    end
    last = format("off %s %s ch %d", shortId(id), noteName(key), channel)
    repaintWidget()
end

function midi.onNoteOn(midiInput, channel, key, velocity, id)
    noteOn(midiInput, channel, key, velocity, id)
end

function midi.onNoteOff(midiInput, channel, key, velocity, id)
    noteOff(midiInput, channel, key, velocity, id)
end

function midi.onNoteExpression(id, kind, value)
    local n = notes[id]
    if not n then
        counts.unknown = counts.unknown + 1
        return
    end
    counts.expression = counts.expression + 1
    n[kind] = value
    if n.out then
        midi.sendExpression(n.out, kind, value)
    end
    last = format("%s %s %.3f", kind, shortId(id), value)
    repaintWidget()
end

-- for the tests and the curious: what it saw, as one line
monitor = {}

function monitor.describe()
    local parts = {}
    for _, id in ipairs(order) do
        local n = notes[id]
        parts[#parts + 1] = format("%s:%x:%.2f:%.2f:%.2f%s", noteName(n.key), id, n.pressure,
                                   n.pitch, n.timbre, n.out and format(">%x", n.out) or "")
    end
    return format("on=%d off=%d expr=%d unknown=%d sounding=%d [%s]", counts.on, counts.off,
                  counts.expression, counts.unknown, #order, table.concat(parts, " "))
end

function onParam(valueObject, value)
    repaintWidget()
end

local function paintMonitor(c)
    if not hasIds() then
        needsIds(c)
        return
    end
    local w, h = frame(c, false)
    graphics.setColor(WHITE)
    graphics.print(8, 4, format("MPE Monitor  %d sounding  on %d  off %d  expr %d", #order,
                                counts.on, counts.off, counts.expression), w - 16, ALIGN_LEFT)
    local top, rowH = 26, floor((h - 50) / ROWS)
    local range = max(1, param(RANGE))
    local first = max(1, #order - ROWS + 1)
    for row = 0, ROWS - 1 do
        local id = order[first + row]
        local n = id and notes[id]
        local y = top + row * rowH
        if n then
            graphics.setColor(n.out and GREEN or WHITE)
            graphics.print(8, y, format("%-4s ch%-2d %s", noteName(n.key), n.channel, shortId(id)),
                           150, ALIGN_LEFT)
            local bw = floor((w - 180) / 3) - 8
            bar(170, y + 2, bw, rowH - 6, n.pressure, ORANGE)
            pitchBar(178 + bw, y + 2, bw, rowH - 6, n.pitch, range, BLUE)
            bar(186 + 2 * bw, y + 2, bw, rowH - 6, n.timbre, PURPLE)
        end
    end
    graphics.setColor(DIMMED)
    graphics.print(8, h - 20, last, w - 16, ALIGN_LEFT)
end

function preset.onReady()
    startWidgets({ WIDGET }, paintMonitor)
end
