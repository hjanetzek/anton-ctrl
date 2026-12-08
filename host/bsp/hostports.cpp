/*
 * hostports.cpp - the port map of each preset context, as the firmware
 * sees it (hostapi.h "the port map"; libanton's anton_source_ports,
 * docs/port-map-plan.md P2).
 *
 * The library decides where each output goes (its JACK client: the
 * chain's midi_out, the output's own port, nowhere) and hands the result
 * here with the labels the host gave: the firmware's side then shows them
 *   - in Lua: midi.portName(interface, port), midi.portRoute(interface,
 *     port) (luaMidi.cpp, ANTON_HOST);
 *   - in the overlays in the unit's vocabulary: an overlay whose items are
 *     exactly port names ("Port 1"/"Port 2", "USB DEV 1", "MIDI IO 2",
 *     "MIDI 1", "USB HOST 1", "CTRL"; case and spaces aside), with "Off",
 *     "None", "All", "Any", "ALL PORT 1" and the like beside them (left as
 *     they are), shows the map's labels: ListDataItem::getLabel asks
 *     hostListLabelOverride for each item's record (its handle in the
 *     display's string store, which is never reused: VramStore hands out
 *     handles upwards and nothing resets it while the host runs). The
 *     items' own records are not touched, so values, the preset file, the
 *     state and a later relabelling see the preset's own labels;
 *   - in the firmware's own windows (the USB host ports, the status bar):
 *     the labels of the context on screen (hostScreenPortLabel).
 * "Port N" (the device ports, every interface at once) gets the label of
 * port N's output that goes to the chain (MIDI IO, then USB DEV, then USB
 * HOST), else MIDI IO N's; an item whose output has no label keeps its own.
 *
 * Firmware thread only: the library's commands, the firmware's paints and
 * Lua.
 */
#include "hostapi.h"
#include "Model/PresetContexts.h"
#include "Model/Preset.h"
#include "Delegates/MainDelegate.h"
#include "App.h"
#include "Lua/luaContext.h"

#include <ctype.h>
#include <string.h>
#include <string>
#include <unordered_map>

namespace
{

const char *const ids[hostPortCount] = { "usbdev1", "usbdev2", "ctrl", "midi1",
                                         "midi2",   "usbhost1", "usbhost2" };
const char *const unitNames[hostPortCount] = { "USB DEV 1", "USB DEV 2", "CTRL",      "MIDI IO 1",
                                               "MIDI IO 2", "USB HOST 1", "USB HOST 2" };

struct ContextMap {
    bool labelled = false; /* any label given */
    int route[hostPortCount] = { HostRoutePort, HostRoutePort, HostRoutePort, HostRoutePort,
                                 HostRoutePort, HostRoutePort, HostRoutePort };
    std::string output[hostPortCount];
    std::string input[hostPortCount];
};
ContextMap maps[73];

struct Override {
    uint8_t tag;
    std::string label;
};
std::unordered_map<uint32_t, Override> overrides;

/* lower case, single spaces, no spaces at the ends */
std::string normalised(const char *text)
{
    std::string out;
    bool space = false;
    for (const char *c = text; *c; c++) {
        if (isspace((unsigned char)*c)) {
            space = !out.empty();
            continue;
        }
        if (space) {
            out += ' ';
            space = false;
        }
        out += (char)tolower((unsigned char)*c);
    }
    return out;
}

/* what an item's label names: an output index 0-6, the device port 1 or 2
 * (portPort1, portPort2), an entry left as it is (other), or nothing of
 * the unit's (unknown) */
enum { other = -1, unknown = -2, portPort1 = 100, portPort2 = 101 };

int classify(const std::string &label)
{
    static const struct {
        const char *name;
        int what;
    } names[] = {
        { "port 1", portPort1 },   { "port 2", portPort2 },   { "usb dev 1", 0 },
        { "usb dev 2", 1 },        { "usb device 1", 0 },     { "usb device 2", 1 },
        { "ctrl", 2 },             { "midi io 1", 3 },        { "midi io 2", 4 },
        { "midi 1", 3 },           { "midi 2", 4 },           { "usb host 1", 5 },
        { "usb host 2", 6 },
    };
    for (const auto &name : names) {
        if (label == name.name) {
            return name.what;
        }
    }
    static const char *const others[] = { "off",         "none",        "all",
                                          "any",         "all ports",   "all port 1",
                                          "all port 2",  "any port",    "all interfaces" };
    for (const char *name : others) {
        if (label == name) {
            return other;
        }
    }
    return unknown;
}

const ContextMap *mapOf(int tag)
{
    return (tag >= 1 && tag <= 72) ? &maps[tag] : nullptr;
}

const char *given(const std::string &label)
{
    return label.empty() ? nullptr : label.c_str();
}

/* the label an item naming what shows, nullptr for its own */
const char *labelFor(const ContextMap &map, int what)
{
    if (what >= 0 && what < hostPortCount) {
        return given(map.output[what]);
    }
    if (what == portPort1 || what == portPort2) {
        const int port = what - portPort1;
        const int order[3] = { 3 + port, port, 5 + port };
        for (int index : order) {
            if (map.route[index] == HostRouteChain && !map.output[index].empty()) {
                return map.output[index].c_str();
            }
        }
        return given(map.output[3 + port]);
    }
    return nullptr;
}

PresetContext *contextOf(int tag)
{
    if (tag < 1 || tag > 72) {
        return nullptr;
    }
    PresetContext *context =
        presetContexts().find((uint8_t)((tag - 1) / 12), (uint8_t)((tag - 1) % 12));
    return (context && context->preset) ? context : nullptr;
}

} // namespace

const char *hostPortId(int index)
{
    return (index >= 0 && index < hostPortCount) ? ids[index] : "";
}

const char *hostPortUnitName(int index)
{
    return (index >= 0 && index < hostPortCount) ? unitNames[index] : "";
}

int hostPortIndex(int interface, int port)
{
    if (port == 2) {
        return interface == 1 ? 2 : -1;
    }
    if (port < 0 || port > 1) {
        return -1;
    }
    switch (interface) {
        case 0:
            return 3 + port;
        case 1:
            return port;
        case 2:
            return 5 + port;
        default:
            return -1;
    }
}

int hostPortSinkPort(int index)
{
    if (index >= 0 && index < hostMidiPorts) {
        return index;
    }
    if (index == 5 || index == 6) {
        return hostMidiHostOut1 + index - 5;
    }
    return -1;
}

int hostPortOfSinkPort(int sinkPort)
{
    if (sinkPort >= 0 && sinkPort < hostMidiPorts) {
        return sinkPort;
    }
    if (sinkPort == hostMidiHostOut1 || sinkPort == hostMidiHostOut1 + 1) {
        return 5 + sinkPort - hostMidiHostOut1;
    }
    return -1;
}

void hostSetPortMap(int tag, const HostPortMap *map)
{
    if (tag < 1 || tag > 72) {
        return;
    }
    ContextMap &entry = maps[tag];
    entry = ContextMap();
    if (map) {
        for (int i = 0; i < hostPortCount; i++) {
            entry.route[i] = map->route[i];
            entry.output[i] = map->output[i] ? map->output[i] : "";
            entry.input[i] = map->input[i] ? map->input[i] : "";
            entry.labelled = entry.labelled || !entry.output[i].empty();
        }
    }
    hostRelabelOverlays(tag);
    /* the status bar names the screen's MIDI ports */
    if (tag == hostShownSlot() && App::get()) {
        App::get()->statusBar.forceRepaint();
    }
}

const char *hostPortLabel(int tag, int index, bool output)
{
    const ContextMap *map = mapOf(tag);
    if (!map || index < 0 || index >= hostPortCount) {
        return nullptr;
    }
    return given(output ? map->output[index] : map->input[index]);
}

int hostPortRoute(int tag, int index)
{
    const ContextMap *map = mapOf(tag);
    if (!map || index < 0 || index >= hostPortCount) {
        return HostRoutePort;
    }
    return map->route[index];
}

const char *hostScreenPortLabel(int index, bool output)
{
    return hostPortLabel(hostShownSlot(), index, output);
}

/* the screen shows the context: its page drawn again with the labels */
static void repaintIfShown(PresetContext *context)
{
    if (context && context->delegate && context == &presetContexts().foreground()) {
        context->delegate->repaintPage();
    }
}

int hostRelabelOverlays(int tag)
{
    int dropped = 0;
    for (auto it = overrides.begin(); it != overrides.end();) {
        if (it->second.tag == tag) {
            it = overrides.erase(it);
            dropped++;
        } else {
            it = std::next(it);
        }
    }
    const ContextMap *map = mapOf(tag);
    PresetContext *context = contextOf(tag);
    if (!map || !map->labelled || !context) {
        if (dropped) {
            repaintIfShown(context);
        }
        return 0;
    }
    int relabelled = 0;
    for (auto &entry : context->preset->overlays) {
        const Overlay &overlay = entry.second;
        const uint16_t count = overlay.getNumItems();
        if (count == 0 || count > 32) {
            continue;
        }
        int what[32];
        bool fits = true;
        bool named = false;
        for (uint16_t i = 0; i < count && fits; i++) {
            const ListDataItem item = overlay.getByIndex(i);
            what[i] = item.isLabelEmpty() ? unknown : classify(normalised(item.getStoredLabel()));
            fits = what[i] != unknown;
            named = named || what[i] >= 0;
        }
        if (!fits || !named) {
            continue;
        }
        for (uint16_t i = 0; i < count; i++) {
            const ListDataItem item = overlay.getByIndex(i);
            const char *label = labelFor(*map, what[i]);
            if (label && item.getAddress() != VramStore::invalidHandle) {
                overrides[item.getAddress()] = Override{ (uint8_t)tag, label };
                relabelled++;
            }
        }
    }
    if (relabelled || dropped) {
        repaintIfShown(context);
    }
    return relabelled;
}

const char *hostListLabelOverride(uint32_t handle)
{
    if (overrides.empty()) {
        return nullptr;
    }
    auto found = overrides.find(handle);
    return found == overrides.end() ? nullptr : found->second.label.c_str();
}

int hostPresetDevicePorts(int slot)
{
    PresetContext *context = contextOf(slot);
    if (!context || !context->preset->isValid()) {
        return -1;
    }
    int ports = 0;
    for (const auto &entry : context->preset->devices) {
        const Device &device = entry.second;
        if (device.isValid() && device.getPort() <= 2) {
            ports |= 1 << device.getPort();
        }
    }
    return ports;
}
