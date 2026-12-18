-- the controls of each layout: the mk2's one page; the Mini's two (Random,
-- More), its buttons from 300 (Prev, Next), a push on Sync or Send CC
-- turning it on or off
local ID = layoutIds{
    mk2 = { probe = 40, scopes = { 40 }, cc = { 13 } },
    mini = { probe = 240, scopes = { 240 }, cc = { 213 }, buttons = 300, pages = 2,
             toggles = { [202] = 2, [210] = 10 } },
}
local LFOS = {
    newLfo{ name = "Random", lane = "Random", output = 1, color = RED, ccControl = ID.cc[1], ccDevice = 2,
            shape = "random",
            ids = { rate = 1, sync = 2, div = 3, smooth = 4, depth = 5, offset = 6, seed = 7,
                    retrig = 8, cc = 10, ccNum = 11, ccCh = 12 } },
}
