-- The note patterns' test fixture (tests/patterns.sim, tests/pattern_test.py;
-- docs/patterns.md).
--
--   1 CMD     virtual   command(): the library tests' scenarios, each
--                       prints what it did ("PAT ...")
--   2 CUTOFF  CC 74     a parameter (not used by the patterns)
--   3 FUZZ    virtual   fuzz(): the api fuzz target's pattern calls
--   4 OTHER   page 2    a page to switch to
--
-- Devices: 1 SYNTH (port 1, channel 1), 2 DRUMS (port 1, channel 10).
-- Page changes are reported ("PAT onChange NEW OLD", "PAT onPageChange NEW
-- OLD"), on screen or in the background.

function near(a, b, eps)
    return math.abs(a - b) <= (eps or 1e-4)
end

-- the note log since the last call: its ons and offs, and the notes on
-- (an on without its off) counting every call so far
balance = {}
function drain()
    local log = modulation.noteLog()
    local ons, offs = 0, 0
    for _, e in ipairs(log) do
        local key = e.channel * 128 + e.note
        if e.velocity > 0 then
            ons = ons + 1
            balance[key] = (balance[key] or 0) + 1
        else
            offs = offs + 1
            balance[key] = (balance[key] or 0) - 1
        end
    end
    local hanging = 0
    for _, n in pairs(balance) do
        if n ~= 0 then hanging = hanging + 1 end
    end
    return log, ons, offs, hanging
end

-- the ons of a log as "note@step" in order
function onsOf(log)
    local out = {}
    for _, e in ipairs(log) do
        if e.velocity > 0 then out[#out + 1] = e.note .. "@" .. e.step end
    end
    return table.concat(out, " ")
end

-- a pattern's steps as x and . (active or not)
function shape(steps)
    local out = {}
    for i, s in ipairs(steps) do
        out[i] = (s and (type(s) ~= "table" or s.active ~= false)) and "x" or "."
    end
    return table.concat(out)
end

function pages.onChange(new, old)
    print(string.format("PAT onChange %d %d", new, old))
end

function events.onPageChange(new, old)
    print(string.format("PAT onPageChange %d %d", new, old))
end

-- paint purity: CUTOFF's paint makes a pattern and edits one when asked
local paintMakes = false
local painted = nil
local function cutoffPaint(c)
    graphics.setColor(WHITE)
    graphics.print(4, 4, "PATTERN", 138, LEFT, REGULAR, SMALL)
    if paintMakes then
        painted = modulation.pattern{ steps = 4 }
        local edited = pats.main and pats.main:set{ step = 1, note = 30 }
        print("PAT painted made=" .. tostring(painted ~= nil) .. " edited=" .. tostring(edited))
    end
end

-- the library tests' scenarios (tests/pattern_test.py)
pats = {}

function command(valueObject, value)
    if value == 0 then
        return
    end
    if value == 1 then
        -- a 16-step pattern of sixteenths, every step a note (60 + step),
        -- gate a half
        local steps = {}
        for i = 1, 16 do steps[i] = { note = 59 + i, velocity = 100, gate = 0.5 } end
        pats.main = modulation.pattern{ steps = steps, division = "1/16", device = 1 }
        print("PAT made main")
    elseif value == 2 then
        pats.main:stop()
        print("PAT stopped main")
    elseif value == 3 then
        pats.main:start()
        print("PAT started main")
    elseif value == 4 then
        print("PAT removed " .. modulation.stopAll())
    elseif value == 5 then
        pats.main:set{ mute = true }
        print("PAT muted main")
    elseif value == 6 then
        pats.main:set{ mute = false }
        print("PAT unmuted main")
    elseif value == 7 then
        -- long notes (tied all through), to be cut
        pats.main:fill({ { note = 72, tie = true }, { note = 72, tie = true }, { note = 72, tie = true }, { note = 72, tie = true } })
        print("PAT tied main")
    elseif value == 8 then
        pats.main:clear()
        print("PAT cleared main")
    elseif value == 10 then
        -- a drum pattern on channel 10: E(3, 8) kick, E(5, 16) hat
        pats.kick = modulation.pattern{ steps = modulation.euclid{ hits = 3, steps = 8 }, division = "1/16", note = 36, device = 2 }
        pats.hat = modulation.pattern{ steps = modulation.euclid{ hits = 5, steps = 16, rotate = 1 }, division = "1/16", note = 42, device = 2 }
        print("PAT made drums")
    elseif value == 11 then
        -- swing and triplets: eighth triplets, swung sixteenths
        pats.trip = modulation.pattern{ steps = { 48, 50, 52 }, division = "1/8T", device = 1, gate = 0.25 }
        pats.swing = modulation.pattern{ steps = { 55, 57, 59, 60 }, division = "1/16", swing = 0.5, channel = 2, gate = 0.25 }
        print("PAT made grid")
    elseif value == 12 then
        local s = modulation.stats()
        print(string.format("PAT stats patterns %d sounding %d notes %d offs %d late %d timed %d", s.patterns, s.sounding, s.notes, s.noteOffs, s.lateUs, s.timedNotes))
    elseif value == 13 then
        -- the dotted quarter and the probability / ratchet / micro timing pattern
        pats.dot = modulation.pattern{ steps = { 40 }, division = "1/4.", device = 1, gate = 0.5, channel = 3 }
        pats.feat = modulation.pattern{ steps = {
            { note = 64, ratchet = 3, gate = 0.5 },
            { note = 65, offset = 0.25 },
            { note = 66, probability = 0.5 },
            { note = 67, offset = -0.25 } }, division = "1/8", channel = 4, seed = 7 }
        print("PAT made features")
    elseif value == 14 then
        pages.display(2)
        print("PAT page 2")
    elseif value == 15 then
        pages.display(1)
        print("PAT page 1")
    elseif value == 20 then
        paintMakes = true
        painted = nil
        controls.get(2):repaint()
    elseif value == 21 then
        paintMakes = false
        print("PAT made=" .. tostring(painted ~= nil) .. " step1=" .. tostring(pats.main and pats.main:get(1).note))
        if painted then painted:remove() end
        painted = nil
    elseif value == 22 then
        -- a note sounding on (tied to itself), for the teardown's offs
        pats.held = modulation.pattern{ steps = { { note = 80, tie = true } }, division = "1/16", device = 1 }
        print("PAT made held")
    elseif value == 23 then
        pats.held:stop()
        print("PAT stopped held")
    elseif value == 24 then
        pats.held:set{ mute = true }
        print("PAT muted held")
    elseif value == 25 then
        pats.held:remove()
        print("PAT removed held")
    elseif value == 26 then
        -- the steps (since the transport's beat 0, from 0) note 66 of the
        -- features pattern plays on, by p:render, for its seed
        local ks = {}
        for _, e in ipairs(pats.feat:render(0, 256)) do
            if e.note == 66 and e.velocity > 0 then
                ks[#ks + 1] = string.format("%d", math.floor(e.beat / 0.5 + 0.5))
            end
        end
        print("PAT prob66 " .. table.concat(ks, ","))
    elseif value == 27 then
        -- the note log's first note ons: when each went, its time
        local log = modulation.noteLog()
        local n = 0
        for _, e in ipairs(log) do
            if e.velocity > 0 and n < 6 then
                n = n + 1
                print(string.format("PAT sent %d t %.3f at %.3f timed %s", e.note, e.t, e.at, tostring(e.timed)))
            end
        end
    end
end

-- the api fuzz target: the bits of value pick a call and its options; every
-- call in pcall (errors are fine, crashes are not)
fuzzed = {}
function fuzz(valueObject, value)
    local pick = value % 8
    local n = math.floor(value / 8)
    local function opt(k) return ((n >> k) & 1) == 1 end
    local ok, err = pcall(function()
        if pick == 0 then
            fuzzed[#fuzzed % 4 + 1] = modulation.pattern{ steps = (n % 70), division = opt(3) and "1/8T" or "1/16", swing = opt(4) and 0.6 or 0, mute = opt(5) }
        elseif pick == 1 and fuzzed[1] then
            fuzzed[1]:set{ step = (n % 70), note = n % 140, ratchet = (n % 5), probability = opt(2) and 0.3 or 1, tie = opt(3), offset = opt(4) and -0.5 or 0.5 }
        elseif pick == 2 and fuzzed[1] then
            fuzzed[1]:fill(modulation.euclid{ hits = n % 20, steps = (n % 64) + 1, rotate = n % 7 })
        elseif pick == 3 and fuzzed[1] then
            fuzzed[1]:fill(modulation.arp{ mode = ({ "up", "down", "updown", "random", "order", "x" })[n % 6 + 1], octaves = n % 5 })
        elseif pick == 4 and fuzzed[1] then
            if opt(0) then fuzzed[1]:stop() else fuzzed[1]:start() end
        elseif pick == 5 and fuzzed[1] then
            fuzzed[1]:remove()
        elseif pick == 6 then
            modulation.random{ steps = n % 70, density = (n % 11) / 10, seed = n, notes = { 60, 64, 67 } }
        elseif pick == 7 and fuzzed[1] then
            fuzzed[1]:set{ division = ({ "1/1", "1/32", "1/4.", 0.1, "x" })[n % 5 + 1], transpose = n % 100 - 50, channel = n % 17 }
        end
    end)
    return ok, err
end

function preset.onReady()
    controls.get(2):setPaintCallback(cutoffPaint)
    events.subscribe(PAGES)
    print("pattern fixture ready")
end
