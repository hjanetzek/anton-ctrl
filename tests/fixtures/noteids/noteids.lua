-- noteids.lua: the preset of tests/note_ring_in_test.c (docs/note-ids-plan.md
-- N2): what comes in, each with its id (printed "NID ..."), and notes made
-- from what comes in, by channel:
--   1  thru: each note on an octave up on channel 1, made from the note it
--      plays (midi.parent(id): during the parent's life), its off after it
--   2  the arp generator over the notes held on channel 2 (modulation.arp:
--      each step's parent the held note it plays), a pattern on channel 2
--      filled again at each change
--   3  a one-step pattern (C4) on channel 3, transposed by the note held and
--      made from it (parent = id); it plays on after the note ends, its
--      notes from then on without a parent

local arp, tr
-- the ids that came in, in order (the sim's checks: tests/noteids.sim)
ids = {}

local function refill()
    local steps = modulation.arp{ channel = 2, gate = 0.5 }
    local parents = {}
    for i, s in ipairs(steps) do
        parents[i] = string.format("%d<%d", s.note, s.parent or 0)
    end
    if #steps == 0 then
        arp:fill({})
    else
        arp:fill(steps)
    end
    print("NID arp " .. #steps .. " " .. table.concat(parents, ","))
end

function midi.onNoteOn(midiInput, channel, key, velocity, id)
    print(string.format("NID on %d %d %d %d", channel, key, velocity, id or -1))
    ids[#ids + 1] = id
    if channel == 1 then
        midi.parent(id)
        midi.sendNoteOn(PORT_1, 1, key + 12, velocity)
        midi.parent()
    elseif channel == 2 then
        -- (the held notes take this one after the callback)
        schedule.after(1, refill)
    elseif channel == 3 then
        tr:set{ transpose = key - 60, parent = id, mute = false }
    end
end

function midi.onNoteOff(midiInput, channel, key, velocity, id)
    print(string.format("NID off %d %d %d", channel, key, id or -1))
    if channel == 1 then
        midi.sendNoteOff(PORT_1, 1, key + 12, 0)
    elseif channel == 2 then
        schedule.after(1, refill)
    elseif channel == 3 then
        schedule.after(1, function()
            local g = tr:get()
            print("NID tr parent " .. (g.parent or 0))
        end)
    end
end

function midi.onAfterTouchPoly(midiInput, channel, key, pressure, id)
    print(string.format("NID poly %d %d %d %d", channel, key, pressure, id or -1))
end

function midi.onNoteExpression(id, kind, value)
    print(string.format("NID expr %d %s %.3f", id, kind, value))
end

function preset.onReady()
    arp = modulation.pattern{ steps = 4, division = "1/16", channel = 2,
                              target = { port = PORT_1 } }
    tr = modulation.pattern{ steps = { 60 }, division = "1/16", channel = 3, mute = true,
                             target = { port = PORT_1 } }
    nidPatterns = { arp = arp, tr = tr }
    print("NID ready")
end
