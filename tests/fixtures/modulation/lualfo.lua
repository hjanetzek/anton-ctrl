-- The Lua LFO of the modulation bench (tests/modulation_bench.py): the
-- best a script can do without the engine. A 1 Hz sine, unipolar (0..1),
-- from the timer at its fastest (10 ms), its phase taken from the clock
-- (not added up per tick, so a late tick does not bend it); every sample
-- to the data pipe "lfo" and, when the 14-bit value changed, out as CC 1
-- (14 bit) on Port 1, channel 1 - what Send LFO does at 20 ms.
local TWO_PI = 6.283185307179586 -- (math.pi is 3.1415 here, as on the unit)
local floor, sin = math.floor, math.sin
local lfo = pipe.acquire("lfo")
local last = -1
local start = schedule.now()

timer.setPeriod(10)

function timer.onTick()
    local t = (schedule.now() - start) / 1000
    local v = (sin(t * TWO_PI) + 1) / 2
    pipe.send(lfo, v)
    local value = floor(v * 16383 + 0.5)
    if value ~= last then
        last = value
        midi.sendControlChange14Bit(PORT_1, 1, 1, value)
    end
end

timer.enable()
