-- anton.lv2's modulation outputs' test fixture (tests/lv2cv_test.py, through
-- build/lv2_harness --cv; docs/lv2-plugin-plan.md §12).
--
--   output 1  "Sine"   a sine at 2 Hz (bipolar), start S
--   output 2           not used
--   output 3  "Sine+"  the same sine on a unipolar output: (sin + 1) / 2
--   output 4  "Clock"  a saw at 0.1 Hz (unipolar), start S: its value is the
--                      time since S in tens of seconds (the test's clock)
--
-- The harness's MIDI (Port 1, channel 1) drives it:
--   CC 20  the sine (outputs 1 and 3) at 5 Hz (:set{ rate = 5 })
--   CC 21  the sine stopped (:stop())
--   CC 22  the sine made again at 2 Hz from S (on its formula again)
local S = 0
local sine = nil

local function makeSine()
    if sine then
        sine:stop()
    end
    sine = modulation.lfo{ shape = "sine", rate = 2, start = S,
                           target = { { output = 1, name = "Sine" }, { output = 3, name = "Sine+" } } }
end

function preset.onReady()
    if not modulation then
        return
    end
    S = schedule.now()
    modulation.lfo{ shape = "saw", rate = 0.1, bipolar = false, start = S,
                    target = { output = 4, name = "Clock" } }
    makeSine()
end

function midi.onControlChange(midiInput, channel, controllerNumber, value)
    if controllerNumber == 20 then
        sine:set{ rate = 5 }
    elseif controllerNumber == 21 then
        sine:stop()
    elseif controllerNumber == 22 then
        makeSine()
    end
end
