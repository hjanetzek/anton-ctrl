-- the generic provider's fixture (tests/surface-view.sim, surface-input.sim):
-- a formatter, a virtual value's function, a Custom control with three
-- knobs that keeps its own values, and calls that change the page view
function fmtCut(valueObject, value)
    return string.format("Cut %d", value)
end

function onVirt(valueObject, value)
    print(string.format("VIRT %d", value))
end

function preset.onReady()
    local grid = controls.get(4)
    grid:setPotCallback(function(c, e)
        if e.type == 2 then
            local v = c:getValue(e.valueId)
            v:setValue(v:getValue() + e.delta)
            print(string.format("GRID %s %d", e.valueId, v:getValue()))
        end
    end)
end

-- the page view changes a provider hears about (7E 62)
function hideSpare()
    controls.get(6):setVisible(false)
end

function moveSpare()
    controls.get(6):setSlot(8)
end

function handleOf(id)
    print("ACTIVE " .. tostring(controls.get(id):getActiveValueId()))
end

function setHandle(id, valueId)
    print("SET " .. tostring(controls.get(id):setActiveValueId(valueId)))
end
