-- Echo: each note that comes in plays at once and then again, Repeats
-- times, Time ms apart, each echo softer by Feedback. The note played at
-- once is made from the input note during its life (midi.parent(id)); each
-- echo from the input note's start (midi.parent(id, {replay = true})): a
-- host that follows parents replays the input note's modulation onto the
-- echo, shifted to the echo's start. Here, too, the input note's
-- expressions (its pressure, its pitch) are replayed onto each echo at
-- the same time after its start (midi.at: placed at their frames on a
-- timed output). Channel: the notes' channel.

local TIME, REPEATS, FEEDBACK, CHANNEL = 1, 2, 3, 4
local WIDGET = 40
local MAX_EVENTS = 16 -- the expressions kept a note (one a kind every 20 ms at most)

local notes = {}   -- by input id: {id, key, velocity, start, out, echoes = {id ...}, last = {}}
local counts = { notes = 0, echoes = 0, replayed = 0 }

local function velocityOf(velocity, k)
    return clamp(floor(velocity * (param(FEEDBACK) / 100) ^ k + 0.5), 1, 127)
end

-- everything an echo sends goes at its time by midi.at (no Lua at the
-- echo's time; at most ten seconds ahead)
local function at(t)
    midi.at(min(t, schedule.now() + 9900))
end

function midi.onNoteOn(midiInput, channel, key, velocity, id)
    if not id or not hasIds() then
        return
    end
    local now = schedule.now()
    local n = { id = id, key = key, velocity = velocity, start = now, echoes = {}, events = 0,
                last = {} }
    notes[id] = n
    counts.notes = counts.notes + 1
    -- at once, during the input note's life
    midi.parent(id)
    n.out = midi.sendNoteOn(notesPort(), param(CHANNEL), key, velocity)
    -- the echoes, from the input note's start
    midi.parent(id, { replay = true })
    for k = 1, param(REPEATS) do
        at(now + k * param(TIME))
        n.echoes[k] = midi.sendNoteOn(notesPort(), param(CHANNEL), key, velocityOf(velocity, k))
        counts.echoes = counts.echoes + 1
    end
    midi.at()
    midi.parent()
    repaintWidget()
end

function midi.onNoteOff(midiInput, channel, key, velocity, id)
    local n = id and notes[id]
    if not n then
        return
    end
    local now = schedule.now()
    midi.sendNoteOff(notesPort(), param(CHANNEL), key, 0)
    -- each echo as long as the note was
    for k = 1, #n.echoes do
        at(now + k * param(TIME))
        midi.sendNoteOff(notesPort(), param(CHANNEL), key, 0)
    end
    midi.at()
    notes[id] = nil
    repaintWidget()
end

-- an input note's expression: onto the note played at once, and replayed
-- onto each echo at the same time after its start
function midi.onNoteExpression(id, kind, value)
    local n = notes[id]
    if not n then
        return
    end
    midi.sendExpression(n.out, kind, value)
    local now = schedule.now()
    if n.events >= MAX_EVENTS or (n.last[kind] and now - n.last[kind] < 20) then
        return
    end
    n.last[kind] = now
    n.events = n.events + 1
    for k, echoId in ipairs(n.echoes) do
        at(now + k * param(TIME))
        midi.sendExpression(echoId, kind, value)
        counts.replayed = counts.replayed + 1
    end
    midi.at()
end

-- for the tests: what it did, as one line
echoState = {}

function echoState.describe()
    return format("notes=%d echoes=%d replayed=%d pending=%d", counts.notes, counts.echoes,
                  counts.replayed, midi.getPending())
end

function onParam(valueObject, value)
    repaintWidget()
end

local function paintEcho(c)
    if not hasIds() then
        needsIds(c)
        return
    end
    local w, h = frame(c, false)
    graphics.setColor(WHITE)
    graphics.print(8, 4, format("Echo  %d ms  x%d  feedback %d%%  ch %d", param(TIME),
                                param(REPEATS), param(FEEDBACK), param(CHANNEL)), w - 16,
                   ALIGN_LEFT)
    local repeats = param(REPEATS)
    local span = (repeats + 1) * param(TIME)
    for k = 0, repeats do
        local x = floor(8 + (w - 40) * k * param(TIME) / span)
        local level = (param(FEEDBACK) / 100) ^ k
        local hh = floor((h - 70) * level)
        graphics.setColor(k == 0 and GREEN or ORANGE)
        graphics.fillRect(x, h - 30 - hh, 24, hh)
    end
    graphics.setColor(DIMMED)
    graphics.print(8, h - 22, format("%d echoes, %d expressions replayed", counts.echoes,
                                     counts.replayed), w - 16, ALIGN_LEFT)
end

function preset.onReady()
    -- it plays the input's notes itself (the dry note, made from the
    -- input): the unit's router forwards none of them (Anton's midi.thru,
    -- API 25), so the next device gets each note once, not twice
    if midi.thru then
        midi.thru(false)
    end
    startWidgets({ WIDGET }, paintEcho)
end
