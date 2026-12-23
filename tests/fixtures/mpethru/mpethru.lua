-- mpethru.lua: the preset of tests/mpe_test.py and tests/mpe_rt_test.c
-- (docs/mpe-plan.md B2-B4): what comes in, each note with its id and each
-- expression with its note's id (printed "MPE ..."), and thru: each note
-- on PORT_1 on its own channel (so two notes of one key on two member
-- channels stay two keys on the way out), made from the note it plays, its
-- expressions after it.

local out = {}   -- the received note's id: the id of its thru note

function midi.onNoteOn(midiInput, channel, key, velocity, id)
    print(string.format("MPE on %d %d %d %d %d", midiInput.port, channel, key, velocity, id or 0))
    if id then
        midi.parent(id)
        out[id] = midi.sendNoteOn(PORT_1, channel, key, velocity)
        midi.parent()
    end
end

function midi.onNoteOff(midiInput, channel, key, velocity, id)
    print(string.format("MPE off %d %d %d %d", midiInput.port, channel, key, id or 0))
    if id and out[id] then
        midi.sendNoteOff(PORT_1, channel, key, 0)
        out[id] = nil
    end
end

function midi.onNoteExpression(id, kind, value)
    print(string.format("MPE expr %d %s %.4f", id, kind, value))
    if out[id] then
        midi.sendExpression(out[id], kind, value)
    end
end

function midi.onPitchBend(midiInput, channel, value)
    print(string.format("MPE bend %d %d", channel, value))
end

function preset.onReady()
    print("MPE ready")
end
