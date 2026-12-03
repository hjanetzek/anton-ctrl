/*
 * hostpurity.cpp - the paint purity check (firmware src/Lua/luaPaint.h;
 * include/zynelectra.h "Paint purity"; hostapi.h).
 *
 * A binding with a side effect, called while a control's paint callback
 * runs (on the screen or in the zynelectra library's recorder), arrives
 * here: counted (in total, per API, per control and API), and reported as
 * a warning line - the first time for a control and API, with the Lua line
 * that made the call, then at most every 10 s with how many more there
 * were. Warn mode lets the call go ahead; refuse mode skips it (the binding
 * returns nothing); off counts and reports nothing.
 *
 * Firmware thread (the bindings, the control port, the library's commands);
 * built with the firmware's flags.
 */
#include "hostapi.h"
#include "Arduino.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

#include <map>
#include <stdio.h>
#include <string>
#include <tuple>
#include <utility>

void host_log(uint8_t level, const char *message);

namespace
{

int mode = HostPaintPurityWarn;

/* the warnings: the first of a control and API at once, the rest in a
 * count at most every reportIntervalMs */
constexpr uint32_t reportIntervalMs = 10000;

struct Entry {
    uint64_t count = 0;
    uint64_t unreported = 0;
    uint32_t reportedAt = 0;
    std::string where;
};

/* slot (the context's tag, 1-72), control, API */
typedef std::tuple<int, int, std::string> Key;
std::map<Key, Entry> entries;
std::map<std::string, uint64_t> byApi;
uint64_t total = 0;
/* the paints run: slot (tag), control -> paints */
std::map<std::pair<int, int>, uint64_t> painted;
uint64_t paints = 0;

const char *verdict(void)
{
    return mode == HostPaintPurityRefuse ? "refused" : "let through";
}

std::string jsonText(const std::string &text)
{
    std::string out = "\"";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += (char)c;
        } else if (c < 0x20) {
            char escaped[8];
            snprintf(escaped, sizeof escaped, "\\u%04x", c);
            out += escaped;
        } else {
            out += (char)c;
        }
    }
    return out + "\"";
}

/* the Lua line that made the call: the nearest Lua function up the stack
 * from the binding (a binding may be reached through C: the midi.*
 * functions' interface dispatch) */
std::string luaLine(lua_State *L)
{
    lua_Debug frame;
    for (int level = 1; level < 8 && lua_getstack(L, level, &frame); level++) {
        if (lua_getinfo(L, "Sl", &frame) && frame.currentline > 0) {
            return std::string(frame.short_src) + ":" + std::to_string(frame.currentline);
        }
    }
    return "";
}

} // namespace

/* the firmware's (src/Lua/luaGraphics.cpp, LuaGraphicsScope): a paint
 * callback is about to run */
void hostPaintBegins(int slot, uint16_t controlId)
{
    if (mode == HostPaintPurityOff) {
        return;
    }
    HostHeapUncounted host;
    paints++;
    painted[std::make_pair(slot, (int)controlId)]++;
}

/* the firmware's (src/Lua/luaGraphics.cpp, luaPaintImpureCall) */
bool hostPaintImpure(lua_State *L, int slot, uint16_t controlId, const char *api)
{
    if (mode == HostPaintPurityOff) {
        return true;
    }
    /* the host's memory, not the firmware's RAM model */
    HostHeapUncounted host;
    total++;
    byApi[api]++;
    Entry &entry = entries[Key(slot, controlId, api)];
    entry.count++;
    const uint32_t now = millis();
    char text[512];
    if (entry.count == 1) {
        entry.where = luaLine(L);
        entry.reportedAt = now;
        snprintf(text, sizeof text, "paint purity: slot %d control %d paint calls %s%s%s (%s)",
                 slot - 1, controlId, api, entry.where.empty() ? "" : " at ",
                 entry.where.c_str(), verdict());
        host_log(1, text);
    } else {
        entry.unreported++;
        if (now - entry.reportedAt >= reportIntervalMs) {
            snprintf(text, sizeof text,
                     "paint purity: slot %d control %d paint calls %s: %llu more in %u s (%s)",
                     slot - 1, controlId, api, (unsigned long long)entry.unreported,
                     (unsigned)((now - entry.reportedAt + 500) / 1000), verdict());
            host_log(1, text);
            entry.reportedAt = now;
            entry.unreported = 0;
        }
    }
    return mode != HostPaintPurityRefuse;
}

void hostSetPaintPurity(int newMode)
{
    mode = newMode < HostPaintPurityOff
               ? HostPaintPurityOff
               : (newMode > HostPaintPurityRefuse ? HostPaintPurityRefuse : newMode);
}

int hostPaintPurity(void)
{
    return mode;
}

std::string hostPaintPurityJson(void)
{
    HostHeapUncounted host;
    std::string out = "{\"mode\":";
    out += jsonText(mode == HostPaintPurityOff ? "off"
                                               : (mode == HostPaintPurityRefuse ? "refuse" : "warn"));
    out += ",\"total\":" + std::to_string(total) + ",\"byApi\":{";
    bool first = true;
    for (const auto &api : byApi) {
        out += (first ? "" : ",") + jsonText(api.first) + ":" + std::to_string(api.second);
        first = false;
    }
    out += "},\"byControl\":[";
    first = true;
    for (const auto &entry : entries) {
        out += first ? "{" : ",{";
        first = false;
        out += "\"slot\":" + std::to_string(std::get<0>(entry.first) - 1)
               + ",\"control\":" + std::to_string(std::get<1>(entry.first))
               + ",\"api\":" + jsonText(std::get<2>(entry.first))
               + ",\"count\":" + std::to_string(entry.second.count)
               + ",\"where\":" + jsonText(entry.second.where) + "}";
    }
    out += "],\"paints\":" + std::to_string(paints) + ",\"painted\":[";
    first = true;
    for (const auto &entry : painted) {
        out += first ? "{" : ",{";
        first = false;
        out += "\"slot\":" + std::to_string(entry.first.first - 1)
               + ",\"control\":" + std::to_string(entry.first.second)
               + ",\"paints\":" + std::to_string(entry.second) + "}";
    }
    return out + "]}";
}
