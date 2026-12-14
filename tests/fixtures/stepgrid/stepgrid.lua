-- STEP GRID: a step sequencer drawn as Lua widgets, Anton's own stand-in for
-- the community's widget presets in the tests CI runs (tests/anton_test.py,
-- tests/widget_test.py, tests/engine_test.py; the layout is made by
-- tools/make_ci_fixtures.py).
--
-- Four channels of 16 steps, each an even spread of PULSES hits turned by
-- ROTATE, with per-step overrides (STEP mode) kept in a bank of 64 pattern
-- slots, persisted with persist() and read back with recall().
--
--   1 TEMPO  2 LEVEL (velocities x LEVEL / 127)  3 CLOCK (INTERNAL, MIDI)
--   4 QUICK MODE (widget: a tap cycles PULSES, ROTATE, MUTE, STEP)  5 RUN
--   (widget: a click starts and stops the internal clock)  7 SWING (odd
--   steps late, MIDI clock only)
--   10 PATTERNS (widget, rows 2-6): values en1..en4 (channel on) and sel (the
--      selected channel, its knob). A click on a channel's label switches
--      the channel; a click on a step: PULSES selects the channel, ROTATE
--      turns its first hit there, MUTE switches it, STEP cycles the step's
--      override (none, on, off). Its knob: the selected channel's pulses,
--      in STEP mode the step cursor.
--   11-14 CHn PULSES, 21-24 ROTATE, 31-34 NOTE, 41-44 VELO, 51-54 GATE
--      (% of a step), 61-64 CHn RING (widgets, paint only)
--   71-74 CHn MOD (widgets: depth by the knob, on by a click), 81-84 DEST,
--      91-94 SHAPE
--   100 MIDI CH, 101 OUTPUT, 102 CLEAR (the slot's overrides), 6 SLOT (the
--      bank's slot), 103 MEMORY (widget: a click picks a slot)
--
-- With CLOCK on MIDI it follows the transport: a sixteenth every 6 clocks,
-- Start from the top, Continue from the Song Position; with INTERNAL, RUN
-- plays at TEMPO from the timer. Each step repaints the playhead.
--
-- Copyright (C) 2026 the Anton authors. Free software under the GNU General
-- Public License, version 3 (GPL-3.0-only), as the rest of Anton.

local STEPS, CHANNELS, SLOTS = 16, 4, 64
local TEMPO, LEVEL, CLOCK, QUICK, RUN, SLOT, SWING = 1, 2, 3, 4, 5, 6, 7
local PATTERNS, MIDI_CH, OUTPUT, MEMORY = 10, 100, 101, 103
local MODES = { "PULSES", "ROTATE", "MUTE", "STEP" }
local MODE_STEP = 3
local COLOURS = { BLUE, ORANGE, GREEN, PURPLE }

-- the PATTERNS geometry (logical pixels of its 981 x 416)
local LABEL_W, ROW_H, CELL_X0, CELL_PITCH, CELL_W, CELL_H = 64, 104, 64, 57, 54, 98

local bank = { version = 1, slots = {} }
local step = -1       -- the step playing (0-15), -1: stopped
local pulses = 0      -- MIDI clocks since Start
local position = -1   -- the last Song Position (sixteenths)
local held = {}       -- { note, channel, port, off (clock pulse or ms) }
local cursor = 1      -- STEP mode's cursor

local function value(id, valueId)
    return controls.get(id):getValue(valueId or "value"):getValue()
end

local function setValue(id, valueId, v)
    controls.get(id):getValue(valueId):setValue(v)
end

local function slot()
    return bank.slots[value(SLOT)]
end

-- the hits of channel ch: { [1..16] = true/false }
local function hits(ch)
    local n, turn = value(10 + ch), value(20 + ch)
    local overrides = slot().ov[ch]
    local result = {}
    for i = 0, STEPS - 1 do
        local hit = n > 0 and ((((i - turn) % STEPS) * n) % STEPS) < n
        local o = overrides[i + 1]
        if o == 1 then
            hit = true
        elseif o == 2 then
            hit = false
        end
        result[i + 1] = hit
    end
    return result
end

-- a slot of the bank: overrides (0 none, 1 on, 2 off) and accents per step
local function freshSlot(seed)
    local s = { ov = {}, acc = {} }
    for ch = 1, CHANNELS do
        s.ov[ch], s.acc[ch] = {}, {}
        for i = 1, STEPS do
            seed = (seed * 1103515245 + 12345) % 2147483648
            s.ov[ch][i] = 0
            s.acc[ch][i] = 64 + seed % 64
        end
    end
    return s, seed
end

local function freshBank()
    local seed = 20261214
    bank = { version = 1, slots = {} }
    for n = 1, SLOTS do
        bank.slots[n], seed = freshSlot(seed)
    end
end

-- a bank read back is used when it is whole
local function wholeBank(b)
    if type(b.slots) ~= "table" or #b.slots ~= SLOTS then
        return false
    end
    for n = 1, SLOTS do
        local s = b.slots[n]
        if type(s) ~= "table" or type(s.ov) ~= "table" or type(s.acc) ~= "table"
            or #s.ov ~= CHANNELS or #s.acc ~= CHANNELS then
            return false
        end
        for ch = 1, CHANNELS do
            if #s.ov[ch] ~= STEPS or #s.acc[ch] ~= STEPS then
                return false
            end
        end
    end
    return true
end

-- the bank to the slot's data file (tests/engine_test.py calls it before a
-- state get, as it runs in its own process)
function saveBank()
    persist(bank)
end

function onClear(valueObject, v)
    if v ~= 0 then
        for ch = 1, CHANNELS do
            for i = 1, STEPS do
                slot().ov[ch][i] = 0
            end
        end
        saveBank()
        controls.get(PATTERNS):repaint()
    end
end

-- --- the widgets' paints (they read and draw, nothing else) ---------------

local function paintPatterns(c)
    graphics.setColor(0x101010)
    graphics.fillRect(0, 0, 981, 416)
    local sel = c:getValue("sel"):getValue()
    local stepping = value(QUICK) == MODE_STEP
    for ch = 1, CHANNELS do
        local y = 3 + (ch - 1) * ROW_H
        local on = c:getValue("en" .. ch):getValue() > 0
        local colour = COLOURS[ch]
        graphics.setColor(on and colour or 0x505050)
        graphics.fillCircle(16, y + 18, 7)
        graphics.setColor(ch == sel and WHITE or 0x909090)
        graphics.print(4, y + 44, "CH" .. ch, LABEL_W - 8, LEFT)
        graphics.print(4, y + 66, value(10 + ch) .. "/" .. STEPS, LABEL_W - 8, LEFT)
        local row = hits(ch)
        local overrides = slot().ov[ch]
        for i = 1, STEPS do
            local x = CELL_X0 + (i - 1) * CELL_PITCH
            if row[i] then
                graphics.setColor(on and colour or 0x404040)
                graphics.fillRect(x, y, CELL_W, CELL_H)
            else
                graphics.setColor(0x303030)
                graphics.drawRect(x, y, CELL_W, CELL_H)
            end
            if overrides[i] ~= 0 then
                graphics.setColor(WHITE)
                graphics.fillRect(x + 4, y + CELL_H - 10, CELL_W - 8, 4)
            end
            if stepping and ch == sel and i == cursor then
                graphics.setColor(WHITE)
                graphics.drawRect(x + 2, y + 2, CELL_W - 4, CELL_H - 4)
            end
        end
    end
    if step >= 0 then
        graphics.setColor(WHITE)
        graphics.drawRect(CELL_X0 + step * CELL_PITCH - 2, 0, CELL_W + 4, 416)
    end
end

local function paintQuick(c)
    local b = c:getBounds()
    graphics.setColor(0x202020)
    graphics.fillRoundRect(0, 0, b[3], b[4], 6)
    graphics.setColor(0x909090)
    graphics.print(0, 6, "QUICK", b[3], CENTER)
    graphics.setColor(WHITE)
    graphics.print(0, 28, MODES[c:getValue("value"):getValue() + 1], b[3], CENTER)
end

local function paintRun(c)
    local b = c:getBounds()
    local running = c:getValue("value"):getValue() > 0
    graphics.setColor(running and GREEN or 0x303030)
    graphics.fillRoundRect(0, 0, b[3], b[4], 6)
    graphics.setColor(WHITE)
    graphics.print(0, 6, running and "STOP" or "RUN", b[3], CENTER)
    graphics.print(0, 28, step >= 0 and string.format("%d.%d", step // 4 + 1, step % 4 + 1) or "-",
                   b[3], CENTER)
end

local function paintRing(c)
    local ch = c:getId() - 60
    local b = c:getBounds()
    local cx, cy, r = b[3] // 2, b[4] // 2, b[4] // 2 - 6
    local row = hits(ch)
    local turn = 2 * 3.14159265 / STEPS
    graphics.setColor(0x303030)
    graphics.drawCircle(cx, cy, r)
    for i = 1, STEPS do
        local x = cx + math.floor(r * math.sin((i - 1) * turn) + 0.5)
        local y = cy - math.floor(r * math.cos((i - 1) * turn) + 0.5)
        if i - 1 == step then
            graphics.setColor(WHITE)
            graphics.fillCircle(x, y, 4)
        elseif row[i] then
            graphics.setColor(COLOURS[ch])
            graphics.fillCircle(x, y, 3)
        else
            graphics.setColor(0x505050)
            graphics.drawPixel(x, y)
        end
    end
end

local function paintCard(c)
    local ch = c:getId() - 70
    local b = c:getBounds()
    local depth, on = c:getValue("depth"):getValue(), c:getValue("on"):getValue() > 0
    graphics.setColor(0x000000)
    graphics.fillRect(0, 0, b[3], b[4])
    graphics.setColor(COLOURS[ch])
    graphics.drawRoundRect(0, 0, b[3], b[4], 4)
    graphics.print(8, 6, "CH" .. ch .. " MOD", b[3] - 16, LEFT)
    graphics.setColor(on and COLOURS[ch] or 0x404040)
    graphics.fillRect(8, b[4] - 16, math.floor((b[3] - 16) * depth / 127), 8)
    graphics.setColor(on and WHITE or 0x606060)
    graphics.print(8, 24, on and ("DEPTH " .. depth) or "OFF", b[3] - 16, LEFT)
end

local function paintMemory(c)
    local b = c:getBounds()
    local current = value(SLOT)
    local w, h = (b[3] - 4) // 8, (b[4] - 4) // 8
    graphics.setColor(0x101010)
    graphics.fillRect(0, 0, b[3], b[4])
    for n = 1, SLOTS do
        local x, y = 2 + ((n - 1) % 8) * w, 2 + ((n - 1) // 8) * h
        local used = false
        for ch = 1, CHANNELS do
            for i = 1, STEPS do
                used = used or bank.slots[n].ov[ch][i] ~= 0
            end
        end
        graphics.setColor(used and ORANGE or 0x303030)
        graphics.fillRect(x + 1, y + 1, w - 2, h - 2)
        if n == current then
            graphics.setColor(WHITE)
            graphics.drawRect(x, y, w, h)
        end
    end
end

-- --- touches and knobs ----------------------------------------------------

local function repaintGrid()
    controls.get(PATTERNS):repaint()
    for ch = 1, CHANNELS do
        controls.get(60 + ch):repaint()
    end
end

local function touchPatterns(c, e)
    if e.type ~= CLICK then
        return
    end
    local ch = math.floor((e.y - 3) / ROW_H) + 1
    if ch < 1 or ch > CHANNELS then
        return
    end
    local en = c:getValue("en" .. ch)
    if e.x < LABEL_W then
        en:setValue(1 - en:getValue())
        return
    end
    local i = math.floor((e.x - CELL_X0) / CELL_PITCH) + 1
    if i < 1 or i > STEPS then
        return
    end
    local mode = value(QUICK)
    if mode == 0 then
        c:getValue("sel"):setValue(ch)
    elseif mode == 1 then
        setValue(20 + ch, "value", (i - 1) % STEPS)
    elseif mode == 2 then
        en:setValue(1 - en:getValue())
    else
        local overrides = slot().ov[ch]
        overrides[i] = (overrides[i] + 1) % 3
        cursor = i
        c:getValue("sel"):setValue(ch)
    end
    repaintGrid()
end

local function potPatterns(c, e)
    if e.type ~= 2 then
        return
    end
    local sel = c:getValue("sel"):getValue()
    if value(QUICK) == MODE_STEP then
        cursor = math.max(1, math.min(STEPS, cursor + (e.delta > 0 and 1 or -1)))
    else
        local n = controls.get(10 + sel):getValue("value")
        n:setValue(math.max(0, math.min(STEPS, n:getValue() + e.delta)))
    end
    repaintGrid()
end

local function touchQuick(c, e)
    if e.type == DOWN then
        local mode = c:getValue("value")
        mode:setValue((mode:getValue() + 1) % #MODES)
        controls.get(PATTERNS):repaint()
    end
end

local function stopNotes()
    for _, h in ipairs(held) do
        midi.sendNoteOff(h.port, h.channel, h.note, 0)
    end
    held = {}
end

local function startInternal()
    step = -1
    timer.setPeriod(math.floor(15000 / value(TEMPO)))
    timer.enable()
end

local function touchRun(c, e)
    if e.type == CLICK then
        local run = c:getValue("value")
        run:setValue(1 - run:getValue())
        if run:getValue() > 0 and value(CLOCK) == 0 then
            startInternal()
        else
            timer.disable()
            stopNotes()
            step = -1
        end
        repaintGrid()
        c:repaint()
    end
end

local function touchCard(c, e)
    if e.type == CLICK then
        local on = c:getValue("on")
        on:setValue(1 - on:getValue())
        c:repaint()
    end
end

local function potCard(c, e)
    if e.type == 2 then
        local depth = c:getValue("depth")
        depth:setValue(math.max(0, math.min(127, depth:getValue() + e.delta)))
        c:repaint()
    end
end

local function touchMemory(c, e)
    if e.type == CLICK then
        local b = c:getBounds()
        local w, h = (b[3] - 4) // 8, (b[4] - 4) // 8
        local column = math.max(0, math.min(7, math.floor((e.x - 2) / w)))
        local row = math.max(0, math.min(7, math.floor((e.y - 2) / h)))
        setValue(SLOT, "value", row * 8 + column + 1)
        c:repaint()
        repaintGrid()
    end
end

-- --- playing ----------------------------------------------------------------

local function port()
    return value(OUTPUT) == 0 and PORT_1 or PORT_2
end

-- the modulation of a channel at a step: -1..1 of its SHAPE over a bar
local function modulationAt(ch, i)
    local card = controls.get(70 + ch)
    if card:getValue("on"):getValue() == 0 then
        return 0
    end
    local shape, phase = value(90 + ch), i / STEPS
    local m
    if shape == 0 then
        m = math.sin(phase * 2 * 3.14159265)
    elseif shape == 1 then
        m = 1 - 4 * math.abs(phase - 0.5)
    else
        m = ((i * 7919 + ch * 104729) % 200) / 100 - 1
    end
    return m * card:getValue("depth"):getValue() / 127
end

-- plays step i (0-15); off: when its notes end, in the clock's terms
local function play(i, off)
    step = i
    if not slot() then
        return
    end
    local channel = value(MIDI_CH)
    for ch = 1, CHANNELS do
        if value(PATTERNS, "en" .. ch) > 0 and hits(ch)[i + 1] then
            local m = modulationAt(ch, i)
            local dest = value(80 + ch)
            local note = value(30 + ch) + ((dest == 2) and math.floor(m * 12) or 0)
            local velocity = value(40 + ch) * slot().acc[ch][i + 1] // 127 * value(LEVEL) // 127
            if dest == 0 then
                velocity = velocity + math.floor(m * 40)
            end
            velocity = math.max(1, math.min(127, velocity))
            note = math.max(0, math.min(127, note))
            midi.sendNoteOn(port(), channel, note, velocity)
            held[#held + 1] = { note = note, channel = channel, port = port(), off = off(ch, m) }
        end
    end
    repaintGrid()
    controls.get(RUN):repaint()
end

local function release(now)
    local keep = {}
    for _, h in ipairs(held) do
        if now >= h.off then
            midi.sendNoteOff(h.port, h.channel, h.note, 0)
        else
            keep[#keep + 1] = h
        end
    end
    held = keep
end

local function gate(ch, m)
    local g = value(50 + ch)
    if value(80 + ch) == 1 then
        g = g + math.floor(m * 40)
    end
    return math.max(1, math.min(100, g))
end

function transport.onClock(midiInput)
    if value(CLOCK) ~= 1 then
        return
    end
    release(pulses)
    local delay = (math.floor(pulses / 6) % 2 == 1) and math.floor(value(SWING) * 3 / 50) or 0
    if pulses % 6 == delay then
        local at = pulses
        play(math.floor(pulses / 6) % STEPS, function(ch, m)
            return at + math.max(1, math.floor(6 * gate(ch, m) / 100))
        end)
    end
    pulses = pulses + 1
end

function transport.onStart(midiInput)
    stopNotes()
    pulses = 0
end

function transport.onStop(midiInput)
    stopNotes()
    step = -1
    repaintGrid()
end

function transport.onContinue(midiInput)
    if position >= 0 then
        pulses = position * 6
    end
end

function transport.onSongPosition(midiInput, sixteenths)
    position = sixteenths
end

function timer.onTick()
    if value(CLOCK) ~= 0 or value(RUN) == 0 then
        timer.disable()
        return
    end
    local now = schedule.now()
    local period = 15000 / value(TEMPO)
    release(now)
    play((step + 1) % STEPS, function(ch, m)
        return now + period * gate(ch, m) / 100
    end)
end

-- --- the load ---------------------------------------------------------------

-- a Custom control made a widget: its callbacks, and drawn by them (the page
-- on screen was drawn before onReady gave it a paint callback)
local function widget(id, paint, touch, pot)
    local c = controls.get(id)
    c:setPaintCallback(paint)
    if touch then
        c:setTouchCallback(touch)
    end
    if pot then
        c:setPotCallback(pot)
    end
    c:repaint()
end

function preset.onReady()
    -- the Mini's layout of this preset would have its controls from 201
    -- on: look for them, as a preset made for both looks for its other
    -- layout's (preset.getControl answers nil for a missing control; each
    -- miss is a line in the firmware's log)
    local mini = 0
    for id = 201, 336 do
        if preset.getControl(id) then
            mini = mini + 1
        end
    end
    -- the bank: as persisted, else made afresh (and persisted)
    local saved = {}
    if recall(saved) and wholeBank(saved) then
        bank = saved
    else
        freshBank()
        saveBank()
    end
    widget(PATTERNS, paintPatterns, touchPatterns, potPatterns)
    widget(QUICK, paintQuick, touchQuick)
    widget(RUN, paintRun, touchRun)
    for ch = 1, CHANNELS do
        widget(60 + ch, paintRing)
        widget(70 + ch, paintCard, touchCard, potCard)
    end
    widget(MEMORY, paintMemory, touchMemory)
    if value(RUN) > 0 and value(CLOCK) == 0 then
        startInternal()
    end
end
