-- the gallery's faders (tools/make_gallery.py)
function formatHz(valueObject, value)
    return string.format("%d.%d Hz", value // 10, value % 10)
end

function preset.onReady()
    controls.get(27):setOverride("OVERRIDDEN")
end
