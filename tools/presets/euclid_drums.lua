-- voice v (1-4): its parameters from (v - 1) * 6: Hits, Steps, Rotate, Note, Vel, Prob
local HITS, STEPS, ROTATE, NOTE, VEL, PROB = 1, 2, 3, 4, 5, 6
local DIV, SWING, CHANNEL, SEED, MUTE = 25, 26, 27, 28, 28 -- Mute v: 28 + v

-- the controls of each layout: the mk2's (Rhythm, Setup: one widget); the
-- Mini's (a voice a page: its knobs 200 + its parameters, its ring
-- 240 + v; Setup: the four rings), four buttons a page from 300 (Mute on a
-- voice's page, Prev, Next)
local ID = layoutIds{
    mk2 = { probe = 40, widgets = { 40 } },
    mini = { probe = 245, widgets = { 241, 242, 243, 244, 245 }, knobs = 200, rings = 240,
             buttons = 300, pages = 5 },
}

local VOICES = { "Kick", "Snare", "Hat", "Perc" }
local COLORS = { 0xF45C51, 0xF49500, 0x03A598, 0xC44795 }

local voices = {} -- each voice's pattern and its hits (true or false a step)

local function control(v, which)
    return (v - 1) * 6 + which
end

local function voiceSteps(v)
    local steps = param(control(v, STEPS))
    local hits = min(param(control(v, HITS)), steps)
    local list = modulation.euclid{ hits = hits, steps = steps,
                                    rotate = param(control(v, ROTATE)) % steps,
                                    note = param(control(v, NOTE)),
                                    velocity = param(control(v, VEL)), gate = 0.5 }
    local prob = param(control(v, PROB)) / 100
    local shape = {}
    for i, s in ipairs(list) do
        if s then
            s.probability = prob
        end
        shape[i] = s and true or false
    end
    return list, shape
end

local function update()
    local common = { division = SEQ_DIVISIONS[param(DIV) + 1], swing = param(SWING) / 100,
                     device = NOTES, channel = param(CHANNEL) }
    for v = 1, 4 do
        local list, shape = voiceSteps(v)
        local options = { steps = list, mute = param(MUTE + v) > 0,
                          seed = param(SEED) * 4 + v }
        for k, x in pairs(common) do
            options[k] = x
        end
        local voice = voices[v]
        if voice == nil then
            -- the first voice repaints the widget at each step
            options.onStep = (v == 1) and repaintWidget or nil
            voices[v] = { pattern = modulation.pattern(options), shape = shape }
        else
            voice.pattern:set(options)
            voice.shape = shape
        end
    end
    repaintWidget()
end

function onParam(valueObject, value)
    if ready then
        update()
    end
end

-- the widget: a ring a voice, its steps round it from the top clockwise,
-- the hits in its colour (dark when muted), the step playing white (only
-- while the transport rolls)

local function paintRings(c)
    if not modulation or not modulation.pattern then
        needsAnton(c)
        return
    end
    -- a voice's ring on the Mini: that voice in its colours, the others dark
    local focus = nil
    if ID.mini then
        focus = c:getId() - ID.rings
        focus = (focus >= 1 and focus <= 4) and focus or nil
    end
    local w, h = frame(c, false)
    local isRolling = rolling()
    local radius = floor(min(w / 8, h / 2) - 18)
    for v = 1, 4 do
        local voice = voices[v]
        local cx, cy = floor(w * (2 * v - 1) / 8), floor(h / 2) + 6
        local muted = param(MUTE + v) > 0
        local color = muted and DIMMED or COLORS[v]
        if focus and focus ~= v then
            color = GRID
        end
        graphics.setColor(GRID)
        graphics.drawCircle(cx, cy, radius)
        local current = nil
        if voice and isRolling then
            current = voice.pattern:position()
        end
        local shape = voice and voice.shape or {}
        local n = #shape
        for i = 1, n do
            local a = (i - 1) / n * 2 * math.pi
            local x = floor(cx + math.sin(a) * radius + 0.5)
            local y = floor(cy - math.cos(a) * radius + 0.5)
            if i == current then
                graphics.setColor(WHITE)
                graphics.fillCircle(x, y, 6)
            elseif shape[i] then
                graphics.setColor(color)
                graphics.fillCircle(x, y, 5)
            else
                graphics.setColor(DIMMED)
                graphics.fillCircle(x, y, 2)
            end
        end
        -- the names and counts: every voice's, a voice's ring only its own
        if not focus or focus == v then
            graphics.setColor(color)
            graphics.print(cx - radius, cy - 14, VOICES[v], 2 * radius, ALIGN_CENTER)
            graphics.setColor(WHITE)
            graphics.print(cx - radius, cy + 2, format("%d/%d %s", min(param(control(v, HITS)), n),
                                                      n, noteName(param(control(v, NOTE)))),
                           2 * radius, ALIGN_CENTER)
        end
    end
end

-- the Mini: a push on any of a voice's knobs mutes it or lets it play
-- again, as its page's Mute button (pressed or pushed)
local function toggleMute(v)
    setParam(MUTE + v, param(MUTE + v) > 0 and 0 or 1)
end

local function startMini()
    for v = 1, 4 do
        local function mute()
            toggleMute(v)
        end
        for which = HITS, PROB do
            onPush(ID.knobs + control(v, which), mute)
        end
        onPush(ID.buttons + 4 * (v - 1), mute)
    end
    pageButtons(ID.buttons, ID.pages)
end

function preset.onReady()
    if startSequencer(ID.widgets, paintRings) then
        if ID.mini then
            startMini()
        end
        update()
    end
end
