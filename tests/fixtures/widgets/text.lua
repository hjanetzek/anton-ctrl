-- text beyond ASCII in a widget (tests/widget_test.py, tests/zynelectra_test.py;
-- docs/electra-display-list.md "Text"): the unit's fonts have the glyphs
-- 0x20-0x7E; any other byte - each byte of a UTF-8 sequence, a control
-- character, DEL - is drawn as the space (TextAtlas::glyphIndex): no ink,
-- a space's advance.
--   1 UTF8   "Aé€B", "x\127y\1z" and "ÜBER" left, centred and right
--   2 ASCII  the same with a space for every such byte: the picture the
--            unit draws for UTF8, which both replayers must draw too

local utf8Lines = { "A\195\169\226\130\172B", "x\127y\1z", "\195\156BER" }

local function spaced(text)
    return (text:gsub("[^\32-\126]", " "))
end

local function lines(texts)
    return function(c)
        graphics.setColor(WHITE)
        graphics.print(4, 4, texts[1], 138, LEFT, REGULAR, MEDIUM)
        graphics.print(4, 34, texts[2], 138, CENTER, BOLD, SMALL)
        graphics.print(4, 60, texts[3], 138, RIGHT, REGULAR, MEDIUM)
    end
end

function preset.onReady()
    controls.get(1):setPaintCallback(lines(utf8Lines))
    controls.get(2):setPaintCallback(lines({ spaced(utf8Lines[1]), spaced(utf8Lines[2]),
                                             spaced(utf8Lines[3]) }))
end
