-- the pinned preset of tests/contexts.sim (slot 2): a timer, an internal
-- clock and MIDI in counted, all reported on its pipes; it hears "aye";
-- its lifecycle printed; it renames and moves its own control 1
ticks, clocks, ccs, heard = 0, 0, 0, 0
local pipes = {}

timer.setPeriod(20)

function timer.onTick()
    ticks = ticks + 1
    pipe.send(pipes.ticks, ticks)
    pipe.send(pipes.clocks, clocks)
end

function transport.onClock(midiInput)
    clocks = clocks + 1
end

function midi.onControlChange(midiInput, channel, number, value)
    ccs = ccs + 1
    pipe.send(pipes.ccs, ccs)
end

function preset.onReady()
    for _, name in ipairs({ "ticks", "clocks", "ccs", "heard" }) do
        pipes[name] = pipe.acquire(name)
    end
    pipe.subscribe(1, 1, "aye", function(v)
        heard = heard + 1
        pipe.send(pipes.heard, heard)
    end)
    timer.enable()
    transport.enableClock()
    transport.setTempo(150)
    transport.startClock()
    -- in the background: its own control, not the one on screen
    controls.get(1):setName("BEE RENAMED")
    info.setText("BEE INFO")
    print("BEE ready")
end

function preset.onEnter()
    print("BEE enter")
end

function preset.onLeave()
    print("BEE leave")
end

function preset.onExit()
    print("BEE exit")
end

function report(tag)
    print(tag .. " " .. string.format("BEE has ticks=%d clocks=%d ccs=%d heard=%d", ticks, clocks, ccs, heard))
end
