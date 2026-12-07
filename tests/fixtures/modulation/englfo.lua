-- The engine LFO of the modulation bench (tests/modulation_bench.py): the
-- Lua LFO's twin (lualfo.lua), made with the modulation engine. A 1 Hz
-- sine, unipolar (0..1), computed natively at 1 kHz; its samples to the
-- data pipe "lfo" and to CUTOFF (control 1, CC 1, 14 bit, on Port 1,
-- channel 1): CUTOFF's own MIDI out, sent when the value changed, at most
-- 200 times a second (the engine's default on the host). Lua only sets it
-- up.
if modulation then
    lfo = modulation.lfo{
        shape = "sine",
        rate = 1,
        bipolar = false,
        target = { { pipe = "lfo" }, { control = 1 } },
    }
else
    print("no modulation engine")
end
