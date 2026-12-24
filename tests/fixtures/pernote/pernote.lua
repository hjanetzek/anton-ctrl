-- pernote.lua: the preset of tests/mpe_test.py's per-note checks (API 26,
-- docs/modulation.md "Per-note modulation"): CMD (control 1) makes a
-- per-note modulation of a scenario's, plays notes for "out", prints the
-- voices and the figures ("PN ..." lines).
--
--   1  an envelope on the notes in: timbre, A 0.1 D 0.2 S 0.5 R 0.3 s, the
--      velocity all of the peak, at most 1000 values a second
--   2  the same, pressure
--   3  the same, pitch over 12 semitones (the peak +12)
--   4  an LFO on the notes in: timbre, a unipolar sine at 4 Hz from each
--      note's start
--   5  an envelope on the notes the preset sends (timbre), and it plays two
--      notes of key 60, the second 150 ms after the first, their offs 400
--      and 600 ms after the first (ids: overlapping notes of one key)
--   6  as 5, the notes stamped 80 ms ahead (midi.at): made before they go
--  10  the voices: "PN voices key/velocity/released ..."
--  11  the figures: "PN stats started released stolen freed values unmatched"
--  20  midi.thru(false), 21 midi.thru(true)
--  99  everything stopped

local m = nil
local played = {}

local function stop()
    modulation.stopAll()
    m = nil
end

local ENV = { attack = 0.1, decay = 0.2, sustain = 0.5, release = 0.3, velocity = 1 }

local function envelope(target, notes)
    local o = { perNote = true, notes = notes or "in", target = target }
    for k, v in pairs(ENV) do
        o[k] = v
    end
    return modulation.envelope(o)
end

local function play(ahead)
    local t0 = schedule.now()
    local function at(ms, fn)
        if ahead then
            midi.at(t0 + ahead + ms)
            fn()
            midi.at()
        else
            schedule.after(ms, fn)
        end
    end
    at(0, function() played[1] = midi.sendNoteOn(PORT_1, 1, 60, 127) end)
    at(150, function() played[2] = midi.sendNoteOn(PORT_1, 1, 60, 64) end)
    at(400, function() midi.sendNoteOff(PORT_1, 1, 60, 0) end)
    at(600, function() midi.sendNoteOff(PORT_1, 1, 60, 0) end)
end

function command(valueObject, value)
    value = math.floor(value)
    if value == 0 or not modulation then
        return
    end
    if value == 1 then
        stop()
        m = envelope({ expression = "timbre", rate = 1000 })
    elseif value == 2 then
        stop()
        m = envelope({ expression = "pressure", rate = 1000 })
    elseif value == 3 then
        stop()
        ENV.depth, ENV.offset = 0.5, 0.5
        m = envelope({ expression = "pitch", range = 12, rate = 1000 })
        ENV.depth, ENV.offset = nil, nil
    elseif value == 4 then
        stop()
        m = modulation.lfo{ perNote = true, shape = "sine", rate = 4, bipolar = false,
                            target = { expression = "timbre", rate = 1000 } }
    elseif value == 5 or value == 6 then
        stop()
        m = envelope({ expression = "timbre", rate = 1000 }, "out")
        play(value == 6 and 80 or nil)
    elseif value == 10 then
        local out = {}
        for _, v in ipairs(m and m:voices() or {}) do
            out[#out + 1] = string.format("%d/%d/%s", v.key, v.velocity, v.released and "r" or "h")
        end
        print("PN voices " .. table.concat(out, " "))
    elseif value == 11 then
        local s = modulation.stats()
        print(string.format("PN stats %d %d %d %d %d %d", s.voicesStarted, s.voicesReleased,
                            s.voicesStolen, s.voicesFreed, s.voiceValues, s.voiceUnmatched))
    elseif value == 20 then
        midi.thru(false)
    elseif value == 21 then
        midi.thru(true)
    elseif value == 99 then
        stop()
    end
end

function preset.onReady()
    print("PN ready " .. tostring(modulation ~= nil and modulation.stats().voicesStarted ~= nil))
end
