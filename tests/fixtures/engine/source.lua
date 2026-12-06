-- the engine source fixture (tests/engine.sh, tests/jack.sh): what an
-- Electra One source preset does for zynthian, without the community presets.
--
-- - a sine on the data pipe config.pipeName ("lfo" until setPipeName() says
--   otherwise), 100 samples a second; its frequency is RATE / 64 Hz, its
--   amplitude DEPTH / 127
-- - config persisted (persistJson) and recalled (recallJson) at onReady
-- - the transport: a note on Port 1 at every quarter note of the clock that
--   arrives (NOTE + 12 on the first beat of a bar of 4, NOTE otherwise),
--   note 100 at Start, 101 at Stop, 102 at Continue; the song position kept
local TWO_PI = 2 * math.pi
local config = { pipeName = "lfo" }
local lfo = nil
local phase = 0
pulses = 0
position = -1

local function value(parameter)
    return parameterMap.get(1, PT_CC7, parameter) or 0
end

local function openPipe()
    if lfo then
        pipe.release(lfo)
    end
    lfo = pipe.acquire(config.pipeName)
end

function setPipeName(name)
    config.pipeName = name
    persistJson(json.encode(config))
    openPipe()
end

timer.setPeriod(10)

function timer.onTick()
    if lfo then
        phase = (phase + 0.01 * value(1) / 64) % 1
        pipe.send(lfo, math.sin(phase * TWO_PI) * value(2) / 127)
    end
end

local function note(number)
    midi.sendNoteOn(PORT_1, 1, number, 100)
    midi.sendNoteOff(PORT_1, 1, number, 0)
end

function transport.onClock(midiInput)
    if pulses % 24 == 0 then
        note((pulses % 96 == 0) and (value(3) + 12) or value(3))
    end
    pulses = pulses + 1
end

function transport.onStart(midiInput)
    pulses = 0
    note(100)
end

function transport.onStop(midiInput)
    note(101)
end

function transport.onContinue(midiInput)
    pulses = (position >= 0) and position * 6 or pulses
    note(102)
end

function transport.onSongPosition(midiInput, sixteenths)
    position = sixteenths
end

function preset.onReady()
    local text = recallJson()
    if text then
        local ok, saved = pcall(json.decode, text)
        if ok and type(saved) == "table" and type(saved.pipeName) == "string" then
            config.pipeName = saved.pipeName
        end
    end
    openPipe()
    timer.enable()
end
