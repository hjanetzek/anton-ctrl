-- the fixture of the per-source input checks (tests/zynelectra_test.py
-- test_inputs; docs/zynthian-inprocess-plan.md "Leftovers"):
--   1 FADER   a 0-127 fader on knob 1 (ze_turn_pot's knob steps)
--   2 LIST    a list of five on knob 2
--   3 SYSEX   the SysEx messages this context heard (midi.onSysex)
--   4 LENGTH  the last one's length, modulo 128
--   5 SUM     the sum of its bytes between F0 and F7, modulo 128
--   6 CHORD   1 while C E G (60 64 67) are held on this context's input
--             (schedule.whenNotes), 0 after
--   7 FINE    a 14-bit fader on knob 3

local heard = 0

function midi.onSysex(midiInput, block)
    heard = heard + 1
    local length = block:getLength()
    local sum = 0
    for i = 2, length - 1 do
        sum = sum + block:peek(i)
    end
    parameterMap.set(1, PT_VIRTUAL, 4, length % 128)
    parameterMap.set(1, PT_VIRTUAL, 5, sum % 128)
    parameterMap.set(1, PT_VIRTUAL, 3, heard)
end

function preset.onReady()
    schedule.whenNotes({ 60, 64, 67 }, function(device, held, match)
        parameterMap.set(1, PT_VIRTUAL, 6, 1)
    end, { onRelease = function(device, held)
        parameterMap.set(1, PT_VIRTUAL, 6, 0)
    end })
end
