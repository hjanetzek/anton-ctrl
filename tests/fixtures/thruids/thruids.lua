-- thruids.lua: the preset of tests/thru_ids_test.c (the router's thru and
-- note ids, API 25): it plays no notes of its own, so what reaches the
-- chain from Port 1 in is the router's thru. CC 119 on channel 16 turns the
-- thru off (value 0) or on (127) by midi.thru, printed "THRU was now".

function midi.onControlChange(midiInput, channel, controllerNumber, value)
    if channel == 16 and controllerNumber == 119 then
        local was = midi.thru(value >= 64)
        print(string.format("THRU %s %s", tostring(was), tostring(midi.thru())))
    end
end

function preset.onReady()
    print("THRU ready " .. tostring(midi.thru()))
end
