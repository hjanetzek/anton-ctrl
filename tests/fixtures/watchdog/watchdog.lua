-- tests/zynelectra_test.py (test_lua_watchdog): LOOP (control 1, a virtual
-- value) set to 1 runs an endless loop in its value function; the library's
-- Lua watchdog cuts it short (a Lua error), the source and the others go on.
-- 2 runs a short, legitimate busy loop (well under the limit).
function onLoop(valueObject, value)
    if value == 1 then
        local n = 0
        while true do
            n = n + 1
        end
    elseif value == 2 then
        local n = 0
        for i = 1, 100000 do
            n = n + i
        end
        print("BUSY " .. n)
    end
end
