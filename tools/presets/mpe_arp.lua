-- MPE Arp: the notes held on the input, arpeggiated; each note of the arp
-- is made from the held note it plays (midi.parent(id): "during the
-- parent's life", so a host that follows parents gives it that note's
-- modulation as it is now), and the held note's expressions (its pressure,
-- its pitch) follow onto the arp's notes while they sound. Rate (steps a
-- second), Gate, Mode (up, down, as pressed), Octaves, Channel.

local RATE, GATE, MODE, OCTAVES, CHANNEL = 1, 2, 3, 4, 5
local WIDGET = 40
local MODES = { "Up", "Down", "Order" }

local held = {}      -- the held notes, as pressed: {id, key, velocity, pitch, pressure, timbre}
local sounding = {}  -- the arp's notes sounding: {id, parent, key}
local position = 0   -- the arp's step
local ticker = nil
local counts = { steps = 0, forwarded = 0 }

local function heldIndex(id)
    for i, n in ipairs(held) do
        if n.id == id then
            return i
        end
    end
    return nil
end

-- the arp's sequence: the held notes in the mode's order, over the octaves
local function sequence()
    local list = {}
    for _, n in ipairs(held) do
        list[#list + 1] = n
    end
    local mode = MODES[param(MODE) + 1]
    if mode ~= "Order" then
        table.sort(list, function(a, b)
            return a.key < b.key
        end)
    end
    local out = {}
    for octave = 0, param(OCTAVES) - 1 do
        for _, n in ipairs(list) do
            out[#out + 1] = { parent = n, key = n.key + 12 * octave }
        end
    end
    if mode == "Down" then
        local reversed = {}
        for i = #out, 1, -1 do
            reversed[#reversed + 1] = out[i]
        end
        out = reversed
    end
    return out
end

local function stepMs()
    return floor(1000 / param(RATE) + 0.5)
end

local function release(s)
    midi.sendNoteOff(notesPort(), param(CHANNEL), s.key, 0)
    for i, x in ipairs(sounding) do
        if x == s then
            table.remove(sounding, i)
            break
        end
    end
end

local function step()
    local list = sequence()
    if #list == 0 then
        return
    end
    position = position % #list + 1
    local e = list[position]
    if e.key > 127 then
        return
    end
    -- made from the held note, during its life
    midi.parent(e.parent.id)
    local id = midi.sendNoteOn(notesPort(), param(CHANNEL), e.key, e.parent.velocity)
    midi.parent()
    local s = { id = id, parent = e.parent.id, key = e.key }
    sounding[#sounding + 1] = s
    counts.steps = counts.steps + 1
    -- the parent's expressions as they are now
    for _, kind in ipairs({ "pitch", "pressure", "timbre" }) do
        if e.parent[kind] then
            midi.sendExpression(id, kind, e.parent[kind])
        end
    end
    schedule.after(max(1, floor(stepMs() * param(GATE) / 100 + 0.5)), release, s)
    repaintWidget()
end

local function restart()
    if ticker then
        schedule.cancel(ticker)
        ticker = nil
    end
    if #held > 0 then
        ticker = schedule.every(stepMs(), step)
    end
end

function midi.onNoteOn(midiInput, channel, key, velocity, id)
    if not id or not hasIds() then
        return
    end
    held[#held + 1] = { id = id, key = key, velocity = velocity }
    if #held == 1 then
        position = 0
        restart()
        step()
    end
    repaintWidget()
end

function midi.onNoteOff(midiInput, channel, key, velocity, id)
    local i = id and heldIndex(id)
    if i then
        table.remove(held, i)
    end
    if #held == 0 then
        restart()
    end
    repaintWidget()
end

-- a held note's expression: kept (for its next arp notes) and onto its
-- arp notes sounding now
function midi.onNoteExpression(id, kind, value)
    local i = heldIndex(id)
    if not i then
        return
    end
    held[i][kind] = value
    for _, s in ipairs(sounding) do
        if s.parent == id then
            midi.sendExpression(s.id, kind, value)
            counts.forwarded = counts.forwarded + 1
        end
    end
end

-- for the tests: what it holds and plays, as one line
arp = {}

function arp.describe()
    local keys, parents = {}, {}
    for _, n in ipairs(held) do
        keys[#keys + 1] = noteName(n.key)
    end
    for _, s in ipairs(sounding) do
        parents[#parents + 1] = format("%s<%x", noteName(s.key), s.parent)
    end
    return format("held=%s steps=%d forwarded=%d sounding=%s", table.concat(keys, ","),
                  counts.steps, counts.forwarded, table.concat(parents, ","))
end

function onParam(valueObject, value)
    if ready and ticker then
        restart()
    end
    repaintWidget()
end

function fmtMode(valueObject, value)
    return MODES[value + 1]
end

function fmtSteps(valueObject, value)
    return format("%d/s", value)
end

local function paintArp(c)
    if not hasIds() then
        needsIds(c)
        return
    end
    local w, h = frame(c, false)
    graphics.setColor(WHITE)
    graphics.print(8, 4, format("MPE Arp  %s  %d/s  %d oct  ch %d", MODES[param(MODE) + 1],
                                param(RATE), param(OCTAVES), param(CHANNEL)), w - 16, ALIGN_LEFT)
    local list = sequence()
    local n = max(1, #list)
    local cell = (w - 16) / n
    for i, e in ipairs(list) do
        local x = floor(8 + (i - 1) * cell)
        local bw = max(4, floor(cell) - 4)
        graphics.setColor(i == position and GREEN or GRID)
        graphics.fillRect(x, 40, bw, h - 90)
        bar(x, h - 44, bw, 10, e.parent.pressure or 0, ORANGE)
        graphics.setColor(WHITE)
        graphics.print(x, h - 28, noteName(e.key), bw, ALIGN_CENTER)
    end
    if #list == 0 then
        graphics.setColor(DIMMED)
        graphics.print(0, floor(h / 2) - 8, "Hold notes on Port 1", w, ALIGN_CENTER)
    end
end

function preset.onReady()
    -- only the arp's notes go on, not the held ones too: the unit's router
    -- forwards none of the input's (Anton's midi.thru, API 25)
    if midi.thru then
        midi.thru(false)
    end
    startWidgets({ WIDGET }, paintArp)
end
