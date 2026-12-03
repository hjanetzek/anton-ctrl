-- the fuzz fixture of tests/fuzz/fuzz_midi.cpp: every MIDI callback of the
-- Lua API, each touching what it was given, and a device whose patch
-- response (SysEx 43 00 7F ...) the firmware parses into values
local heard = 0
local function note(kind, ...)
    heard = (heard + 1) % 128
    parameterMap.set(1, PT_VIRTUAL, 9, heard)
end

function midi.onMessage(midiInput, midiMessage)
    local t = midiMessage.type
    local c = midiMessage.channel
    local d1 = midiMessage.data1
    local d2 = midiMessage.data2
    note("message", t, c, d1, d2, midiInput.interface, midiInput.port)
end
function midi.onControlChange(midiInput, channel, controllerNumber, value)
    note("cc", channel, controllerNumber, value)
end
function midi.onNoteOn(midiInput, channel, noteNumber, velocity) note("on") end
function midi.onNoteOff(midiInput, channel, noteNumber, velocity) note("off") end
function midi.onAfterTouchPoly(midiInput, channel, noteNumber, pressure) note("atp") end
function midi.onProgramChange(midiInput, channel, programNumber) note("pc") end
function midi.onAfterTouchChannel(midiInput, channel, pressure) note("atc") end
function midi.onPitchBend(midiInput, channel, value) note("pb") end
function midi.onSongSelect(midiInput, songNumber) note("ss") end
function midi.onSongPosition(midiInput, position) note("sp") end
function midi.onClock(midiInput) note("clock") end
function midi.onStart(midiInput) note("start") end
function midi.onStop(midiInput) note("stop") end
function midi.onContinue(midiInput) note("cont") end
function midi.onActiveSensing(midiInput) note("as") end
function midi.onSystemReset(midiInput) note("reset") end
function midi.onTuneRequest(midiInput) note("tune") end

function midi.onSysex(midiInput, sysexBlock)
    local length = sysexBlock:getLength()
    local sum = 0
    for i = 1, length do
        sum = sum + (sysexBlock:peek(i - 1) or 0)
    end
    if length > 4 then
        sysexBlock:seek(2)
        sysexBlock:read()
    end
    note("sysex", length, sum)
end

function patch.onResponse(device, responseId, sysexBlock)
    local length = sysexBlock:getLength()
    for i = 1, math.min(length, 64) do
        sysexBlock:peek(i - 1)
    end
    note("response", device:getId(), responseId)
end

function preset.onReady()
    schedule.whenNotes({ 60, 64, 67 }, function(device, held, match)
        note("chord")
    end, { onRelease = function(device, held) note("release") end })
end
