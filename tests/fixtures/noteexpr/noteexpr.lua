-- noteexpr.lua: the preset of tests/note_expr_test.c (N3, API 28: a note's
-- expression as a UMP record in zynthian's note rings, docs/note-ids-plan.md
-- "As built (N3)"). What comes in is printed ("NEX ..."), each with its id;
-- the firmware's thru stays on (Port 1 in to MIDI 1: the router's notes and
-- their expressions reach the chain with the router's ids).
--   channel 2's notes in: a child an octave up on channel 2 made from each,
--      following its expressions (midi.parent(id, {follow = true}))
--   channel 6's notes in: a free-running pattern on channel 6 (32 steps a
--      second, gate 0.5) of one step an octave up made from the note (its
--      parent, followed), started at the note on and stopped at its off, as
--      MPE Arp does (the release: children after their parent's end)
--   CC 1 on channel 16, a command:
--      1  a note (channel 3, key 64) and at once its pitch 3.5, pressure
--         0.25, timbre 0.75, pitch 3.5 again (a copy), pitch 60 (beyond the
--         ring's 48), a poly pressure 32; "NEX sent id"
--      2  its note off
--      3  a free-running pattern on channel 4: key 67, a glide 0 -> 12 and
--         pressure 0.5 over each note, 4 steps a second
--      4  the pattern stopped
--      5  a per-note pitch envelope on the notes out (12 semitones) and a
--         note (channel 5, key 69); "NEX penv id"
--      6  its note off (the envelope's release follows); 7 the modulation
--         stopped

local sent = 0
local pattern = nil
local env = nil
local rel = nil

function midi.onNoteOn(midiInput, channel, key, velocity, id)
    print(string.format("NEX on %d %d %d %d", channel, key, velocity, id or -1))
    if channel == 2 then
        midi.parent(id, { follow = true })
        midi.sendNoteOn(PORT_1, 2, key + 12, velocity)
        midi.parent()
    elseif channel == 6 then
        -- (made at the first: command 7 stops every modulation)
        rel = rel or modulation.pattern{ steps = 1, rate = 32, channel = 6, playing = false,
                                         target = { port = PORT_1 } }
        rel:fill({ { note = key + 12, velocity = velocity, gate = 0.5, parent = id,
                     follow = true } })
        if not rel:isPlaying() then
            rel:start()
        end
    end
end

function midi.onNoteOff(midiInput, channel, key, velocity, id)
    print(string.format("NEX off %d %d %d", channel, key, id or -1))
    if channel == 2 then
        midi.sendNoteOff(PORT_1, 2, key + 12, 0)
    elseif channel == 6 and rel then
        schedule.after(0, function()
            rel:stop()
        end)
    end
end

function midi.onAfterTouchPoly(midiInput, channel, key, pressure, id)
    print(string.format("NEX poly %d %d %d %d", channel, key, pressure, id or -1))
end

function midi.onNoteExpression(id, kind, value)
    print(string.format("NEX expr %d %s %.6f", id, kind, value))
end

local function command(value)
    if value == 1 then
        sent = midi.sendNoteOn(PORT_1, 3, 64, 100)
        midi.sendExpression(sent, "pitch", 3.5)
        midi.sendExpression(sent, "pressure", 0.25)
        midi.sendExpression(sent, "timbre", 0.75)
        midi.sendExpression(sent, "pitch", 3.5)
        midi.sendExpression(sent, "pitch", 60)
        midi.sendAfterTouchPoly(PORT_1, 3, 64, 32)
        print("NEX sent " .. sent)
    elseif value == 2 then
        midi.sendNoteOff(PORT_1, 3, 64, 0)
    elseif value == 3 then
        pattern = modulation.pattern{ steps = { { note = 67, velocity = 90, gate = 0.5,
                                                  pitch = { 0, 12 }, pressure = 0.5 } },
                                      rate = 4, channel = 4, target = { port = PORT_1 } }
    elseif value == 4 then
        if pattern then
            pattern:stop()
        end
    elseif value == 5 then
        env = modulation.envelope{ perNote = true, notes = "out", attack = 0.1, decay = 0.1,
                                   sustain = 0.5, release = 0.2, velocity = 0,
                                   depth = 0.5, offset = 0.5,
                                   target = { expression = "pitch", range = 12, rate = 1000 } }
        local id = midi.sendNoteOn(PORT_1, 5, 69, 100)
        print("NEX penv " .. id)
    elseif value == 6 then
        midi.sendNoteOff(PORT_1, 5, 69, 0)
    elseif value == 7 then
        modulation.stopAll()
        env = nil
        rel = nil
    end
end

function midi.onControlChange(midiInput, channel, controllerNumber, value)
    if channel == 16 and controllerNumber == 1 then
        command(value)
        print("NEX done " .. value)
    end
end

function preset.onReady()
    print("NEX ready")
end
