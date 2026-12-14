-- tests/anton_test.py (test_page_switches): switch callbacks on controls of
-- two pages on the same knob (SW1 on page 1, SW2 on page 2, both pot 2), for
-- anton_switch_control and anton_switch_pot; and a script that switches its
-- own pages, every way a script can, one per value of CMD (control 1, a
-- virtual value; CMD2 on page 2 the same): tens the way, units the page.
local function onSwitch(control, event)
  print(string.format("ps switch %d type %d id %d value %s page %d", control:getId(),
                      event.type, event.id, tostring(event.valueId),
                      pages.getActive():getId()))
end

function onCmd(valueObject, value)
  local way, page = math.floor(value / 10), value % 10
  if way == 1 then
    pages.display(page)
  elseif way == 2 then
    commands.run("switchPage", page)
  elseif way == 3 then
    commands.run("switchPageNext")
  elseif way == 4 then
    commands.run("switchPagePrev")
  elseif way == 5 then
    schedule.after(30, function()
      pages.display(page)
      print(string.format("ps timer page %d", pages.getActive():getId()))
    end)
  elseif way == 6 then
    pages.display(page)
    pages.display(page)
  elseif way == 7 then
    pages.setActiveControlSet(2)
    pages.setActiveControlSet(1)
  elseif way == 8 then
    pages.display(pages.getActive():getId())
  elseif way == 9 then
    -- away and back at once: the page does not change
    pages.display(page)
    pages.display(1)
  end
  print(string.format("ps cmd %d page %d", value, pages.getActive():getId()))
end

function preset.onReady()
  controls.get(2):setSwitchCallback(onSwitch)
  controls.get(4):setSwitchCallback(onSwitch)
  print("pageswitch fixture ready")
end
