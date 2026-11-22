-- the data pipe receiver fixture (tests/pipes.sim, tests/pipes.sh): what
-- each subscription heard, by a key the test chooses, and helpers the test
-- calls over "execute Lua" (08 0D).
heard = {}

-- subscribe to BANK SLOT NAME, counting under KEY (default NAME)
function listen(bank, slot, name, key)
    key = key or name
    heard[key] = { count = 0, values = {} }
    return pipe.subscribe(bank, slot, name, function(value, time)
        local h = heard[key]
        h.count = h.count + 1
        h.last = value
        h.time = time
        if #h.values < 200 then
            h.values[#h.values + 1] = value
        end
    end)
end

-- "count last" of KEY, or "none"
function report(key)
    local h = heard[key]
    if not h then
        return "none"
    end
    return string.format("%d %s", h.count, h.last and string.format("%.2f", h.last) or "-")
end
