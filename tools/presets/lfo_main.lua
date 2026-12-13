
-- the controls' value functions: everything read again and handed to the
-- engine (a modulation made again only when its MIDI CC output changed)
function onParam(valueObject, value)
    if ready then
        for _, l in ipairs(LFOS) do
            lfoUpdate(l)
        end
    end
end

-- RETRIG Note: each note on starts a free-running cycle again
function midi.onNoteOn(midiInput, channel, note, velocity)
    if ready then
        for _, l in ipairs(LFOS) do
            lfoRetrigger(l)
        end
    end
end

local scope = nil

local function paintScope(c)
    if not modulation then
        needsAnton(c)
        return
    end
    local w, h = frame(c, true)
    local now = schedule.now()
    for i, l in ipairs(LFOS) do
        if i == 1 then
            lfoDraw(l, w, h, now, 8, ALIGN_LEFT)
        else
            lfoDraw(l, w, h, now, floor(w / 2) + 4, ALIGN_RIGHT)
        end
    end
end

function timer.onTick()
    scope:repaint()
end

function preset.onReady()
    scope = controls.get(SCOPE)
    scope:setPaintCallback(paintScope)
    if not modulation then
        info.setText("Needs Anton")
        return
    end
    ready = true
    for _, l in ipairs(LFOS) do
        lfoUpdate(l)
    end
    timer.setPeriod(40)
    timer.enable()
end
