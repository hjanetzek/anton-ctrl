-- the controls of each layout: the mk2's one page; the Mini's two (LFO,
-- More), its buttons from 300 (Prev, Next), a push on Sync or Send CC
-- turning it on or off
local ID = layoutIds{
    mk2 = { probe = 40, scopes = { 40 }, cc = { 13 } },
    mini = { probe = 240, scopes = { 240 }, cc = { 213 }, buttons = 300, pages = 2,
             toggles = { [203] = 3, [210] = 10 } },
}
local LFOS = {
    newLfo{ name = "LFO", lane = "LFO", output = 1, color = BLUE, ccControl = ID.cc[1], ccDevice = 2,
            ids = { shape = 1, rate = 2, sync = 3, div = 4, depth = 5, offset = 6, phase = 7,
                    width = 8, retrig = 9, cc = 10, ccNum = 11, ccCh = 12 } },
}
