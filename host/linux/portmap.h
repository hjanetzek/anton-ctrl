/*
 * portmap.h - the port map as the host gives it (libanton's
 * anton_source_ports, the standalone's control port "ports"; include/anton.h
 * "The port map", docs/port-map-plan.md): the JSON read and checked, the
 * default routes. No firmware headers: the routes and labels reach the
 * firmware's side through hostSetPortMap (host/bsp/hostports.cpp).
 */
#pragma once

#include "hostapi.h"

#include <string>

/* a source's port map as the host gave it */
struct PortMap {
    bool given = false; /* else the default (defaultRoutes) */
    bool merge = false;
    int route[hostPortCount] = { HostRoutePort, HostRoutePort, HostRoutePort, HostRoutePort,
                                 HostRoutePort, HostRoutePort, HostRoutePort };
    std::string output[hostPortCount]; /* labels, "" none */
    std::string input[hostPortCount];
    /* the outputs' encodings (API 22, "encoding": MidiCycleEncoding: 0 the
     * default, 1 plain, 2 mpe, 3 ids) */
    int encoding[hostPortCount] = { 0, 0, 0, 0, 0, 0, 0 };
    /* MPE (API 24, docs/mpe-plan.md B2, B3; host/bsp/hostmpe.h's settings,
     * packed; 0 the defaults): an output's zone ("outputs".ID."mpe"), an
     * input's decoding ("inputs".ID."mpe", the board's five) */
    uint64_t mpeOut[hostPortCount] = {};
    uint64_t mpeIn[hostPortCount] = {};
};

enum PortMapResult {
    PortMapOk = 0,
    PortMapInvalid = 1, /* not JSON, an unknown key, id or "to" */
    PortMapDoubled = 2, /* two interfaces of one port to the chain, no merge */
};

/* json (NULL, "" or "null": the default, map->given false) into *map; on
 * failure *why says what is wrong and *map is undefined */
PortMapResult parsePortMap(const char *json, PortMap *map, std::string *why);

/* a label as kept: at most 10 characters (code points, never a UTF-8
 * sequence cut) and 39 bytes (an overlay item's room), control characters
 * as spaces */
std::string shortPortLabel(const std::string &text);

/* the default routes (include/anton.h "The port map"): jack_out
 * (ANTON_PORT_*: 0 PORT1, 1 PORT2, 2 CTRL, 3 DIN1, 4 DIN2; -1 merge) and the
 * ports the preset's devices use (devicePorts: bit 0 port 1, bit 1 port
 * 2; < 0 none known) */
void defaultPortRoutes(int jackOut, int devicePorts, int route[hostPortCount]);

/* an output's or an input's MPE settings as anton_stats shows them (JSON) */
std::string portMpeOutJson(uint64_t settings);
std::string portMpeInJson(uint64_t settings);
/* "plain", "mpe", "ids", or "default" (0) */
const char *portEncodingName(int encoding);
/* "chain", "port", "null" */
const char *portRouteName(int route);
/* the routes that are not their output's own port, as words ("midi2 ->
 * chain, usbdev1 -> null") */
std::string describePortRoutes(const int route[hostPortCount]);
/* the map as hostSetPortMap takes it, with these routes (pointers into
 * map's labels) */
HostPortMap hostPortMapOf(const PortMap &map, const int route[hostPortCount]);
