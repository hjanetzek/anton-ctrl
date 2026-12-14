-- What the Sequencer presets share: the notes come from Anton's engine (a
-- pattern of the `modulation` module plays them on the transport's steps,
-- no Lua per step); this script makes the patterns, changes them when a
-- control changes and draws the widget.

local NOTES = DEV + 1 -- the device the notes go out on (port 1, its channel set by Channel)

local NOTE_NAMES = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }

local function noteName(n)
    return NOTE_NAMES[n % 12 + 1] .. tostring(floor(n / 12) - 1)
end

function fmtNote(valueObject, value)
    return noteName(value)
end

function fmtOnOff(valueObject, value)
    return value > 0 and "On" or "Off"
end

-- the step lengths offered, longest first
local SEQ_DIVISIONS = { "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32" }

-- whether the transport the preset follows rolls (the engine's view)
local function rolling()
    local _, isRolling = modulation.position()
    return isRolling
end

-- the widgets (one in the mk2's layout, one or more on the Mini's pages),
-- repainted when the transport starts or stops (a step's repaint comes
-- from the patterns' onStep)
local widgets = {}
local wasRolling = false

local function repaintWidget()
    for _, w in ipairs(widgets) do
        w:repaint()
    end
end

function timer.onTick()
    local now = modulation ~= nil and rolling()
    if now ~= wasRolling then
        wasRolling = now
        repaintWidget()
    end
end

-- a page shown again, on screen or in the background: drawn anew
function pages.onChange(newPage, oldPage)
    repaintWidget()
end

local function startSequencer(widgetIds, paint)
    for _, id in ipairs(widgetIds) do
        local w = controls.get(id)
        w:setPaintCallback(paint)
        widgets[#widgets + 1] = w
    end
    events.subscribe(PAGES)
    if not modulation or not modulation.pattern then
        info.setText("Needs Anton")
        return false
    end
    ready = true
    timer.setPeriod(100)
    timer.enable()
    return true
end
