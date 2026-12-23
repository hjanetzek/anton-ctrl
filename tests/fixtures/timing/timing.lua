-- The native timing's test fixture (tests/timing_rt_test.c, tests/timing_test.py;
-- docs/native-timing-plan.md T1, T2).
--
--   1 CUTOFF  CC 74    a modulation's target
--   2 FINE    CC 1/33  (14 bit) a modulation's target, a whole pair a message
--   6 CMD     virtual  command(): the scenarios, each prints what it did ("TIM ...")
--
-- midi.at's grid: from a start S (schedule.now() + 50, ms), a note on every
-- STEP ms (a fraction: 12.5) on channel 1, its off 5 ms later, each sent
-- with midi.at ahead of its time (planned 250 ms ahead from a 10 ms timer, so
-- that another preset's load, which holds the main loop and Lua, leaves none
-- unplanned):
-- the notes' onsets are S + k * STEP, so their spacing says the jitter.
local STEP = 12.5
local PLAN = 250
local S = nil
local k = 0
local m = {}

local function plan()
    local now = schedule.now()
    while S and S + k * STEP < now + PLAN do
        local t = S + k * STEP
        if t > now then
            midi.at(t)
            midi.sendNoteOn(PORT_1, 1, 60 + (k % 12), 100)
            midi.at(t + 5)
            midi.sendNoteOff(PORT_1, 1, 60 + (k % 12), 0)
            midi.at()
        end
        k = k + 1
    end
end

function command(valueObject, value)
    value = math.floor(value)
    if value == 0 then
        return
    end
    if value == 1 then
        S = schedule.now() + 50
        k = 0
        timer.setPeriod(10)
        timer.onTick = plan
        timer.enable()
        print("TIM at on S=" .. S)
    elseif value == 2 then
        timer.disable()
        S = nil
        print("TIM at off k=" .. k .. " pending=" .. midi.getPending())
    elseif value == 3 then
        -- a square at 10 Hz on CC 74 (0 / 127: an edge every 50 ms) and a
        -- saw at 2 Hz on the 14-bit CC 1, from one start
        if m.sq then m.sq:stop() end
        if m.fine then m.fine:stop() end
        local start = schedule.now()
        m.sq = modulation.lfo{ shape = "square", rate = 10, bipolar = false, start = start,
                               target = { control = 1, mode = "set" } }
        m.fine = modulation.lfo{ shape = "saw", rate = 2, bipolar = false, start = start,
                                 target = { control = 2, mode = "set", rate = 100 } }
        print("TIM mod on")
    elseif value == 4 then
        -- a revision of the square, the same curve (a new rate would anchor
        -- its phase anew, an edge a grid tick off in the last bit)
        m.sq:set{ depth = 1 }
        print("TIM mod set")
    elseif value == 5 then
        print("TIM mod off " .. modulation.stopAll())
        m = {}
    elseif value == 6 then
        -- a note sounding, handed ahead: its off when the preset ends
        local t = schedule.now() + 3
        midi.at(t)
        midi.sendNoteOn(PORT_1, 2, 50, 100)
        midi.at()
        print("TIM held note")
    end
end

function preset.onReady()
    print("timing fixture ready")
end
