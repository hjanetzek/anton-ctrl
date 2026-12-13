local SCOPE = 40
local LFOS = {
    newLfo{ name = "LFO 1", lane = "LFO 1", color = BLUE, ccControl = 13, ccDevice = 2,
            ids = { shape = 1, rate = 2, sync = 3, div = 4, depth = 5, offset = 6, phase = 7,
                    width = 8, retrig = 9, cc = 10, ccNum = 11, ccCh = 12 } },
    newLfo{ name = "LFO 2", lane = "LFO 2", color = ORANGE, ccControl = 33, ccDevice = 3,
            ids = { shape = 21, rate = 22, sync = 23, div = 24, depth = 25, offset = 26,
                    phase = 27, width = 28, retrig = 29, cc = 30, ccNum = 31, ccCh = 32 } },
}
