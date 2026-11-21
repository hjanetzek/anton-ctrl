-- the control events fixture (tests/events.sim): every event action logs
-- its arguments
function onEvent(control, source, event, potId, valueId, value)
    print(string.format("event control=%d source=%d event=%d pot=%d valueId=%s value=%d",
        control:getId(), source, event, potId, valueId, value))
end

-- a message action's value function
function eventValue(control, source, event, potId, valueId, value)
    return 77
end
