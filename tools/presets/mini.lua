-- The two layouts of a preset: the project carries the mk2's (6 x 6 a page)
-- and the Mini's (4 x 2 a page, four context buttons under it), each with
-- control ids of its own; the parameters are the same in both, so param()
-- reads either. The script picks the ids of the layout loaded by which of
-- its controls exist. A state saved under one layout is that layout's (it
-- carries the converted preset): it does not carry over into the other.

local function controlExists(id)
    return (pcall(controls.get, id))
end

-- layouts: { mk2 = { probe = ID, ... }, mini = { probe = ID, ... } }, each
-- probe a control only that layout has; the table of the layout loaded,
-- with mini = true for the Mini's
local function layoutIds(layouts)
    if controlExists(layouts.mk2.probe) then
        return layouts.mk2
    end
    layouts.mini.mini = true
    return layouts.mini
end

-- a value set by the script (as shown: LOW taken off); its value function
-- runs as for a knob's change
local function setParam(id, value)
    parameterMap.set(DEV, PT_VIRTUAL, id, value - (LOW[id] or 0))
end

-- a push on a control's knob (the Mini's push encoders, its context
-- buttons): fn(control) when pushed, not when let go
local function onPush(id, fn)
    controls.get(id):setSwitchCallback(function(c, event)
        if ready and event.type == 1 then
            fn(c)
        end
    end)
end

-- the context buttons: a pad each (a momentary parameter shared by the
-- pages' buttons of a kind), pressed as a pad (onButton) or pushed. A
-- change of the parameter calls onButton once for each of its pads: only
-- the first acts
local buttonActions = {}
local buttonDown = {}

function onButton(valueObject, value)
    local number = valueObject:getMessage():getParameterNumber()
    local down = value > 0
    if buttonDown[number] == down then
        return
    end
    buttonDown[number] = down
    if ready and down and buttonActions[number] then
        buttonActions[number]()
    end
end

local function contextButton(ids, parameter, action)
    buttonActions[parameter] = action
    for _, id in ipairs(ids) do
        onPush(id, action)
    end
end

-- the ids of a button on each of count pages (four a page from first)
local function buttonIds(first, count, column)
    local ids = {}
    for page = 1, count do
        ids[page] = first + 4 * (page - 1) + column
    end
    return ids
end

-- Prev and Next (buttons 3 and 4 of every page): the page before or after
-- the one shown, round
local PREV, NEXT = 126, 127

local function pageButtons(first, count)
    local function turn(delta)
        local page = pages.getActive():getId()
        pages.display((page - 1 + delta) % count + 1)
    end
    contextButton(buttonIds(first, count, 2), PREV, function()
        turn(-1)
    end)
    contextButton(buttonIds(first, count, 3), NEXT, function()
        turn(1)
    end)
end

-- a push on a toggle's knob (a pad in the grid, e.g. Sync, Send CC): it on
-- or off; toggles { [control id] = its parameter }
local function pushToggles(toggles)
    for id, parameter in pairs(toggles) do
        onPush(id, function()
            setParam(parameter, param(parameter) > 0 and 0 or 1)
        end)
    end
end

-- what every Mini layout has: the pages turned, the toggles pushed
local function startMiniLayout(ids)
    if ids.toggles then
        pushToggles(ids.toggles)
    end
    pageButtons(ids.buttons, ids.pages)
end
