/*
 * portmap.cpp - the port map as the host gives it (see portmap.h).
 */
#include "portmap.h"
#include "hostmpe.h"
#include "pyjson.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

bool isNumber(const pyjson::Value &v)
{
    return v.type == pyjson::Value::Int || v.type == pyjson::Value::Float;
}

double numberOf(const pyjson::Value &v)
{
    return v.type == pyjson::Value::Int ? strtod(v.text.c_str(), nullptr) : v.number;
}

/* a number in [low, high] into *out, else *why */
bool numberIn(const pyjson::Value &v, double low, double high, const std::string &what,
              double *out, std::string *why)
{
    if (!isNumber(v) || numberOf(v) < low || numberOf(v) > high) {
        *why = what + " is a number " + pyjson::repr(pyjson::Value::integer((int64_t)low)) + ".."
               + pyjson::repr(pyjson::Value::integer((int64_t)high)) + ", not " + pyjson::repr(v);
        return false;
    }
    *out = numberOf(v);
    return true;
}

/* "outputs".ID."mpe": true / {} the defaults, or {"zone", "members",
 * "bendRange", "masterBendRange", "sendBendRange", "choke", "release"} */
bool parseMpeOut(const pyjson::Value &v, const std::string &where, uint64_t *out, std::string *why)
{
    HostMpeOutSettings s;
    if (v.type == pyjson::Value::Bool && v.boolean) {
        *out = s.pack();
        return true;
    }
    if (!v.isObject()) {
        *why = where + " is true or an object: {\"zone\": \"lower\"|\"upper\", \"members\": 1-15, "
               "\"bendRange\": 0-96, \"masterBendRange\": 0-96, \"sendBendRange\": true, "
               "\"choke\": false, \"release\": ms}";
        return false;
    }
    for (const pyjson::Member &m : v.members) {
        const std::string what = where + "." + m.first;
        double x = 0;
        if (m.first == "zone") {
            if (!m.second.isString() || (m.second.text != "lower" && m.second.text != "upper")) {
                *why = what + ": \"lower\" or \"upper\", not " + pyjson::repr(m.second);
                return false;
            }
            s.upper = m.second.text == "upper";
        } else if (m.first == "members") {
            if (!numberIn(m.second, 1, 15, what, &x, why)) {
                return false;
            }
            s.members = (uint8_t)x;
        } else if (m.first == "bendRange" || m.first == "masterBendRange") {
            if (!numberIn(m.second, 0, 96, what, &x, why)) {
                return false;
            }
            (m.first == "bendRange" ? s.memberCents : s.masterCents) = (uint16_t)lround(x * 100);
        } else if (m.first == "release") {
            if (!numberIn(m.second, 0, 60000, what, &x, why)) {
                return false;
            }
            s.releaseMs = (uint16_t)x;
        } else if (m.first == "sendBendRange" || m.first == "choke") {
            if (m.second.type != pyjson::Value::Bool) {
                *why = what + " is true or false";
                return false;
            }
            (m.first == "choke" ? s.choke : s.sendBend) = m.second.boolean;
        } else {
            *why = "unknown key " + what
                   + " (zone, members, bendRange, masterBendRange, sendBendRange, choke, release)";
            return false;
        }
    }
    *out = s.pack();
    return true;
}

/* "inputs".ID."mpe": "learn" (the default), "off", "lower", "upper",
 * "both", or {"lower": n, "upper": n, "learn": bool, "bendRange",
 * "masterBendRange"} */
bool parseMpeIn(const pyjson::Value &v, const std::string &where, uint64_t *out, std::string *why)
{
    HostMpeInSettings s;
    if (v.isString()) {
        if (v.text == "learn") {
        } else if (v.text == "off") {
            s.decode = false;
            s.learn = false;
        } else if (v.text == "lower") {
            s.lower = 15;
        } else if (v.text == "upper") {
            s.upper = 15;
        } else if (v.text == "both") {
            s.lower = s.upper = 7;
        } else {
            *why = where + ": \"learn\", \"off\", \"lower\", \"upper\", \"both\" or an object, not "
                   + pyjson::repr(v);
            return false;
        }
        *out = s.pack();
        return true;
    }
    if (!v.isObject()) {
        *why = where + " is \"learn\", \"off\", \"lower\", \"upper\", \"both\" or an object: "
               "{\"lower\": 0-15, \"upper\": 0-15, \"learn\": true, \"bendRange\": 0-96, "
               "\"masterBendRange\": 0-96}";
        return false;
    }
    for (const pyjson::Member &m : v.members) {
        const std::string what = where + "." + m.first;
        double x = 0;
        if (m.first == "lower" || m.first == "upper") {
            if (!numberIn(m.second, 0, 15, what, &x, why)) {
                return false;
            }
            (m.first == "lower" ? s.lower : s.upper) = (uint8_t)x;
        } else if (m.first == "bendRange" || m.first == "masterBendRange") {
            if (!numberIn(m.second, 0, 96, what, &x, why)) {
                return false;
            }
            (m.first == "bendRange" ? s.memberCents : s.masterCents) = (uint16_t)lround(x * 100);
        } else if (m.first == "learn") {
            if (m.second.type != pyjson::Value::Bool) {
                *why = what + " is true or false";
                return false;
            }
            s.learn = m.second.boolean;
        } else {
            *why = "unknown key " + what + " (lower, upper, learn, bendRange, masterBendRange)";
            return false;
        }
    }
    if (s.lower + s.upper > 15) {
        *why = where + ": lower and upper have at most 15 member channels together";
        return false;
    }
    *out = s.pack();
    return true;
}

} // namespace

std::string portMpeOutJson(uint64_t settings)
{
    const HostMpeOutSettings s = HostMpeOutSettings::unpack(settings);
    char text[256];
    snprintf(text, sizeof text,
             "{\"zone\":\"%s\",\"members\":%d,\"bendRange\":%g,\"masterBendRange\":%g,"
             "\"sendBendRange\":%s,\"choke\":%s,\"release\":%d}",
             s.upper ? "upper" : "lower", s.members, s.memberCents / 100.0, s.masterCents / 100.0,
             s.sendBend ? "true" : "false", s.choke ? "true" : "false", s.releaseMs);
    return text;
}

std::string portMpeInJson(uint64_t settings)
{
    const HostMpeInSettings s = HostMpeInSettings::unpack(settings);
    char text[192];
    snprintf(text, sizeof text,
             "{\"decode\":%s,\"learn\":%s,\"lower\":%d,\"upper\":%d,\"bendRange\":%g,"
             "\"masterBendRange\":%g}",
             s.decode ? "true" : "false", s.learn ? "true" : "false", s.lower, s.upper,
             s.memberCents / 100.0, s.masterCents / 100.0);
    return text;
}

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
                } else if (field.first == "mpe") {
                    const std::string where = key + "." + port.first + ".mpe";
                    if (field.second.type == pyjson::Value::Null) {
                        (outputs ? map->mpeOut : map->mpeIn)[index] = 0;
                    } else if (outputs) {
                        if (!parseMpeOut(field.second, where, &map->mpeOut[index], why)) {
                            return PortMapInvalid;
                        }
                    } else {
                        if (index >= hostMidiPorts) {
                            *why = where + ": MPE decoding on the board's inputs only (usbdev1, "
                                           "usbdev2, ctrl, midi1, midi2)";
                            return PortMapInvalid;
                        }
                        if (!parseMpeIn(field.second, where, &map->mpeIn[index], why)) {
                            return PortMapInvalid;
                        }
                    }
                } else {
                    *why = "unknown key " + key + "." + port.first + "." + field.first
                           + (outputs ? " (label, to, encoding, mpe)" : " (label, mpe)");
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
