-- follow.lua: the preset of tests/mpe_test.py's parent-following checks
-- (API 27, docs/modulation.md "Parents followed"; tests/follow.sim, the
-- Lua API): each note that comes in plays a child note (an octave up)
-- made from it, as CMD (control 1) chose; the thru off (the children only).
--
--   1  Lua: midi.parent(id, {follow = true}) (pitch, pressure, timbre)
--   2  Lua: follow = {"pitch"}, amount = 0.5
--   3  Lua: midi.parent(id) (no follow: Lua's default)
--   4  Lua: midi.parent(id, {replay = true}) (an echo's: not followed)
--   5  a pattern: one step (C5), free running at 20 steps a second while
--      the note is held, parent = id, follow = true
--   6  the same pattern without follow (a pattern's default)
--   7  Lua with follow = true, and a per-note envelope on the notes out:
--      pitch (+12 at its peak; the parent's pitch adds)
--   8  Lua with follow = true, and a per-note envelope on the notes out:
--      pressure (the child's own pressure wins over the parent's)
--  10  the children's ids: "FL children id<parent ..."
--  99  everything stopped

local mode = 1
local children = {}  -- parent id -> child id
local p = nil
local env = nil

local function stop()
    modulation.stopAll()
    p, env = nil, nil
end

local ENV = { attack = 0.05, decay = 0.05, sustain = 1, release = 0.05, velocity = 0 }

local function envelope(kind, range)
    local o = { perNote = true, notes = "out",
                target = { expression = kind, range = range, rate = 1000 } }
    for k, v in pairs(ENV) do
        o[k] = v
    end
    if kind == "pitch" then
        o.depth, o.offset = 0.5, 0.5
    end
    return modulation.envelope(o)
end

local function options()
    if mode == 1 or mode == 7 or mode == 8 then
        return { follow = true }
    elseif mode == 2 then
        return { follow = { "pitch" }, amount = 0.5 }
    elseif mode == 4 then
        return { replay = true }
    end
    return nil
end

function midi.onNoteOn(midiInput, channel, key, velocity, id)
    if not id then
        return
    end
    if mode == 5 or mode == 6 then
        if p then
            p:set{ parent = id, follow = (mode == 5), playing = true }
        end
        return
    end
    midi.parent(id, options())
    children[id] = midi.sendNoteOn(PORT_1, 1, key + 12, velocity)
    midi.parent()
end

function midi.onNoteOff(midiInput, channel, key, velocity, id)
    if mode == 5 or mode == 6 then
        if p then
            p:stop()
        end
        return
    end
    if id and children[id] then
        midi.sendNoteOff(PORT_1, 1, key + 12, 0)
        children[id] = nil
    end
end

function command(valueObject, value)
    value = math.floor(value)
    if value == 0 or not modulation then
        return
    end
    if value >= 1 and value <= 8 then
        stop()
        mode = value
        if mode == 5 or mode == 6 then
            p = modulation.pattern{ steps = { 72 }, rate = 20, gate = 0.8, channel = 1,
                                    target = { port = PORT_1 }, playing = false }
        elseif mode == 7 then
            env = envelope("pitch", 12)
        elseif mode == 8 then
            env = envelope("pressure")
        end
        print("FL mode " .. mode)
    elseif value == 10 then
        local out = {}
        for parent, child in pairs(children) do
            out[#out + 1] = string.format("%x<%x", child, parent)
        end
        print("FL children " .. table.concat(out, " "))
    elseif value == 99 then
        stop()
    end
end

function preset.onReady()
    midi.thru(false)
    print("FL ready " .. tostring(midi.parent ~= nil))
end
