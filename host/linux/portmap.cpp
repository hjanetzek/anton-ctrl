/*
 * portmap.cpp - the port map as the host gives it (see portmap.h).
 */
#include "portmap.h"
#include "pyjson.h"

#include <string.h>

namespace
{

int portIdIndex(const std::string &id)
{
    for (int i = 0; i < hostPortCount; i++) {
        if (id == hostPortId(i)) {
            return i;
        }
    }
    return -1;
}

} // namespace

std::string shortPortLabel(const std::string &text)
{
    std::string out;
    size_t characters = 0;
    for (size_t i = 0; i < text.size() && characters < 10;) {
        const unsigned char c = (unsigned char)text[i];
        const size_t length = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
        if (i + length > text.size() || out.size() + length > 39) {
            break;
        }
        if (c < 0x20 || c == 0x7F) {
            out += ' ';
        } else {
            out.append(text, i, length);
        }
        i += length;
        characters++;
    }
    return out;
}

PortMapResult parsePortMap(const char *json, PortMap *map, std::string *why)
{
    *map = PortMap();
    if (!json || !json[0]) {
        return PortMapOk; /* the default */
    }
    pyjson::Value root;
    std::string error;
    if (!pyjson::validUtf8(json) || !pyjson::parse(json, &root, &error)) {
        *why = "the port map is not JSON (UTF-8): " + error;
        return PortMapInvalid;
    }
    if (root.type == pyjson::Value::Null) {
        return PortMapOk;
    }
    if (!root.isObject()) {
        *why = "the port map is a JSON object: {\"outputs\": {...}, \"inputs\": {...}, "
               "\"merge\": false}";
        return PortMapInvalid;
    }
    map->given = true;
    for (const pyjson::Member &member : root.members) {
        const std::string &key = member.first;
        const pyjson::Value &value = member.second;
        if (key == "merge") {
            if (value.type != pyjson::Value::Bool) {
                *why = "\"merge\" is true or false";
                return PortMapInvalid;
            }
            map->merge = value.boolean;
            continue;
        }
        if (key != "outputs" && key != "inputs") {
            *why = "unknown key \"" + key + "\" (outputs, inputs, merge)";
            return PortMapInvalid;
        }
        if (value.type == pyjson::Value::Null) {
            continue;
        }
        if (!value.isObject()) {
            *why = "\"" + key + "\" is an object of the outputs' ids";
            return PortMapInvalid;
        }
        const bool outputs = key == "outputs";
        for (const pyjson::Member &port : value.members) {
            const int index = portIdIndex(port.first);
            if (index < 0) {
                *why = "unknown " + std::string(outputs ? "output" : "input") + " \"" + port.first
                       + "\" (midi1, midi2, usbdev1, usbdev2, usbhost1, usbhost2, ctrl)";
                return PortMapInvalid;
            }
            if (port.second.type == pyjson::Value::Null) {
                continue;
            }
            if (!port.second.isObject()) {
                *why = key + "." + port.first + " is an object: {\"label\": ..."
                       + (outputs ? ", \"to\": ...}" : "}");
                return PortMapInvalid;
            }
            for (const pyjson::Member &field : port.second.members) {
                if (field.first == "label") {
                    if (field.second.type == pyjson::Value::Null) {
                        continue;
                    }
                    if (!field.second.isString() || !pyjson::encodableUtf8(field.second.text)) {
                        *why = key + "." + port.first + ".label is a string";
                        return PortMapInvalid;
                    }
                    (outputs ? map->output : map->input)[index] = shortPortLabel(field.second.text);
                } else if (field.first == "to" && outputs) {
                    const pyjson::Value &to = field.second;
                    if (to.type == pyjson::Value::Null) {
                        map->route[index] = HostRouteOff;
                    } else if (to.isString() && to.text == "chain") {
                        map->route[index] = HostRouteChain;
                    } else if (to.isString()
                               && (to.text == "port" || to.text == "port:" + port.first)) {
                        map->route[index] = HostRoutePort;
                    } else {
                        *why = "outputs." + port.first + ".to: \"chain\", \"port\" or null, not "
                               + pyjson::repr(to);
                        return PortMapInvalid;
                    }
                } else if (field.first == "encoding" && outputs) {
                    const pyjson::Value &e = field.second;
                    if (e.type == pyjson::Value::Null) {
                        map->encoding[index] = 0;
                    } else if (e.isString() && e.text == "plain") {
                        map->encoding[index] = 1;
                    } else if (e.isString() && e.text == "mpe") {
                        map->encoding[index] = 2;
                    } else if (e.isString() && e.text == "ids") {
                        map->encoding[index] = 3;
                    } else {
                        *why = "outputs." + port.first + ".encoding: \"plain\", \"mpe\", "
                               "\"ids\" or null, not " + pyjson::repr(e);
                        return PortMapInvalid;
                    }
                } else {
                    *why = "unknown key " + key + "." + port.first + "." + field.first
                           + (outputs ? " (label, to, encoding)" : " (label)");
                    return PortMapInvalid;
                }
            }
        }
    }
    /* a preset device sends on every interface of its port at once: two
     * interfaces of one port to the chain would play its notes twice */
    if (!map->merge) {
        for (int port = 0; port < 2; port++) {
            const int family[3] = { 3 + port, port, 5 + port };
            std::string both;
            int chained = 0;
            for (int index : family) {
                if (map->route[index] == HostRouteChain) {
                    both += (chained++ ? " and " : "") + std::string(hostPortId(index));
                }
            }
            if (chained > 1) {
                *why = both + " both to the chain: a preset's device sends on every interface "
                       "of its port at once, so the chain would hear its messages twice; "
                       "\"merge\": true for a preset that addresses the interfaces one by one";
                return PortMapDoubled;
            }
        }
    }
    return PortMapOk;
}

void defaultPortRoutes(int jackOut, int devicePorts, int route[hostPortCount])
{
    for (int i = 0; i < hostPortCount; i++) {
        route[i] = HostRoutePort;
    }
    if (jackOut == -1) {
        /* M3's merge: Port 1, Port 2, MIDI 1 and MIDI 2 */
        route[0] = route[1] = route[3] = route[4] = HostRouteChain;
        return;
    }
    if (jackOut == 2 || jackOut < 0 || jackOut > 4) {
        route[2] = HostRouteChain;
        return;
    }
    /* jack_out's interface family on the devices' one port, else jack_out's
     * own port */
    const int family = jackOut >= 3 ? 3 : 0;
    const int ports = devicePorts < 0 ? 0 : (devicePorts & 3);
    if (ports == 1 || ports == 2) {
        route[family + ports - 1] = HostRouteChain;
    } else {
        route[jackOut] = HostRouteChain;
    }
}

const char *portEncodingName(int encoding)
{
    switch (encoding) {
        case 1:
            return "plain";
        case 2:
            return "mpe";
        case 3:
            return "ids";
        default:
            return "default";
    }
}

const char *portRouteName(int route)
{
    return route == HostRouteChain ? "chain" : route == HostRoutePort ? "port" : "null";
}

std::string describePortRoutes(const int route[hostPortCount])
{
    std::string out;
    for (int i = 0; i < hostPortCount; i++) {
        if (route[i] != HostRoutePort) {
            out += (out.empty() ? "" : ", ") + std::string(hostPortId(i)) + " -> "
                   + portRouteName(route[i]);
        }
    }
    return out.empty() ? "every output to its own port" : out;
}

HostPortMap hostPortMapOf(const PortMap &map, const int route[hostPortCount])
{
    HostPortMap out;
    for (int i = 0; i < hostPortCount; i++) {
        out.route[i] = route[i];
        out.output[i] = map.output[i].c_str();
        out.input[i] = map.input[i].c_str();
    }
    return out;
}
