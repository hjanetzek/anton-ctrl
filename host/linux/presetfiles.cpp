/*
 * presetfiles.cpp - see presetfiles.h. The functions follow
 * tools/load_preset.py (main, check_preset) and tools/state_tool.py
 * (check, into_slot, restore), including what Python does on the way: a
 * file read as UTF-8 text (strictly; universal newlines, which matters for
 * a Lua file's line ends), JSON as json.loads reads it and
 * json.dumps(separators=(",", ":")) writes it (pyjson.h). Two differences,
 * both on input the tools fail on: where Python raises half-way (a Lua
 * text in the project that is not a string, a lone surrogate in a text to
 * write) the tools leave the files written so far; here nothing is
 * written. A file larger than 64 MiB is refused.
 */
#include "presetfiles.h"
#include "eproj.h"
#include "pyjson.h"

#include <algorithm>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using pyjson::Value;

namespace
{

const size_t maxFileBytes = 64u << 20;

bool isFile(const std::string &path)
{
    struct stat info;
    return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

bool exists(const std::string &path)
{
    struct stat info;
    return lstat(path.c_str(), &info) == 0;
}

/* the file's bytes; "" when read, else why not (strerror) */
std::string readBytes(const std::string &path, std::string *data)
{
    FILE *in = fopen(path.c_str(), "rbe");
    if (!in) {
        return strerror(errno);
    }
    data->clear();
    char buffer[65536];
    size_t got;
    while ((got = fread(buffer, 1, sizeof buffer, in)) > 0) {
        data->append(buffer, got);
        if (data->size() > maxFileBytes) {
            fclose(in);
            return "larger than 64 MiB";
        }
    }
    bool failed = ferror(in) != 0;
    fclose(in);
    return failed ? "read error" : "";
}

/* "" when written, else why not */
std::string writeBytes(const std::string &path, const std::string &data)
{
    FILE *out = fopen(path.c_str(), "wbe");
    if (!out) {
        return path + ": " + strerror(errno);
    }
    bool ok = fwrite(data.data(), 1, data.size(), out) == data.size();
    ok = fclose(out) == 0 && ok;
    return ok ? "" : path + ": " + strerror(errno ? errno : EIO);
}

/* Path.mkdir(parents=True, exist_ok=True) */
std::string makeDirectories(const std::string &path)
{
    for (size_t at = 1; at <= path.size(); at++) {
        if (at == path.size() || path[at] == '/') {
            std::string part = path.substr(0, at);
            if (mkdir(part.c_str(), 0777) != 0 && errno != EEXIST) {
                return part + ": " + strerror(errno);
            }
        }
    }
    struct stat info;
    if (stat(path.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) {
        return path + ": not a directory";
    }
    return "";
}

/* read_text(encoding="utf-8")'s universal newlines: \r\n and \r as \n */
std::string universalNewlines(const std::string &text)
{
    if (text.find('\r') == std::string::npos) {
        return text;
    }
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == '\r') {
            out += '\n';
            if (i + 1 < text.size() && text[i + 1] == '\n') {
                i++;
            }
        } else {
            out += text[i];
        }
    }
    return out;
}

/* PurePath.suffix and with_suffix */
std::string suffixOf(const std::string &path)
{
    size_t slash = path.rfind('/');
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    size_t dot = name.rfind('.');
    if (dot != std::string::npos && dot > 0 && dot < name.size() - 1) {
        return name.substr(dot);
    }
    return "";
}

std::string withSuffix(const std::string &path, const std::string &suffix)
{
    std::string old = suffixOf(path);
    return path.substr(0, path.size() - old.size()) + suffix;
}

std::string slotNumber(long slot)
{
    char number[32];
    snprintf(number, sizeof number, "p%03ld", slot - 1);
    return number;
}

/* load_preset.py's check_preset */
std::string checkPreset(const Value &preset, const std::string &name)
{
    if (!preset.isObject()) {
        return name + ": not a JSON object";
    }
    const Value *version = preset.find("version");
    const Value none;
    if (!(version && (pyjson::equal(*version, Value::integer(2))
                      || pyjson::equal(*version, Value::integer(3))))
        || version->type == Value::Bool) {
        return name + ": version " + pyjson::repr(version ? *version : none) + ", not 2 or 3";
    }
    for (const char *key : { "pages", "devices", "controls" }) {
        const Value *v = preset.find(key);
        if (v && !v->isArray()) {
            return name + ": \"" + key + "\" is not an array";
        }
    }
    return "";
}

} // namespace

std::string presetFilesLoad(const std::string &file, int slot, const std::string &luaFile,
                            const std::string &card, const std::string &eeprom, std::string *note,
                            const std::string &layout)
{
    const std::string prefix = "load: ";
    if (!isFile(file)) {
        return prefix + file + ": no such file";
    }
    if (slot < 1 || slot > 72) {
        return prefix + "--slot " + std::to_string(slot) + ": slots are 1-72";
    }
    std::string bytes;
    std::string problem = readBytes(file, &bytes);
    if (!problem.empty()) {
        return prefix + file + ": " + problem;
    }
    if (!pyjson::validUtf8(bytes)) {
        return prefix + file + ": not valid JSON ('utf-8' codec can't decode it)";
    }
    Value document;
    std::string error;
    if (!pyjson::parse(bytes, &document, &error)) {
        return prefix + file + ": not valid JSON (" + error + ")";
    }

    bool converted = false;
    bool haveLua = false;
    std::string lua;
    Value preset;
    if (suffixOf(file) == ".eproj"
        || (document.isObject() && document.has("schemaVersion") && document.has("tiles"))) {
        try {
            preset = eprojConvert(document, layout);
        } catch (const pyjson::Error &e) {
            return prefix + file + ": " + e.what();
        }
        converted = true;
        const Value *text = document.find("lua");
        if (text && pyjson::truthy(*text)) {
            if (!text->isString() || !pyjson::encodableUtf8(text->text)) {
                return prefix + file + ": the project's \"lua\" is not text";
            }
            lua = text->text;
            haveLua = true;
        }
    } else {
        std::string luaPath = luaFile.empty() ? withSuffix(file, ".lua") : luaFile;
        if (!luaFile.empty() && !isFile(luaPath)) {
            return prefix + luaPath + ": no such file";
        }
        if (isFile(luaPath)) {
            std::string text;
            problem = readBytes(luaPath, &text);
            if (!problem.empty()) {
                return prefix + luaPath + ": " + problem;
            }
            if (!pyjson::validUtf8(text)) {
                return prefix + luaPath + ": 'utf-8' codec can't decode it";
            }
            lua = universalNewlines(text);
            haveLua = true;
        }
    }
    problem = checkPreset(converted ? preset : document, file);
    if (!problem.empty()) {
        return prefix + problem;
    }

    const std::string target = card + "/ctrlv2";
    problem = makeDirectories(target);
    if (!problem.empty()) {
        return prefix + problem;
    }
    const std::string number = slotNumber(slot);
    problem = writeBytes(target + "/" + number + ".epr", converted ? pyjson::dump(preset) : bytes);
    if (!problem.empty()) {
        return prefix + problem;
    }
    const std::string luaTarget = target + "/" + number + ".lua";
    if (haveLua) {
        problem = writeBytes(luaTarget, lua);
        if (!problem.empty()) {
            return prefix + problem;
        }
    } else if (exists(luaTarget)) {
        /* the slot's old script would run with the new preset */
        unlink(luaTarget.c_str());
    }

    if (!eeprom.empty()) {
        std::string data;
        if (isFile(eeprom)) {
            problem = readBytes(eeprom, &data);
            if (!problem.empty()) {
                return prefix + eeprom + ": " + problem;
            }
        }
        if (data.size() < 4096) {
            data.append(4096 - data.size(), '\xff');
        }
        if (data[0x200] != 1) {
            data[0x200] = 1; /* initialised (RuntimeInfo::setIfNotSet) */
            data[0x202] = 0; /* the logger off */
        }
        data[0x201] = (char)(slot - 1); /* the last active preset */
        problem = writeBytes(eeprom, data);
        if (!problem.empty()) {
            return prefix + problem;
        }
    }
    if (note) {
        *note = prefix + file + " -> " + target + "/" + number + ".epr"
                + (haveLua && !lua.empty() ? " and .lua" : "");
    }
    return "";
}

/* --- state_tool.py restore --- */

namespace
{

/* the slot of a checked preset (an int; a bool counts, as in Python) */
long slotOf(const Value &preset)
{
    return (long)pyjson::toInt(*preset.find("slot"));
}

/* state_tool.py's check */
std::string checkState(const Value &state)
{
    const Value *format = state.isObject() ? state.find("format") : nullptr;
    if (!format || !format->isString() || format->text != "electra-state") {
        return "not a state document (format \"electra-state\")";
    }
    const Value *version = state.find("version");
    if (!version || !pyjson::equal(*version, Value::integer(1))) {
        return "version " + pyjson::repr(version ? *version : Value()) + ", not 1";
    }
    const Value *presets = state.find("presets");
    if (!presets || !presets->isArray()) {
        return "no presets array";
    }
    std::vector<long> seen;
    for (const Value &preset : presets->items) {
        if (!preset.isObject()) {
            return "a preset is not an object";
        }
        const Value *slot = preset.find("slot");
        long number = 0;
        bool valid = slot && (slot->type == Value::Int || slot->type == Value::Bool);
        if (valid) {
            try {
                number = (long)pyjson::toInt(*slot);
            } catch (const pyjson::Error &) {
                valid = false;
            }
        }
        if (!valid || number < 1 || number > 72) {
            return "slot " + pyjson::repr(slot ? *slot : Value()) + ": slots are 1-72";
        }
        if (std::find(seen.begin(), seen.end(), number) != seen.end()) {
            return "slot " + std::to_string(number) + " twice";
        }
        seen.push_back(number);
        const Value *epr = preset.find("epr");
        Value parsed;
        if (epr && epr->isString()) {
            std::string error;
            if (!pyjson::parse(epr->text, &parsed, &error, true)) {
                return "slot " + std::to_string(number) + ": the preset is not JSON (" + error
                       + ")";
            }
            epr = &parsed;
        }
        if (!epr || !epr->isObject()) {
            return "slot " + std::to_string(number) + ": no preset (epr)";
        }
        for (const char *key : { "lua", "data" }) {
            const Value *v = preset.find(key);
            if (v && v->type != Value::Null && !v->isString()) {
                return "slot " + std::to_string(number) + ": " + key + " is not text";
            }
        }
        for (const char *key : { "performance", "values" }) {
            const Value *v = preset.find(key);
            if (v && v->type != Value::Null && !v->isString() && !v->isObject()) {
                return "slot " + std::to_string(number) + ": " + key + " is not an object";
            }
        }
    }
    return "";
}

/* text_of: a string as it is, anything else as JSON; false for a string
 * Python could not write (a lone surrogate) */
bool textOf(const Value &value, std::string *text)
{
    if (value.isString()) {
        *text = value.text;
        return pyjson::encodableUtf8(value.text);
    }
    *text = pyjson::dump(value);
    return true;
}

struct PlannedFile {
    std::string path;
    bool remove;
    std::string text;
};

} // namespace

std::string presetFilesRestore(const std::string &file, const std::string &card, int intoSlot,
                               std::string *plan)
{
    const std::string prefix = "state: ";
    std::string bytes;
    std::string problem = readBytes(file, &bytes);
    if (!problem.empty()) {
        return prefix + file + ": " + problem;
    }
    if (!pyjson::validUtf8(bytes)) {
        return prefix + file + ": 'utf-8' codec can't decode it";
    }
    Value state;
    std::string error;
    if (!pyjson::parse(bytes, &state, &error)) {
        return prefix + file + ": " + error;
    }
    problem = checkState(state);
    if (!problem.empty()) {
        return prefix + problem;
    }
    std::vector<Value> presets = state.find("presets")->items;
    if (intoSlot) {
        if (intoSlot < 1 || intoSlot > 72) {
            return prefix + "--slot " + std::to_string(intoSlot) + ": slots are 1-72";
        }
        /* into_slot: only the foreground preset (else the first), moved
         * to the slot and shown */
        if (!presets.empty()) {
            size_t chosen = 0;
            for (size_t i = 0; i < presets.size(); i++) {
                const Value *fg = presets[i].find("foreground");
                if (fg && pyjson::truthy(*fg)) {
                    chosen = i;
                    break;
                }
            }
            Value preset = presets[chosen];
            preset.set("slot", Value::integer(intoSlot));
            Value yes, no;
            yes.type = no.type = Value::Bool;
            yes.boolean = true;
            preset.set("foreground", yes);
            preset.set("pinned", no);
            preset.set("suspended", no);
            presets = { preset };
        }
    }
    std::stable_sort(presets.begin(), presets.end(),
                     [](const Value &a, const Value &b) { return slotOf(a) < slotOf(b); });

    /* everything worked out before anything is written */
    const std::string target = card + "/ctrlv2";
    std::vector<PlannedFile> files;
    std::string lines;
    for (const Value &preset : presets) {
        const std::string number = slotNumber(slotOf(preset));
        const struct {
            const char *key;
            std::string path;
        } parts[] = { { "epr", target + "/" + number + ".epr" },
                      { "lua", target + "/" + number + ".lua" },
                      { "data", target + "/" + number + ".json" },
                      { "performance", target + "/" + number + ".prf" },
                      { "values", target + "/host/restore-" + number + ".map" } };
        for (const auto &part : parts) {
            const Value *v = preset.find(part.key);
            PlannedFile f;
            f.path = part.path;
            f.remove = !v || v->type == Value::Null;
            if (!f.remove && !textOf(*v, &f.text)) {
                return prefix + "slot " + std::to_string(slotOf(preset)) + ": " + part.key
                       + " cannot be written as UTF-8 (a lone surrogate)";
            }
            files.push_back(std::move(f));
        }
        const Value *slot = preset.find("slot");
        std::string line = "preset " + (slot->type == Value::Bool ? std::string("True") : slot->text);
        for (const char *flag : { "foreground", "pinned", "suspended" }) {
            const Value *v = preset.find(flag);
            if (v && pyjson::truthy(*v)) {
                line += std::string(" ") + flag;
            }
        }
        lines += line + "\n";
    }
    problem = makeDirectories(target + "/host");
    if (!problem.empty()) {
        return prefix + problem;
    }
    for (const PlannedFile &f : files) {
        if (f.remove) {
            if (exists(f.path)) {
                unlink(f.path.c_str());
            }
        } else {
            problem = writeBytes(f.path, f.text);
            if (!problem.empty()) {
                return prefix + problem;
            }
        }
    }
    if (plan) {
        *plan = lines;
    }
    return "";
}
