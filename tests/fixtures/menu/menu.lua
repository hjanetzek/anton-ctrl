-- tests/presetmenu.sim: two user functions (blue in the preset menu)
preset.userFunctions = {
    pot1 = { name = "HELLO", call = function() print("hello called") end },
    pot3 = { name = "WORLD", call = function() print("world called") end },
}
