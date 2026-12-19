-- tests/fixtures/locale: numbers with a decimal point, for tests/locale_test.py
-- (the library formats and parses numbers in the C locale, whatever the
-- host process's LC_NUMERIC is).
--
--   1 HALF   value / 10 through tostring (5: "0.5"); its function persists
--            {tenth = value / 10} (persistJson, json.encode)
--   2 GAIN   value / 100 through string.format("%.2f") (25: "0.25"; the
--            preset's numbers fractional: defaultValue 25.4, max 100.0)
--   3 DB     (value - 64) / 2 through .. ("-0.5 dB" at 63)
--
-- At the load it prints one line "locale ..." of Lua's own conversions, one
-- "locale roundtrip ..." of numbers to text and back (true each), and
-- one "locale recalled ..." of the persisted data, if any.

function fmtTenth(valueObject, value)
    return tostring(value / 10)
end

function fmtHundredth(valueObject, value)
    return string.format("%.2f", value / 100)
end

function fmtDb(valueObject, value)
    return ((value - 64) / 2) .. " dB"
end

function onTenth(valueObject, value)
    persistJson(json.encode({ tenth = value / 10 }))
end

print("locale tostring " .. tostring(0.5) .. " format " .. string.format("%.3f", 1.25)
      .. " concat " .. (0.25 .. "") .. " tonumber " .. tostring(tonumber("0.75"))
      .. " literal " .. tostring(1.5 + 1) .. " decode " .. tostring(json.decode("[0.125]")[1])
      .. " encode " .. json.encode({ 0.375 }))

print("locale roundtrip " .. tostring(tonumber(tostring(0.5)) == 0.5)
      .. " " .. tostring(tonumber("0.5") == 0.5) .. " " .. tostring(0.5 == 1 / 2)
      .. " " .. tostring(tonumber(string.format("%.3f", 0.125)) == 0.125)
      .. " " .. tostring(tonumber("0x1.8p1") == 3) .. " " .. tostring(tonumber("0,5") == nil)
      .. " " .. tostring("B" < "a") .. " " .. string.format("%e %g %a", 1.5, 0.25, 1.5))

local text = recallJson()
if text then
    print("locale recalled " .. tostring(json.decode(text).tenth))
end
