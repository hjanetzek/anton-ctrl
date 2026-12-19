/*
 * state.cpp - "state get" and "state set" (see state.h).
 *
 * The document (format "electra-state", version 1):
 *
 *   { "format": "electra-state", "version": 1,
 *     "foreground": 2,                  the slot on screen (1-72), 0: none
 *     "presets": [                      every preset in memory, in slot order
 *       { "slot": 2, "bank": 1, "bankSlot": 2, "name": "Send LFO",
 *         "foreground": true, "pinned": true, "suspended": false,
 *         "epr": { ... },               ctrlv2/pNNN.epr, the preset
 *         "lua": "..." | null,          ctrlv2/pNNN.lua, its script
 *         "data": "..." | null,         ctrlv2/pNNN.json, what persist() and
 *                                       persistJson() wrote (as text)
 *         "performance": { ... } | null, ctrlv2/pNNN.prf
 *         "values": { "version": 1, "projectId": "...",
 *                     "parameters": [ { "deviceId", "messageType",
 *                       "parameterNumber", "midiValue" }, ... ] } | null
 *       } ] }
 *
 * "values" is the parameter map's own state format (ParameterMap::save, what
 * keepPresetState keeps; 02 41's content without the controls). A file that
 * is not a JSON object is given as a string instead of an object.
 *
 * The restore (presetfiles.cpp writes the files, as tools/state_tool.py
 * restore does; then here):
 *   1. every pinned preset unpinned; the state's slots replaced (a context of
 *      one in the background ends); each slot's values to be recalled at its
 *      next load (hostRequestMapRestore: after the preset's initial values,
 *      before its script runs, as a kept state is recalled);
 *   2. the foreground slot switched to (09 08; the same slot is loaded
 *      again);
 *   3. once it has run its onReady: its values set again (as if they came
 *      in: the values' functions run; for a script that sets its values in
 *      onReady, as Euclidean does), the pinned ones loaded (pin), the
 *      foreground pinned if it was;
 *   4. once they have run theirs: their values set again, and after the
 *      maps' next pass, done. The ones that were suspended get
 *      their files and values back, and come up with them when they are
 *      next shown.
 */
#include "state.h"
#include "hostapi.h"
#include "hostnumber.h"
#include "midi.h"
#include "presetfiles.h"

#include <errno.h>
#include <fstream>
#include <sstream>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <vector>

namespace
{

uint64_t monotonicMillis(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

bool readFile(const std::string &path, std::string *text)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    *text = buffer.str();
    return true;
}

std::string jsonString(const std::string &text)
{
    std::string out = "\"";
    for (unsigned char c : text) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    char hex[8];
                    snprintf(hex, sizeof hex, "\\u%04x", c);
                    out += hex;
                } else {
                    out += (char)c;
                }
        }
    }
    return out + "\"";
}

/* a file's text as a JSON value: itself when it looks like a JSON object
 * (the firmware and the tools wrote it), a string otherwise, null when
 * there is no file */
std::string jsonObjectOrString(const std::string &path)
{
    std::string text;
    if (!readFile(path, &text)) {
        return "null";
    }
    size_t first = text.find_first_not_of(" \t\r\n");
    size_t last = text.find_last_not_of(" \t\r\n");
    if (first != std::string::npos && text[first] == '{' && text[last] == '}'
        && text.find('\0') == std::string::npos) {
        return text.substr(first, last - first + 1);
    }
    return jsonString(text);
}

std::string jsonStringOrNull(const std::string &path)
{
    std::string text;
    return readFile(path, &text) ? jsonString(text) : "null";
}

struct ContextLine {
    int slot = 0;
    int bank = 0;
    int bankSlot = 0;
    bool foreground = false;
    bool pinned = false;
    bool suspended = false;
    std::string name;
};

/* hostDescribeContexts: "context BANK SLOT [foreground] [pinned]
 * [suspended] NAME" a line each */
std::vector<ContextLine> contextsInMemory(void)
{
    std::vector<ContextLine> found;
    std::istringstream lines(hostDescribeContexts());
    std::string line;
    while (std::getline(lines, line)) {
        ContextLine c;
        int consumed = 0;
        if (sscanf(line.c_str(), "context %d %d %n", &c.bank, &c.bankSlot, &consumed) < 2) {
            continue;
        }
        std::string rest = line.substr((size_t)consumed);
        for (;;) {
            if (rest.compare(0, 11, "foreground ") == 0 || rest == "foreground") {
                c.foreground = true;
                rest.erase(0, rest.size() > 10 ? 11 : 10);
            } else if (rest.compare(0, 7, "pinned ") == 0 || rest == "pinned") {
                c.pinned = true;
                rest.erase(0, rest.size() > 6 ? 7 : 6);
            } else if (rest.compare(0, 10, "suspended ") == 0 || rest == "suspended") {
                c.suspended = true;
                rest.erase(0, rest.size() > 9 ? 10 : 9);
            } else {
                break;
            }
        }
        c.name = rest;
        c.slot = (c.bank - 1) * 12 + c.bankSlot;
        found.push_back(c);
    }
    return found;
}

std::string slotFile(int slot, const char *extension)
{
    char name[64];
    snprintf(name, sizeof name, "ctrlv2/p%03d.%s", slot - 1, extension);
    return name;
}

/* ctrlv2/host: the host's own files on the card */
std::string hostDirectory(void)
{
    std::string dir = std::string(hostCardRoot()) + "/ctrlv2";
    mkdir(dir.c_str(), 0755);
    dir += "/host";
    mkdir(dir.c_str(), 0755);
    return dir;
}

/* the restore under way */
struct Restore {
    bool active = false;
    int phase = 0;
    int foreground = 0;
    bool pinForeground = false;
    std::vector<int> pins;
    uint64_t deadline = 0;
    uint64_t settleUntil = 0;
} restore;

/* the state's values into a slot's preset in memory, once more */
void applyValues(int slot)
{
    if (slot < 1) {
        return;
    }
    char mapName[64];
    snprintf(mapName, sizeof mapName, "ctrlv2/host/restore-p%03d.map", slot - 1);
    struct stat info;
    if (stat((std::string(hostCardRoot()) + "/" + mapName).c_str(), &info) == 0) {
        hostApplyMap(slot, mapName);
    }
}

/* presetFilesRestore, timed and logged */
std::string stageFiles(const std::string &file, const std::string &card, int intoSlot,
                       std::string *plan)
{
    timespec started;
    clock_gettime(CLOCK_MONOTONIC, &started);
    std::string problem = presetFilesRestore(file, card, intoSlot, plan);
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const double ms = (double)(now.tv_sec - started.tv_sec) * 1000
                      + (now.tv_nsec - started.tv_nsec) / 1e6;
    if (problem.empty()) {
        hostLogf("host: state set: %s staged into %s (%s ms)", file.c_str(), card.c_str(),
                 hostFixed(ms, 1).c_str());
    } else {
        hostLogf("host: state set failed: %s", problem.c_str());
    }
    return problem;
}

void switchTo(int slot)
{
    const uint8_t sw[] = { 0xF0, 0x00, 0x21, 0x45, 0x09, 0x08,
                           (uint8_t)((slot - 1) / 12), (uint8_t)((slot - 1) % 12), 0xF7 };
    hostMidiIn(2, sw, sizeof sw);
}

} // namespace

std::string stateCollect(std::string *json, int onlySlot)
{
    const std::string card = hostCardRoot();
    const std::string dir = hostDirectory();
    std::vector<ContextLine> contexts;
    for (const ContextLine &c : contextsInMemory()) {
        if (!onlySlot || c.slot == onlySlot) {
            contexts.push_back(c);
        }
    }
    int foreground = 0;
    for (const ContextLine &c : contexts) {
        if (c.foreground) {
            foreground = c.slot;
        }
    }
    std::string out = "{\"format\":\"electra-state\",\"version\":1,\"foreground\":"
                      + std::to_string(foreground) + ",\"presets\":[";
    bool first = true;
    for (const ContextLine &c : contexts) {
        char mapName[64];
        snprintf(mapName, sizeof mapName, "ctrlv2/host/state-p%03d.map", c.slot - 1);
        std::string values = "null";
        if (hostSaveMap(c.slot, mapName)) {
            values = jsonObjectOrString(card + "/" + mapName);
            remove((card + "/" + mapName).c_str());
        }
        out += first ? "" : ",";
        first = false;
        out += "{\"slot\":" + std::to_string(c.slot) + ",\"bank\":" + std::to_string(c.bank)
               + ",\"bankSlot\":" + std::to_string(c.bankSlot) + ",\"name\":" + jsonString(c.name)
               + ",\"foreground\":" + (c.foreground ? "true" : "false")
               + ",\"pinned\":" + (c.pinned ? "true" : "false")
               + ",\"suspended\":" + (c.suspended ? "true" : "false")
               + ",\"epr\":" + jsonObjectOrString(card + "/" + slotFile(c.slot, "epr"))
               + ",\"lua\":" + jsonStringOrNull(card + "/" + slotFile(c.slot, "lua"))
               + ",\"data\":" + jsonStringOrNull(card + "/" + slotFile(c.slot, "json"))
               + ",\"performance\":" + jsonObjectOrString(card + "/" + slotFile(c.slot, "prf"))
               + ",\"values\":" + values + "}";
    }
    out += "]}";
    *json = out;
    (void)dir;
    return "";
}

std::string stateRestoreBegin(const std::string &file, int intoSlot)
{
    if (restore.active) {
        return "a state set is under way";
    }
    std::string plan;
    std::string problem = stageFiles(file, hostCardRoot(), intoSlot, &plan);
    if (!problem.empty()) {
        return problem;
    }
    /* "preset SLOT [foreground] [pinned] [suspended]", a line each */
    struct Planned {
        int slot;
        bool foreground, pinned;
    };
    std::vector<Planned> presets;
    std::istringstream lines(plan);
    std::string line;
    while (std::getline(lines, line)) {
        int slot = 0;
        if (sscanf(line.c_str(), "preset %d", &slot) == 1 && slot >= 1 && slot <= 72) {
            presets.push_back({ slot, line.find(" foreground") != std::string::npos,
                                line.find(" pinned") != std::string::npos });
        }
    }

    /* 1. nothing pinned any more; the state's slots replaced, their values
     * to be recalled */
    for (const ContextLine &c : contextsInMemory()) {
        if (c.pinned) {
            hostUnpin(c.slot);
        }
    }
    restore = Restore();
    for (const Planned &p : presets) {
        hostSlotReplaced(p.slot);
        char mapName[64];
        snprintf(mapName, sizeof mapName, "ctrlv2/host/restore-p%03d.map", p.slot - 1);
        struct stat info;
        if (stat((std::string(hostCardRoot()) + "/" + mapName).c_str(), &info) == 0) {
            hostRequestMapRestore(p.slot, mapName);
        } else {
            hostRequestMapRestore(p.slot, "");
        }
        if (p.foreground) {
            restore.foreground = p.slot;
            restore.pinForeground = p.pinned;
        } else if (p.pinned) {
            restore.pins.push_back(p.slot);
        }
    }
    /* 2. the one on screen */
    restore.active = true;
    restore.phase = 1;
    restore.deadline = monotonicMillis() + 30000;
    if (restore.foreground) {
        switchTo(restore.foreground);
    }
    return "";
}

int stateRestorePoll(std::string *reply)
{
    if (!restore.active) {
        return 1;
    }
    if (monotonicMillis() > restore.deadline) {
        restore.active = false;
        *reply = "error: state set: the presets did not come up within 30 s (see the log)";
        return -1;
    }
    int foreground = 0;
    if (!hostPresetsSettled(&foreground)
        || (restore.foreground && foreground != restore.foreground)) {
        return 0;
    }
    if (restore.phase == 1) {
        /* 3. the values again, now that the one on screen has run its
         * onReady (a script that sets its values there, as Euclidean
         * does); the pinned ones, in the background (one left on screen a
         * moment ago is the old preset: it ends first) */
        applyValues(restore.foreground);
        for (int slot : restore.pins) {
            hostSlotReplaced(slot);
            if (!hostPin(slot)) {
                hostLogHost(("host: state set: slot " + std::to_string(slot)
                             + " could not be pinned").c_str());
            }
        }
        if (restore.pinForeground) {
            hostPin(restore.foreground);
        }
        restore.phase = 2;
        return 0;
    }
    if (restore.phase == 2) {
        for (int slot : restore.pins) {
            applyValues(slot);
        }
        /* the values' functions run in the maps' next pass (25 ms) */
        restore.settleUntil = monotonicMillis() + 150;
        restore.phase = 3;
        return 0;
    }
    if (monotonicMillis() < restore.settleUntil) {
        return 0;
    }
    restore.active = false;
    *reply = "ok state restored foreground " + std::to_string(restore.foreground) + " pinned "
             + std::to_string(restore.pins.size() + (restore.pinForeground ? 1 : 0));
    return 1;
}

std::string stateStageSlot(const std::string &file, int intoSlot, const std::string &stageCard)
{
    if (intoSlot < 1 || intoSlot > 72) {
        return "a slot 1-72";
    }
    std::string plan;
    std::string problem = stageFiles(file, stageCard, intoSlot, &plan);
    if (!problem.empty()) {
        return problem;
    }
    std::istringstream lines(plan);
    std::string line;
    while (std::getline(lines, line)) {
        int slot = 0;
        if (sscanf(line.c_str(), "preset %d", &slot) == 1 && slot == intoSlot) {
            return "";
        }
    }
    return "state set: the state has no preset for slot " + std::to_string(intoSlot);
}

void stateApplyValues(int slot)
{
    applyValues(slot);
}
