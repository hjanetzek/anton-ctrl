-- the controls of each layout: the mk2's one page; the Mini's four (LFO 1,
-- LFO 1 More, LFO 2, LFO 2 More: a scope on each LFO's first), its buttons
-- from 300 (Prev, Next), a push on Sync or Send CC turning it on or off
local ID = layoutIds{
    mk2 = { probe = 40, scopes = { 40 }, cc = { 13, 33 } },
    mini = { probe = 240, scopes = { 240, 241 }, cc = { 213, 233 }, buttons = 300, pages = 4,
             toggles = { [203] = 3, [210] = 10, [223] = 23, [230] = 30 } },
}
local LFOS = {
    newLfo{ name = "LFO 1", lane = "LFO 1", output = 1, color = BLUE, ccControl = ID.cc[1], ccDevice = 2,
            ids = { shape = 1, rate = 2, sync = 3, div = 4, depth = 5, offset = 6, phase = 7,
                    width = 8, retrig = 9, cc = 10, ccNum = 11, ccCh = 12 } },
    newLfo{ name = "LFO 2", lane = "LFO 2", output = 2, color = ORANGE, ccControl = ID.cc[2], ccDevice = 3,
            ids = { shape = 21, rate = 22, sync = 23, div = 24, depth = 25, offset = 26,
                    phase = 27, width = 28, retrig = 29, cc = 30, ccNum = 31, ccCh = 32 } },
}
