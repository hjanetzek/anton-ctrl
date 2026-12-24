-- Per-Note Envelope: an ADSR envelope of each note's own (Anton's per-note
-- modulation, API 26: modulation.envelope{ perNote = true }) sent as that
-- note's expression: its timbre, pressure or pitch (on an output encoded
-- MPE: the note's member channel's CC 74, channel pressure or bend), the
-- note's velocity scaling its peak as much as Velocity says; a per-note LFO
-- beside it (LFO: its expression, off by default), its phase from each
-- note's start. The notes come in on Port 1: Follow "Thru" follows them as
-- the unit's thru plays them on (keyboard -> Anton -> MPE synth: the
-- envelopes follow the notes in, the thru keeps their ids), "Played" plays
-- each note itself (the thru off; each made from the note it plays) and
-- follows the notes it sends.

local ATTACK, DECAY, SUSTAIN, RELEASE, VELO, FOLLOW = 1, 2, 3, 4, 5, 6
local TARGET, RANGE, LFO, LFO_RATE, LFO_DEPTH = 7, 8, 9, 10, 11

-- the controls of each layout: the mk2's one page; the Mini's two
-- (Envelope, Target), its buttons from 300 (Prev, Next)
local ID = layoutIds{
    mk2 = { probe = 40, widget = 40 },
    mini = { probe = 240, widget = 240, buttons = 300, pages = 2 },
}

local KINDS = { "timbre", "pressure", "pitch" }
local LFO_KINDS = { nil, "timbre", "pressure", "pitch" }

local env = nil -- the per-note envelope
local lfo = nil -- the per-note LFO (nil: off)
local made = nil -- the target and the notes they were made for
local played = {} -- Follow "Played": a note in's id -> the note played for it

-- Anton's per-note modulation (API 26)
local function hasPerNote()
    return hasIds() and modulation ~= nil and modulation.stats().voicesStarted ~= nil
end

local function following()
    return param(FOLLOW) == 1 and "out" or "in"
end

-- the envelope's options: pitch as Range semitones at the peak (the target's
-- range 24: -1..1 of it, the level 0..1 mapped there), timbre and pressure
-- the level itself
local function envOptions()
    local o = { attack = seconds(param(ATTACK)), decay = seconds(param(DECAY)),
                sustain = param(SUSTAIN) / 100, release = seconds(param(RELEASE)),
                velocity = param(VELO) / 100 }
    if KINDS[param(TARGET) + 1] == "pitch" then
        o.depth = param(RANGE) / 48
        o.offset = param(RANGE) / 48
    else
        o.depth, o.offset = 1, 0
    end
    return o
end

-- the LFO's: a sine around the middle (timbre, pressure: 0.5 +- depth / 2)
-- or around the note's pitch (+- depth semitones)
local function lfoOptions(kind)
    local d = param(LFO_DEPTH) / 100
    local o = { rate = rateHz(param(LFO_RATE)) }
    if kind == "pitch" then
        o.depth, o.offset = d, 0
    else
        o.depth, o.offset = d, 0.5 - d / 2
    end
    return o
end

local function update()
    local kind = KINDS[param(TARGET) + 1]
    local lfoKind = LFO_KINDS[param(LFO) + 1]
    if lfoKind == kind then
        lfoKind = nil -- (two values for one expression would take turns)
    end
    local notes = following()
    local key = kind .. "/" .. tostring(lfoKind) .. "/" .. notes
    if key ~= made or not running(env) then
        stopModulation(env)
        stopModulation(lfo)
        local o = envOptions()
        o.perNote, o.notes = true, notes
        o.target = { expression = kind, range = 24 }
        env = modulation.envelope(o)
        lfo = nil
        if lfoKind then
            local l = lfoOptions(lfoKind)
            l.perNote, l.notes, l.shape, l.bipolar = true, notes, "sine", true
            l.target = { expression = lfoKind, range = 1 }
            lfo = modulation.lfo(l)
        end
        made = key
    else
        env:set(envOptions())
        if lfoKind and running(lfo) then
            lfo:set(lfoOptions(lfoKind))
        end
    end
    -- Played: the preset plays the notes (the thru would play them twice)
    midi.thru(notes == "in")
    repaintWidget()
end

function onParam(valueObject, value)
    if ready and hasPerNote() then
        update()
    end
end

function fmtFollow(valueObject, value)
    return value == 1 and "Played" or "Thru"
end

-- Follow "Played": each note in played on by the preset, made from it
function midi.onNoteOn(midiInput, channel, key, velocity, id)
    if ready and id and following() == "out" then
        midi.parent(id)
        played[id] = midi.sendNoteOn(notesPort(), channel, key, velocity)
        midi.parent()
    end
end

function midi.onNoteOff(midiInput, channel, key, velocity, id)
    if id and played[id] then
        midi.sendNoteOff(notesPort(), channel, key, 0)
        played[id] = nil
    end
end

function midi.onNoteExpression(id, kind, value)
    if played[id] then
        midi.sendExpression(played[id], kind, value)
    end
end

-- the widget: the envelope's shape, and a bar for each voice sounding (its
-- level now, its note's name)

local function segment(s)
    return 0.15 + math.log(s / 0.001, 10) / 4
end

local function outline(x, y, w, h, o)
    local a, d, r = segment(o.attack), segment(o.decay), segment(o.release)
    local hold = (a + d + r) / 3
    local scale = (w - 1) / (a + d + hold + r)
    local x1 = x + a * scale
    local x2 = x1 + d * scale
    local x3 = x2 + hold * scale
    local x4 = x3 + r * scale
    local yS = valueY(o.sustain, y, h, false)
    local y0, y1 = valueY(0, y, h, false), valueY(1, y, h, false)
    graphics.drawLine(x, y0, floor(x1), y1)
    graphics.drawLine(floor(x1), y1, floor(x2), yS)
    graphics.drawLine(floor(x2), yS, floor(x3), yS)
    graphics.drawLine(floor(x3), yS, floor(x4), y0)
end

local function paintVoices(c)
    if not hasPerNote() then
        local b = c:getBounds()
        graphics.setColor(WHITE)
        graphics.print(0, floor(b[HEIGHT] / 2) - 8, "Needs Anton (per-note modulation, API 26)",
                       b[WIDTH], ALIGN_CENTER)
        return
    end
    local w, h = frame(c, false)
    local kind = KINDS[param(TARGET) + 1]
    graphics.setColor(WHITE)
    graphics.print(8, 4, format("Per-Note Envelope  %s%s  %s", kind,
                                kind == "pitch" and format(" %+d st", param(RANGE)) or "",
                                fmtFollow(nil, param(FOLLOW))), w - 16, ALIGN_LEFT)
    local top = 26
    local left = floor(w / 3)
    graphics.setColor(GREEN)
    outline(8, top, left - 16, h - top - 8, envOptions())
    if not running(env) then
        return
    end
    local voices = env:voices()
    local n = #voices
    local cell = (w - left - 8) / 16
    for i, v in ipairs(voices) do
        local x = floor(left + (i - 1) * cell)
        local bw = max(2, floor(cell) - 3)
        local level = v.value
        if kind == "pitch" then
            level = param(RANGE) ~= 0 and level * 24 / param(RANGE) or 0
        end
        graphics.setColor(GRID)
        graphics.drawRect(x, top, bw, h - top - 26)
        local fill = floor(clamp(level, 0, 1) * (h - top - 28) + 0.5)
        graphics.setColor(v.released and DIMMED or ORANGE)
        if fill > 0 then
            graphics.fillRect(x + 1, h - 27 - fill, bw - 2, fill)
        end
        graphics.setColor(WHITE)
        graphics.print(x, h - 22, noteName(v.key), bw + 2, ALIGN_CENTER)
    end
    if n == 0 then
        graphics.setColor(DIMMED)
        graphics.print(left, floor(h / 2), "no notes", w - left - 8, ALIGN_CENTER)
    end
end

-- the voices move while notes sound: the widget repainted every 40 ms then
function timer.onTick()
    local now = schedule.now()
    local moving = running(env) and #env:voices() > 0
    if (dirty or moving) and now - lastPaint >= 40 then
        dirty = moving
        lastPaint = now
        for _, w in ipairs(widgets) do
            w:repaint()
        end
    end
end

function preset.onReady()
    if ID.mini then
        startMiniLayout(ID)
    end
    if startWidgets({ ID.widget }, paintVoices) and hasPerNote() then
        update()
    end
end
