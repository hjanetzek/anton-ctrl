-- Output targets in and outside anton.lv2 (tests/output_targets_test.py;
-- firmware-mk1/LUA-API.md {output = N}): with the slot's host-I/O port the
-- outputs are the lanes out1 .. out3 (their names the labels); without one
-- they are inert, and a modulation with no pipe of its own gets one lane
-- named after its output.
function preset.onReady()
    if not modulation then
        return
    end
    -- a pipe of its own and an output
    modulation.lfo{ rate = 1, target = { { pipe = "withpipe" }, { output = 1, name = "Twin" } } }
    -- only an output, named
    modulation.lfo{ rate = 2, bipolar = false, target = { output = 2, name = "Solo" } }
    -- only an output, its default name; and a callback (no lane)
    modulation.envelope{ target = { { output = 3 }, { fn = function() end, rate = 1 } } }
end
