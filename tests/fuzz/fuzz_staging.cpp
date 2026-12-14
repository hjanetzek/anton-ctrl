/*
 * fuzz_staging.cpp - the preset and state staging (host/linux/presetfiles.cpp,
 * eproj.cpp, pyjson.cpp): what anton_source_load and anton_state_set run on the
 * caller's thread before the firmware sees anything, on arbitrary bytes.
 *
 * The input: a kind byte, then the file; for an .epr, an optional Lua
 * script after the separator line "\n--LUA--\n".
 *   kind % 5: 0 an .epr (with its .lua when there is one), 1 an .eproj (the
 *   layout kind / 5 % 3: auto, mk2, mini), 2
 *   an electra-state restored into slot 1 + kind / 5 % 72 (as
 *   anton_state_set's stateStageSlot does), 3 the same restored whole (every
 *   preset at its own slot), 4 an .epr named .json whose content decides
 *   (a project by its keys).
 * Then, on the same bytes, the JSON reader and writer: a document read
 * back from what was written must be written the same (pyjson.h's json.loads
 * and json.dumps).
 */
#include "fuzz.h"
#include "json_mutator.h"

#include "presetfiles.h"
#include "pyjson.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

/* half the mutations on the JSON tree (json_mutator.h) */
FUZZ_JSON_MUTATOR

namespace
{

const char separator[] = "\n--LUA--\n";

void put(const std::string &path, const std::string &data)
{
    FILE *out = fopen(path.c_str(), "wb");
    if (!out) {
        perror(path.c_str());
        abort();
    }
    fwrite(data.data(), 1, data.size(), out);
    fclose(out);
}

void roundTrip(const std::string &text)
{
    /* as the staging reads a file: strict UTF-8 first (pyjson.h: parse's
     * wtf8 mode is for strings out of a JSON document, which are valid
     * WTF-8 by construction, not for raw bytes) */
    if (!pyjson::validUtf8(text)) {
        return;
    }
    pyjson::Value value;
    std::string error;
    if (!pyjson::parse(text, &value, &error)) {
        return;
    }
    const std::string once = pyjson::dump(value);
    const std::string sorted = pyjson::dump(value, true);
    pyjson::Value again;
    if (!pyjson::parse(once, &again, &error)) {
        fprintf(stderr, "fuzz: pyjson cannot read what it wrote (%s): %s\n", error.c_str(),
                once.substr(0, 200).c_str());
        abort();
    }
    if (pyjson::dump(again) != once) {
        fprintf(stderr, "fuzz: pyjson writes a document read back differently\n");
        abort();
    }
    /* a string of the document as a state's "epr" is read (wtf8) */
    for (const pyjson::Member &member : value.members) {
        if (member.second.isString()) {
            pyjson::Value inner;
            if (pyjson::parse(member.second.text, &inner, &error, true)) {
                const std::string first = pyjson::dump(inner);
                pyjson::Value back;
                if (!pyjson::parse(first, &back, &error, true) || pyjson::dump(back) != first) {
                    fprintf(stderr, "fuzz: pyjson's wtf8 round trip differs\n");
                    abort();
                }
            }
        }
    }
    (void)sorted;
    pyjson::truthy(value);
    pyjson::repr(value);
    if (value.type == pyjson::Value::Int || value.type == pyjson::Value::Float
        || value.type == pyjson::Value::Bool) {
        try {
            pyjson::toInt(value);
        } catch (const pyjson::Error &) {
        }
    }
}

} // namespace

FUZZ_TARGET(staging)(const uint8_t *data, size_t size)
{
    if (size < 1) {
        return 0;
    }
    static std::string dir;
    if (dir.empty()) {
        const char *tmp = getenv("TMPDIR");
        std::string pattern = std::string(tmp && tmp[0] ? tmp : "/tmp") + "/anton-stage-XXXXXX";
        if (!mkdtemp(&pattern[0])) {
            perror("mkdtemp");
            abort();
        }
        dir = pattern;
    }
    const int kind = data[0];
    std::string body((const char *)data + 1, size - 1);
    std::string lua;
    bool haveLua = false;
    size_t at = body.find(separator);
    if (at != std::string::npos) {
        lua = body.substr(at + strlen(separator));
        body.resize(at);
        haveLua = true;
    }
    const std::string card = dir + "/card";
    std::string plan, note;
    switch (kind % 5) {
        case 0:
        case 4: {
            const std::string file = dir + (kind % 5 == 0 ? "/in.epr" : "/in.json");
            const std::string luaFile = dir + (kind % 5 == 0 ? "/in.lua" : "/in.json.lua");
            put(file, body);
            if (haveLua) {
                put(luaFile, lua);
            } else {
                unlink(luaFile.c_str());
            }
            presetFilesLoad(file, 1 + (kind / 5) % 72, "", card,
                            (kind & 0x80) ? dir + "/card.eeprom" : "", &note);
            break;
        }
        case 1: {
            static const char *const layouts[] = { "auto", "mk2", "mini" };
            put(dir + "/in.eproj", body);
            presetFilesLoad(dir + "/in.eproj", 1, "", card, "", &note, layouts[(kind / 5) % 3]);
            break;
        }
        case 2:
            put(dir + "/state.json", body);
            presetFilesRestore(dir + "/state.json", card, 1 + (kind / 5) % 72, &plan);
            break;
        case 3:
            put(dir + "/state.json", body);
            presetFilesRestore(dir + "/state.json", card, 0, &plan);
            break;
    }
    roundTrip(body);
    return 0;
}
