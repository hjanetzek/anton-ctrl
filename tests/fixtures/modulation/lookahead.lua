-- The lane lookahead's test fixture (tests/lane_lookahead_test.py;
-- include/anton.h "Lane lookahead", docs/lane-lookahead-plan.md).
--
--   6 CMD  virtual  command(): the test's scenarios, each prints what it
--                   did ("MOD ...")
--
-- The free generators share one start (S): "ref" is a saw at 0.1 Hz, so a
-- sample's value says its phase exactly (the test finds S on the lanes'
-- clock from it and checks the others' values against their formulas).
local S = 0
m = {}
local live = nil
local liveSent = 0

local function make(name, maker, options)
    if m[name] then
        m[name]:stop()
    end
    options.target = { pipe = name }
    m[name] = maker(options)
end

function command(valueObject, value)
    value = math.floor(value)
    if value == 0 or not modulation then
        return
    end
    if value == 1 then
        -- the free kinds, from one start
        S = schedule.now()
        make("ref", modulation.lfo, { shape = "saw", rate = 0.1, start = S })
        make("sine", modulation.lfo, { shape = "sine", rate = 2, bipolar = false, start = S })
        make("rnd", modulation.lfo, { shape = "random", rate = 7, seed = 5, glide = 0.3, start = S })
        make("smooth", modulation.lfo, { shape = "smooth", rate = 3, seed = 9, start = S })
        make("table", modulation.lfo, { table = { 0, 1, 0.25, 0.5 }, rate = 1.5, start = S })
        make("steps", modulation.steps, { values = { 0, 0.5, 1, 0.25 }, rate = 8, glide = 0.25,
                                          start = S })
        print("MOD made free")
    elseif value == 2 then
        make("env", modulation.envelope, { attack = 0.05, decay = 0.1, sustain = 0.5,
                                           release = 0.2 })
        print("MOD made env")
    elseif value == 3 then
        m.env:trigger()
        print("MOD env trigger")
    elseif value == 4 then
        m.env:release()
        print("MOD env release")
    elseif value == 5 then
        m.sine:set{ rate = 5 }
        print("MOD sine rate 5")
    elseif value == 6 then
        m.sine:stop()
        m.sine = nil
        print("MOD sine stopped")
    elseif value == 7 then
        -- a synced ramp: its value the position's fraction of a beat
        make("sync", modulation.lfo, { shape = "saw", sync = "1/4", bipolar = false })
        print("MOD made sync")
    elseif value == 8 then
        make("noteenv", modulation.envelope, { attack = 0.02, decay = 0.05, sustain = 0.7,
                                               release = 0.1, note = true })
        print("MOD made noteenv")
    elseif value == 9 then
        -- a script's own samples: pipe.send every 10 ms (LIVE)
        live = live or pipe.acquire("live")
        timer.setPeriod(10)
        timer.onTick = function()
            liveSent = liveSent + 1
            pipe.send(live, (liveSent % 100) / 100)
        end
        timer.enable()
        print("MOD live on")
    elseif value == 10 then
        timer.disable()
        print("MOD live off sent=" .. liveSent)
    elseif value == 11 then
        print("MOD stopped " .. modulation.stopAll())
        m = {}
    elseif value == 12 then
        local s = modulation.stats()
        print(string.format("MOD stats samples=%d ahead=%d revisions=%d missed=%d",
                            s.samples, s.ahead or -1, s.revisions or -1, s.missed))
    elseif value == 13 then
        -- many lanes: eight sines (the bench's load on the ring)
        for i = 1, 8 do
            make("many" .. i, modulation.lfo, { shape = "sine", rate = i, bipolar = false })
        end
        print("MOD made many")
    elseif value >= 14 and value <= 17 then
        -- a stall of the firmware thread: one C call that runs long (a
        -- string search, no Lua instruction, no allocation: no preempt
        -- point lets the engine's interrupt in), its length by the value
        local n = ({ 2500, 4000, 6000, 9000 })[value - 13]
        local s = string.rep("a", n)
        local t = schedule.now()
        s:find(".-b")
        print(string.format("MOD stall n=%d ms=%.1f", n, schedule.now() - t))
    elseif value == 18 then
        -- four knobs turned: :set{} on four sines every 10 ms (100 a second each)
        for i = 1, 4 do
            make("k" .. i, modulation.lfo, { shape = "sine", rate = 2, bipolar = false })
        end
        local turns = 0
        timer.setPeriod(10)
        timer.onTick = function()
            turns = turns + 1
            for i = 1, 4 do
                m["k" .. i]:set{ rate = 2 + (turns % 2) * 0.5 }
            end
        end
        timer.enable()
        print("MOD knobs on")
    elseif value == 19 then
        timer.disable()
        print("MOD knobs off")
    elseif value == 20 then
        make("mix", modulation.lfo, { shape = "sine", rate = 1 })
        print("MOD made mix")
    elseif value == 21 then
        -- a script's sample on the modulation's pipe (mixed senders)
        local p = pipe.acquire("mix")
        pipe.send(p, 0.5)
        pipe.send(p, 0.25)
        print("MOD mix sent")
    end
end
