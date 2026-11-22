-- the data pipe sender fixture (tests/pipes.sim, tests/pipes.sh): a ramp
-- 0.00, 0.01 ... 0.99 on the pipe "ramp", one step every 20 ms, from the
-- moment the preset is ready. Pinned (--pin), it is what another preset
-- on screen subscribes to.
local ramp = nil
local step = 0

timer.setPeriod(20)

function timer.onTick()
    if ramp then
        pipe.send(ramp, (step % 100) / 100)
        step = step + 1
    end
end

function preset.onReady()
    ramp = pipe.acquire("ramp")
    timer.enable()
end
