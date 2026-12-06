-- tests/anton_test.py (test_groups): a script that changes its groups,
-- one change per value of STEP (control 1, a virtual value), so the test
-- drives it with anton_set_value; the page view's "groups" follow and the
-- slot gets ANTON_VIEW_CONTROLS_CHANGED
function onStep(valueObject, value)
    if value == 1 then
        local g = groups.get(1)
        g:setLabel("OSC 1")
        g:setColor(0xFF0000)
    elseif value == 2 then
        groups.get(1):setVisible(false)
    elseif value == 3 then
        groups.get(2):setBounds({ 521, 186, 325, 171 })
    elseif value == 4 then
        groups.get(2):setSlot(1, 1, 0)
    elseif value == 5 then
        groups.get(3):setLabel("STILL FAR")
    elseif value == 6 then
        groups.get(2):setVariant(0)
    elseif value == 7 then
        groups.get(1):setVisible(true)
    end
    print(string.format("STEP %d", value))
end
