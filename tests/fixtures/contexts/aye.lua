-- the foreground preset of tests/contexts.sim: what it hears from the
-- pinned one (BEE, slot 2) on its pipes, and its own pipe "aye"
bee = { ticks = 0, clocks = 0, ccs = 0, heard = 0 }
ccs = 0
-- the mk2 runs transport callbacks without transport.enable()
extclocks = 0

function transport.onClock(midiInput)
    extclocks = extclocks + 1
end

function midi.onControlChange(midiInput, channel, number, value)
    ccs = ccs + 1
end

function preset.onReady()
    for _, name in ipairs({ "ticks", "clocks", "ccs", "heard" }) do
        pipe.subscribe(1, 2, name, function(v) bee[name] = v end)
    end
    aye = pipe.acquire("aye")
    print("AYE ready")
end

function preset.onEnter()
    print("AYE enter")
end

function preset.onLeave()
    print("AYE leave")
end

function preset.onExit()
    print("AYE exit")
end

function report(tag)
    print(tag .. " " .. string.format("AYE sees ticks=%d clocks=%d ccs=%d heard=%d own=%d value=%d ext=%d",
        bee.ticks, bee.clocks, bee.ccs, bee.heard, ccs, controls.get(1):getValue():getValue(), extclocks))
end
