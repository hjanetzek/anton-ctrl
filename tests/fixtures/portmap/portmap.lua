-- the port map fixture (tests/anton_test.py test_port_map, API 10,
-- docs/port-map-plan.md): a device on port 2 (the default map's port), and
--
-- - CC: its device's CC 7, sent on port 2 of every interface at once
--   (midi2, usbdev2, usbhost2);
-- - PORT, DEST: lists on overlays in the unit's port vocabulary ("Port 1",
--   "Port 2", "Off"; "USB DEV 1", "midi io 2", "CTRL", "USB HOST 1",
--   "ALL PORT 1", "OFF"), relabelled from the map; MIXED: "Port 1" beside
--   "Legato", which is not the unit's vocabulary and keeps its labels;
-- - PROBE: prints what midi.portName and midi.portRoute (Anton extensions)
--   say for every interface and port, one line an interface ("PORTS
--   MIDI_IO 0=label/route|1=...|2=...");
-- - SENDS: a control change on each of the six outputs by name (CC 20
--   MIDI_IO 1, 21 USB_DEV 1, 22 USB_HOST 1, 23 MIDI_IO 2, 24 USB_DEV 2,
--   25 USB_HOST 2), the value as the CC's.

local INTERFACES = { { MIDI_IO, "MIDI_IO" }, { USB_DEV, "USB_DEV" }, { USB_HOST, "USB_HOST" },
                     { ALL_INTERFACES, "ALL" } }

function probe(valueObject, value)
    if not midi.portName then
        print("PORTS none")
        return
    end
    for _, interface in ipairs(INTERFACES) do
        local parts = {}
        for port = 0, 2 do
            parts[#parts + 1] = port .. "=" .. tostring(midi.portName(interface[1], port)) .. "/"
                                .. tostring(midi.portRoute(interface[1], port))
        end
        print("PORTS " .. interface[2] .. " " .. table.concat(parts, "|"))
    end
end

local SENDS = { { MIDI_IO, PORT_1, 20 }, { USB_DEV, PORT_1, 21 }, { USB_HOST, PORT_1, 22 },
                { MIDI_IO, PORT_2, 23 }, { USB_DEV, PORT_2, 24 }, { USB_HOST, PORT_2, 25 } }

function sendAll(valueObject, value)
    for _, send in ipairs(SENDS) do
        midi.sendControlChange(send[1], send[2], 1, send[3], math.floor(value))
    end
end
