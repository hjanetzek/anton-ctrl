-- step i's parameters: base + i
local NOTE, VEL, ON, PROB, RATCHET = 0, 16, 32, 48, 64
local LENGTH, DIV, SWING, TRANSPOSE, GATE, CHANNEL, SEED = 81, 82, 83, 84, 85, 86, 87
-- the Mini's: the step selected on Chance, its probability and ratchets;
-- the buttons Random and Clear
local STEP_SEL, PROB_SEL, RATCH_SEL = 110, 111, 112
local RANDOM, CLEAR = 120, 121
-- each step's own gate (0: the pattern's Gate, 1-100 %; + 128: tied) and
-- micro timing (-50..50 % of a step): base + i
local SGATE, MICRO, TIED = 130, 150, 128
-- the detail page's controls (the steps selected: their values)
local DNOTE, DVEL, DGATE, DPROB, DRATCH, DMICRO, DTIE, MULTI, CLOSE, DSTEP =
    190, 191, 192, 193, 194, 195, 196, 197, 198, 199
-- the Steps pages' pads: step i's momentary pad, base + i
local STEPPAD = 170

-- the controls of each layout: the mk2's four pages (Steps: step i's pad
-- pads + i - 1, a widget; Notes: the widget; Velocity; Chance) and its
-- detail page (5: the widget again, 99); the Mini's eight (Steps 1-8 and
-- 9-16: the pads; Notes 1-8 and 9-16, Vel 1-8 and 9-16: step i's knob
-- base + i - 1; Chance; Setup), four buttons a page from 300 (Random,
-- Clear, Prev, Next), and its detail page (9: the buttons Multi and Close)
local ID = layoutIds{
    mk2 = { probe = 90, widgets = { 91, 90, 99 }, pads = 171, detail = 5, dtie = 196,
            dstep = 199 },
    mini = { probe = 290, widgets = { 290 }, pads = 471, notes = 201, vels = 217, step = 288,
             buttons = 300, pages = 8, random = 297, detail = 9, dtie = 396, dstep = 399, multi = 332,
             close = 333 },
}

local BRIGHT, DIM, OFF = 0x529DEC, 0x2C5A88, 0x262626
local NOTE_ON, VEL_ON, STEP_OFF = 0x529DEC, 0xF49500, 0x5A5A5A
-- a step's pad: on, off, past the length, selected (while the detail shows)
local PAD_ON, PAD_OFF, PAD_PAST, PAD_SELECTED = 0xF49500, 0x5A5A5A, 0x262626, 0x03A598

local pat = nil -- the pattern: sixteen steps of notes

-- a step's own gate (0: the pattern's) and tie, from the one parameter
local function gateOf(i)
    return param(SGATE + i) % TIED
end

local function tiedOf(i)
    return param(SGATE + i) >= TIED
end

-- step i as the pattern takes it
local function stepOf(i)
    local velocity = param(VEL + i)
    local gate = gateOf(i)
    return { note = param(NOTE + i), velocity = max(1, velocity),
             active = param(ON + i) > 0 and velocity > 0,
             probability = param(PROB + i) / 100, ratchet = param(RATCHET + i),
             gate = (gate > 0 and gate or param(GATE)) / 100,
             offset = param(MICRO + i) / 100, tie = tiedOf(i) }
end

local function stepsNow()
    local steps = {}
    for i = 1, param(LENGTH) do
        steps[i] = stepOf(i)
    end
    return steps
end

local function isOn(i)
    return param(ON + i) > 0 and param(VEL + i) > 0
end

-- the step details' selection (below): [step] = true while the detail shows
local selected = {}
local detailShown = false
local multi = false

-- the Mini's Multi (context button 1, and the detail page's): while it is
-- on, taps on the steps select them (no detail needed), a hold opens the
-- detail with them, Clear turns off only them; the mk2's Multi acts in the
-- detail only
local function picking()
    return ID.mini and multi
end

-- the steps' pads (both layouts) in their state's colour, so the page view
-- (a host's pad lights) shows it: on, off, past the length, selected while
-- the detail shows. The Mini: a step's knobs (its note's, its velocity's)
-- in its colour when on, grey when off (the mk2 has its on pads). Only
-- the changes are set (a colour change is a view change for a host)
local shownOn = {}
local shownPad = {}

local function showSteps()
    local length = param(LENGTH)
    for i = 1, 16 do
        local on = isOn(i)
        local colour = PAD_OFF
        if (detailShown or picking()) and selected[i] then
            colour = PAD_SELECTED
        elseif i > length then
            colour = PAD_PAST
        elseif on then
            colour = PAD_ON
        end
        if shownPad[i] ~= colour then
            shownPad[i] = colour
            controls.get(ID.pads + i - 1):setColor(colour)
        end
        if ID.mini and shownOn[i] ~= on then
            shownOn[i] = on
            controls.get(ID.notes + i - 1):setColor(on and NOTE_ON or STEP_OFF)
            controls.get(ID.vels + i - 1):setColor(on and VEL_ON or STEP_OFF)
        end
    end
end

local function update()
    showSteps()
    local options = { steps = stepsNow(), division = SEQ_DIVISIONS[param(DIV) + 1],
                      swing = param(SWING) / 100, transpose = param(TRANSPOSE),
                      device = NOTES, channel = param(CHANNEL), seed = param(SEED) }
    if pat == nil then
        options.onStep = repaintWidget
        pat = modulation.pattern(options)
    else
        pat:set(options)
    end
    repaintWidget()
end

function onParam(valueObject, value)
    if ready then
        update()
    end
end

-- the Mini's Chance page: Prob and Ratch are the step selected's
function onSelect(valueObject, value)
    if ready then
        local i = param(STEP_SEL)
        setParam(PROB_SEL, param(PROB + i))
        setParam(RATCH_SEL, param(RATCHET + i))
        repaintWidget()
    end
end

function onSelected(valueObject, value)
    if ready then
        local i = param(STEP_SEL)
        setParam(PROB + i, param(PROB_SEL))
        setParam(RATCHET + i, param(RATCH_SEL))
    end
end

-- a step on or off (the Mini: a push on its note's or velocity's knob, or
-- on Step); one whose velocity is 0 turned on gets 100
local function toggle(i)
    if param(ON + i) > 0 and param(VEL + i) > 0 then
        setParam(ON + i, 0)
    else
        setParam(ON + i, 1)
        if param(VEL + i) == 0 then
            setParam(VEL + i, 100)
        end
    end
end

-- Random: new notes, a minor pentatonic over two octaves from the lowest
-- note's C; Clear: every step off (all off already: every step on)
local PENTATONIC = { 0, 3, 5, 7, 10, 12, 15, 17, 19, 22 }

local function randomNotes()
    local lowest = 127
    for i = 1, 16 do
        lowest = min(lowest, param(NOTE + i))
    end
    local root = min(103, lowest - lowest % 12)
    for i = 1, 16 do
        setParam(NOTE + i, root + PENTATONIC[math.random(#PENTATONIC)])
    end
end

-- Clear: with the Mini's Multi on and steps selected, those turned off (the
-- selection kept: Multi off drops it)
local function clearSteps()
    if picking() and next(selected) then
        for i in pairs(selected) do
            setParam(ON + i, 0)
        end
        return
    end
    local any = false
    for i = 1, 16 do
        any = any or param(ON + i) > 0
    end
    for i = 1, 16 do
        setParam(ON + i, any and 0 or 1)
    end
end

-- the step details (an Anton extension, pages.showDetail: on a unit
-- without it a press only toggles): a long press on a step (the mk2's
-- widget; the Mini: a push held on a step's knob) shows the detail page
-- with that step selected; while it shows a press on a step selects it
-- (with Multi on: adds or removes it), and the detail page's controls are
-- the selected steps' values ("mixed" where they differ), a change set on
-- each of them. Closed (Close, a tap outside, the host's back button, a
-- page switch): the selection cleared.
local DETAIL = pages.showDetail ~= nil
local HOLD_MS = 500
local cursor = 1 -- the step the detail's Step knob shows
local shown = {} -- [detail parameter] = the value the script put there
local mixed = {} -- [detail parameter] = true: the selected steps differ

local function selection()
    local list = {}
    for i = 1, 16 do
        if selected[i] then
            list[#list + 1] = i
        end
    end
    return list
end

-- a step's values into the pattern now (the step alone: a note it no
-- longer plays ends, S1's guarantee); the rest follows from onParam
local function pushStep(i)
    if pat ~= nil and i <= param(LENGTH) then
        local s = stepOf(i)
        s.step = i
        pat:set(s)
    end
end

-- the detail's fields: a step's value and how a value is set on a step
local FIELDS = {
    [DNOTE] = { lo = 0, hi = 127, get = function(i) return param(NOTE + i) end,
                set = function(i, v) setParam(NOTE + i, v) end },
    [DVEL] = { lo = 0, hi = 127, get = function(i) return param(VEL + i) end,
               set = function(i, v) setParam(VEL + i, v) end },
    [DGATE] = { lo = 0, hi = 100, get = gateOf,
                set = function(i, v) setParam(SGATE + i, v + (tiedOf(i) and TIED or 0)) end },
    [DPROB] = { lo = 0, hi = 100, get = function(i) return param(PROB + i) end,
                set = function(i, v) setParam(PROB + i, v) end },
    [DRATCH] = { lo = 1, hi = 4, get = function(i) return param(RATCHET + i) end,
                 set = function(i, v) setParam(RATCHET + i, v) end },
    [DMICRO] = { lo = -50, hi = 50, get = function(i) return param(MICRO + i) end,
                 set = function(i, v) setParam(MICRO + i, v) end },
    [DTIE] = { lo = 0, hi = 1, get = function(i) return tiedOf(i) and 1 or 0 end,
               set = function(i, v) setParam(SGATE + i, gateOf(i) + (v > 0 and TIED or 0)) end },
}

-- a value put into a detail control by the script: its value function
-- (run at the next repaint pass) sees it is the one put there and does not
-- write it back; set to another value first when it already holds it, so
-- its label is formatted again ("mixed" or not)
local function showValue(p, v, lo, hi)
    shown[p] = v
    if param(p) == v then
        setParam(p, v == lo and hi or lo)
    end
    setParam(p, v)
end

-- the selected steps' values into the detail's controls
local function loadDetail()
    local list = selection()
    for p, f in pairs(FIELDS) do
        local first, same = nil, true
        for _, i in ipairs(list) do
            local v = f.get(i)
            if first == nil then
                first = v
            elseif v ~= first then
                same = false
            end
        end
        if first ~= nil then
            mixed[p] = not same
            showValue(p, first, f.lo, f.hi)
        end
    end
    mixed[DSTEP] = #list > 1
    showValue(DSTEP, cursor, 1, 16)
end

local function mixedOr(p, fmt)
    return function(valueObject, value)
        if mixed[p] and value == shown[p] then
            return "mixed"
        end
        return fmt(value)
    end
end

local function percent(v)
    return format("%d%%", v)
end

fmtDNote = mixedOr(DNOTE, noteName)
fmtDVel = mixedOr(DVEL, function(v)
    return v == 0 and "Rest" or format("%d", v)
end)
fmtDGate = mixedOr(DGATE, function(v)
    return v == 0 and format("Pat %d%%", param(GATE)) or percent(v)
end)
fmtDProb = mixedOr(DPROB, percent)
fmtDRatch = mixedOr(DRATCH, function(v)
    return v == 1 and "1" or format("%d x", v)
end)
fmtDMicro = mixedOr(DMICRO, function(v)
    return v == 0 and "0%" or format("%+d%%", v)
end)
fmtDTie = mixedOr(DTIE, function(v)
    return v > 0 and "On" or "Off"
end)

-- the Step knob: the step it shows (with several selected, or another,
-- how many are)
function fmtDStep(valueObject, value)
    local n = #selection()
    if n > 1 or (n == 1 and not selected[value]) then
        return format("%d (%d sel)", value, n)
    end
    return format("%d", value)
end

-- a detail control turned (a knob, a touch, the host): its value on every
-- selected step, absolute
function onDetail(valueObject, value)
    local p = valueObject:getMessage():getParameterNumber()
    if not ready or shown[p] == value then
        return
    end
    shown[p] = value
    mixed[p] = false
    local f = FIELDS[p]
    local list = selection()
    for _, i in ipairs(list) do
        f.set(i, value)
    end
    for _, i in ipairs(list) do
        pushStep(i)
    end
    showSteps()
    repaintWidget()
end

-- a step chosen while the detail shows: selected (Multi off: alone; on:
-- added, or removed while another stays)
local function selectStep(i)
    if multi then
        if not selected[i] then
            selected[i] = true
        elseif #selection() > 1 then
            selected[i] = nil
        end
    else
        selected = { [i] = true }
    end
    cursor = i
    loadDetail()
    showSteps()
    repaintWidget()
end

-- a step chosen with the Mini's Multi on and no detail showing: selected
-- or deselected
local function pickStep(i)
    selected[i] = not selected[i] or nil
    cursor = i
    showSteps()
    repaintWidget()
end

-- a tap with no detail showing: the step on or off, or with the Mini's
-- Multi on picked
local function tap(i)
    if picking() then
        pickStep(i)
    else
        toggle(i)
    end
end

-- the detail shown with step i selected (a long press, a held push; with
-- the Mini's Multi on: added to the steps selected)
local function openDetail(i)
    if detailShown then
        selectStep(i)
        return
    end
    if picking() then
        selected[i] = true
    else
        selected = { [i] = true }
    end
    cursor = i
    loadDetail()
    if not pages.showDetail(ID.detail) and not picking() then
        selected = {}
    end
    showSteps()
    repaintWidget()
end

-- the Step knob: Multi off, the step selected; on, only the cursor moves
-- (a push on it adds or removes that step)
function onDetailStep(valueObject, value)
    if not ready or shown[DSTEP] == value then
        return
    end
    shown[DSTEP] = value
    cursor = value
    if detailShown and not multi then
        selected = { [value] = true }
        loadDetail()
        showSteps()
    end
    repaintWidget()
end

-- Multi (the parameter of every Multi button): turned off on the Mini with
-- no detail showing, the selection goes
function onMulti(valueObject, value)
    local now = value > 0
    if now == multi then
        return
    end
    multi = now
    if ready and ID.mini and not multi and not detailShown then
        selected = {}
        showSteps()
        repaintWidget()
    end
end

function onClose(valueObject, value)
    if ready and value > 0 and DETAIL then
        setParam(CLOSE, 0)
        pages.closeDetail()
    end
end

-- shown, replaced or closed, whoever did it: closed, the selection goes;
-- shown by another (a script, a host) with none selected, the Step knob's
-- step is
function pages.onDetailChange(new, old)
    detailShown = new ~= 0
    if not detailShown then
        if not picking() then
            selected = {}
        end
    elseif #selection() == 0 then
        cursor = param(DSTEP)
        selected = { [cursor] = true }
        loadDetail()
    end
    showSteps()
    repaintWidget()
end

-- the widget's touches: a tap on a step toggles it (the detail showing:
-- selects it), a long press opens the detail
local function stepAt(c, x)
    local w = c:getBounds()[WIDTH]
    return max(1, min(16, floor((x - 4) / ((w - 8) / 16)) + 1))
end

local function touchSteps(c, event)
    if not ready then
        return
    end
    if event.type == CLICK then
        local i = stepAt(c, event.x)
        if detailShown then
            selectStep(i)
        else
            tap(i)
        end
    elseif DETAIL and event.type == LONG then
        openDetail(stepAt(c, event.x))
    end
end

-- the detail's pushes (the Mini's knobs and buttons; any host's
-- anton_switch_pot): Tie on or off, Step added or removed (Multi on),
-- Multi, Close
local function startDetailPushes()
    onPush(ID.dtie, function()
        setParam(DTIE, param(DTIE) > 0 and 0 or 1)
    end)
    onPush(ID.dstep, function()
        if detailShown and multi then
            selectStep(cursor)
        end
    end)
    if ID.multi then
        onPush(ID.multi, function()
            setParam(MULTI, param(MULTI) > 0 and 0 or 1)
        end)
        onPush(ID.close, function()
            pages.closeDetail()
        end)
    end
end

-- a step pressed and let go: a step's pad (its value function: 1 pressed,
-- 0 let go, from a touch, a host's anton_set_value, a knob), a push on a
-- step's knob (the Mini; any host's anton_switch_pot). Let go before
-- HOLD_MS it toggles the step; held that long it opens the detail with the
-- step selected (and the letting go does nothing). While the detail shows
-- a press selects the step at once (with Multi on: adds or removes it).
-- Without the extension a pad toggles when let go (a knob's push at the
-- push, below). Each key (a pad, a knob) holds its own press, so several
-- pads may be down at once
local held = {} -- [key] = { step, handle, done }

local function stepDown(key, i, pad)
    if not DETAIL then
        held[key] = { step = i }
        return
    end
    -- (the Mini's Multi on, no detail: a tap picks the step, a hold opens
    -- the detail with the steps picked and this one)
    if detailShown then
        held[key] = { step = i, done = true }
        selectStep(i)
        return
    end
    local press = { step = i }
    held[key] = press
    press.handle = schedule.after(HOLD_MS, function()
        if held[key] == press then
            press.done = true
            openDetail(i)
            if pad then
                -- a pad held on the screen: the panel takes the touch's
                -- end, the pad would stay down (and its next press be no
                -- change); let go here (a host's letting go then changes
                -- nothing)
                setParam(STEPPAD + i, 0)
            end
        end
    end)
end

-- let go: a tap (shorter than HOLD_MS) toggles; without a press seen (the
-- press and the letting go in one pass of the value functions, which see
-- only the last value: a quick tap) it is a tap as well
local function stepUp(key, i)
    local press = held[key]
    held[key] = nil
    if press then
        if not press.done then
            if press.handle then
                schedule.cancel(press.handle)
            end
            tap(press.step)
        end
    elseif detailShown then
        selectStep(i)
    else
        tap(i)
    end
end

-- a step's pad: pressed (1) or let go (0)
function onStepPad(valueObject, value)
    if not ready then
        return
    end
    local i = valueObject:getMessage():getParameterNumber() - STEPPAD
    if value > 0 then
        stepDown(i, i, true)
    else
        stepUp(i, i)
    end
end

-- a push on a step's knob or pad (the Mini): as a pad's press
local function stepPush(id, stepFn)
    if not DETAIL then
        onPush(id, function()
            tap(stepFn())
        end)
        return
    end
    local key = "push" .. id
    local step = nil
    controls.get(id):setSwitchCallback(function(c, event)
        if not ready then
            return
        end
        if event.type == 1 then
            step = stepFn()
            stepDown(key, step)
        elseif event.type == 3 and held[key] then
            stepUp(key, step)
        end
    end)
end

local function startMini()
    for i = 1, 16 do
        stepPush(ID.pads + i - 1, function()
            return i
        end)
        stepPush(ID.notes + i - 1, function()
            return i
        end)
        stepPush(ID.vels + i - 1, function()
            return i
        end)
    end
    stepPush(ID.step, function()
        return param(STEP_SEL)
    end)
    -- button 1 Multi (a toggle of MULTI, as the detail page's), 2 Clear;
    -- Random a pad on Setup
    for _, id in ipairs(buttonIds(ID.buttons, ID.pages, 0)) do
        onPush(id, function()
            setParam(MULTI, param(MULTI) > 0 and 0 or 1)
        end)
    end
    contextButton({ ID.random }, RANDOM, randomNotes)
    contextButton(buttonIds(ID.buttons, ID.pages, 1), CLEAR, clearSteps)
    pageButtons(ID.buttons, ID.pages)
    onSelect()
end

-- the widget: a column a step, its note as the height of its bar and its
-- name, its velocity as the colour, probability as the part of the bar
-- drawn solid, ratchets as ticks above it; the step playing framed (only
-- while the transport rolls); steps past the length dark

local function paintSteps(c)
    if not modulation or not modulation.pattern then
        needsAnton(c)
        return
    end
    local w, h = frame(c, false)
    local length = param(LENGTH)
    local current = nil
    if pat ~= nil and rolling() then
        current = pat:position()
    end
    local lowest, highest = 127, 0
    for i = 1, 16 do
        lowest = min(lowest, param(NOTE + i))
        highest = max(highest, param(NOTE + i))
    end
    local span = max(12, highest - lowest)
    local cell = (w - 8) / 16
    -- a widget one row high (the mk2's detail panel's copy): no title, the
    -- bars from the top
    local compact = h < 100
    local top, bottom = 22, h - 22
    if compact then
        top, bottom = 8, h - 23
    end
    for i = 1, 16 do
        local x = floor(4 + (i - 1) * cell)
        local bw = floor(cell) - 4
        local note, velocity = param(NOTE + i), param(VEL + i)
        local on = param(ON + i) > 0 and velocity > 0 and i <= length
        local y = floor(bottom - (note - lowest) / span * (bottom - top - 8) - 8)
        if i > length then
            graphics.setColor(OFF)
            graphics.drawRect(x, top, bw, bottom - top)
        elseif on then
            -- probability: the solid part of the bar, the rest outlined
            local solid = floor((bottom - y) * param(PROB + i) / 100)
            graphics.setColor(velocity >= 100 and BRIGHT or DIM)
            graphics.drawRect(x, y, bw, bottom - y)
            graphics.fillRect(x, bottom - solid, bw, solid)
            for r = 1, param(RATCHET + i) - 1 do
                graphics.fillRect(x + r * floor(bw / 4), y - 6, 3, 4)
            end
        else
            graphics.setColor(DIM)
            graphics.drawLine(x, bottom - 1, x + bw, bottom - 1)
        end
        if on and tiedOf(i) then
            -- tied: a line on to the next step
            graphics.drawLine(x + bw, y, x + floor(cell), y)
        end
        -- marked: the steps the detail edits while it shows, else (the
        -- Mini) the step Chance's knobs edit
        local marked
        if detailShown or picking() then
            marked = selected[i]
        else
            marked = ID.mini and i == param(STEP_SEL)
        end
        graphics.setColor(marked and GREEN or (i <= length and WHITE or DIMMED))
        graphics.print(x, bottom + (compact and 0 or 4), noteName(note), bw, ALIGN_CENTER)
        if marked then
            graphics.fillRect(x, h - 4, bw, 2)
            if detailShown and i == cursor then
                graphics.fillRect(x, h - 8, bw, 2)
            end
        end
        if current == i then
            graphics.setColor(WHITE)
            graphics.drawRect(x - 2, top - 4, bw + 4, bottom - top + 22)
        end
    end
    if not compact then
        graphics.setColor(BRIGHT)
        graphics.print(8, 4, format("Step Seq  %d x %s  ch %d", length,
                                    SEQ_DIVISIONS[param(DIV) + 1], param(CHANNEL)),
                       floor(w / 2), ALIGN_LEFT)
    end
end

function preset.onReady()
    if startSequencer(ID.widgets, paintSteps) then
        for _, id in ipairs(ID.widgets) do
            controls.get(id):setTouchCallback(touchSteps)
        end
        multi = param(MULTI) > 0
        if DETAIL then
            startDetailPushes()
        end
        if ID.mini then
            startMini()
        end
        update()
    end
end
