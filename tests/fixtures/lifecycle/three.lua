-- tests/lifecycle.sim: THREE's lifecycle printed; a timer, MIDI in and
-- the pipe "beat" (sent by every preset's timer, heard from slot 1) counted
ticks, ccs, heard = 0, 0, 0
local beat

timer.setPeriod(20)

function timer.onTick()
    ticks = ticks + 1
    if beat then pipe.send(beat, ticks) end
end

function midi.onControlChange(midiInput, channel, number, value)
    ccs = ccs + 1
end

function preset.onReady()
    beat = pipe.acquire("beat")
    pipe.subscribe(1, 2, "beat", function(v) heard = heard + 1 end)
    timer.enable()
    print("THREE ready")
end

function preset.onEnter() print("THREE enter") end
function preset.onLeave() print("THREE leave") end
function preset.onExit() print("THREE exit") end
