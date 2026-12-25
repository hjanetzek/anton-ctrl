-- MPE Arp: the notes held on the input, arpeggiated by Anton's engine (no
-- Lua per step): a pattern of modulation.arp's steps, free running at Rate
-- steps a second from the first note held (docs/patterns.md "Free
-- running"). Each step is made from the held note it plays (its parent,
-- "during the parent's life"), and the host's audio thread passes the held
-- note's pitch, pressure and timbre on to the step's note while both sound,
-- at the held note's frames (the arp's follow, API 27; docs/modulation.md
-- "Parents followed"). The script only configures: Rate, Gate, Mode (up,
-- down, as pressed), Octaves, Channel, and the steps again when the held
-- notes change.

local RATE, GATE, MODE, OCTAVES, CHANNEL = 1, 2, 3, 4, 5
local WIDGET = 40
local MODES = { "Up", "Down", "Order" }
local ARP_MODES = { "up", "down", "order" }

local held = {}       -- the held notes, as pressed (the widget's): {id, key, pressure}
local pattern = nil   -- the engine's pattern playing the arp
local list = {}       -- its steps now
local position = 0    -- the step playing (onStep), for the widget
local counts = { fills = 0 }

local function heldIndex(id)
    for i, n in ipairs(held) do
        if n.id == id then
            return i
        end
    end
    return nil
end

local function heldOf(id)
    local i = heldIndex(id)
    return i and held[i] or nil
end

-- the arp's steps from the notes held now (each made from its held note,
-- following its expressions: modulation.arp's default)
local function arpSteps()
    return modulation.arp{ mode = ARP_MODES[param(MODE) + 1], octaves = param(OCTAVES),
                           gate = param(GATE) / 100, follow = true }
end

local function onStep(step, bar)
    position = step
    repaintWidget()
end

-- the pattern as the controls and the held notes say: playing while notes
-- are held (from its first step when the first is pressed), stopped (its
-- notes off) when none is
local function update()
    if not pattern then
        return
    end
    list = arpSteps()
    counts.fills = counts.fills + 1
    pattern:set{ rate = param(RATE), channel = param(CHANNEL), device = NOTES }
    if #list == 0 then
        pattern:stop()
        position = 0
    else
        pattern:fill(list)
        if not pattern:isPlaying() then
            position = 1
            pattern:start()
        end
    end
    repaintWidget()
end

function midi.onNoteOn(midiInput, channel, key, velocity, id)
    if not id or not hasIds() then
        return
    end
    held[#held + 1] = { id = id, key = key }
    -- (the held notes take it after this callback)
    schedule.after(0, update)
    repaintWidget()
end

function midi.onNoteOff(midiInput, channel, key, velocity, id)
    local i = id and heldIndex(id)
    if i then
        table.remove(held, i)
    end
    schedule.after(0, update)
    repaintWidget()
end

-- a held note's expression: shown (the host passes it on to the arp's
-- notes itself)
function midi.onNoteExpression(id, kind, value)
    local n = heldOf(id)
    if n and kind == "pressure" then
        n.pressure = value
        repaintWidget()
    end
end

-- for the tests: what it holds and plays, as one line
arp = {}

function arp.describe()
    local keys, parents = {}, {}
    for _, n in ipairs(held) do
        keys[#keys + 1] = noteName(n.key)
    end
    for _, s in ipairs(list) do
        parents[#parents + 1] = format("%s<%x", noteName(s.note), s.parent or 0)
    end
    local g = pattern and pattern:get() or {}
    return format("held=%s fills=%d playing=%s rate=%s sounding=%d steps=%s", table.concat(keys, ","),
                  counts.fills, tostring(pattern and pattern:isPlaying()), tostring(g.rate),
                  g.sounding or 0, table.concat(parents, ","))
end

function onParam(valueObject, value)
    if ready and pattern then
        update()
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
    if not hasIds() or not modulation or not modulation.pattern then
        needsIds(c)
        return
    end
    local w, h = frame(c, false)
    graphics.setColor(WHITE)
    graphics.print(8, 4, format("MPE Arp  %s  %d/s  %d oct  ch %d", MODES[param(MODE) + 1],
                                param(RATE), param(OCTAVES), param(CHANNEL)), w - 16, ALIGN_LEFT)
    local n = max(1, #list)
    local cell = (w - 16) / n
    for i, s in ipairs(list) do
        local x = floor(8 + (i - 1) * cell)
        local bw = max(4, floor(cell) - 4)
        graphics.setColor(i == position and GREEN or GRID)
        graphics.fillRect(x, 40, bw, h - 90)
        local parent = s.parent and heldOf(s.parent)
        bar(x, h - 44, bw, 10, parent and parent.pressure or 0, ORANGE)
        graphics.setColor(WHITE)
        graphics.print(x, h - 28, noteName(s.note), bw, ALIGN_CENTER)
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
    if hasIds() and modulation and modulation.pattern then
        pattern = modulation.pattern{ steps = 1, rate = param(RATE), channel = param(CHANNEL),
                                      device = NOTES, playing = false, onStep = onStep }
    end
    startWidgets({ WIDGET }, paintArp)
end
