-- tests/performance.sim: the value function of CUTOFF counts its calls
calls = 0

function onCutoff(valueObject, value)
    calls = calls + 1
end
