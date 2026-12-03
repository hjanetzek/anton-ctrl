/*
 * fuzz_load.cpp - a fuzzed preset loaded into the runtime the way the
 * library loads one: ze_source_load (staged, then the firmware's preset
 * parser, Presets::parseInto, and the script's main chunk and onReady) or
 * ze_state_set (the state's files: preset, script, Lua data, performance,
 * values), then looked at (pages, page views, the state collected, the
 * screen drawing it) and unloaded. One slot (40), the same runtime for
 * every input.
 *
 * The input: a mode byte, then the file; for an .epr, the Lua script after
 * the separator line "\n--LUA--\n".
 *   mode % 4: 0 .epr and .lua, 1 .eproj, 2 electra-state, 3 .epr alone
 *   mode & 4: brought on screen while loaded (the firmware draws it)
 *   mode & 8: its widgets painted (ze_request_paint for controls 1-40)
 */
#include "fuzz.h"
#include "json_mutator.h"
#include "zynelectra.h"

#include <stdlib.h>
#include <string.h>
#include <string>
#include <unistd.h>

/* half the mutations on the JSON tree (json_mutator.h) */
FUZZ_JSON_MUTATOR

namespace
{

const int slot = 40;
const char separator[] = "\n--LUA--\n";

void lookAt(ze_runtime *rt, int mode)
{
    char *json = nullptr;
    if (fuzz::check(ze_pages(rt, slot, &json, fuzz::timeoutMs), "ze_pages") == ZE_OK) {
        ze_free(json);
    }
    for (int page = 0; page <= 2; page++) {
        json = nullptr;
        if (fuzz::check(ze_page_view(rt, slot, page, &json, fuzz::timeoutMs), "ze_page_view")
            == ZE_OK) {
            ze_free(json);
        }
    }
    const std::string state = fuzz::scratch() + "/load-state.json";
    fuzz::check(ze_state_get(rt, slot, state.c_str(), fuzz::timeoutMs), "ze_state_get");
    if (mode & 8) {
        for (int control = 1; control <= 40; control++) {
            if (fuzz::check(ze_request_paint(rt, slot, control, fuzz::timeoutMs),
                            "ze_request_paint")
                == ZE_OK) {
                const void *ops = nullptr;
                int len = 0;
                uint32_t generation = 0;
                ze_widget_frame(rt, slot, control, &ops, &len, &generation);
            }
        }
    }
    if (mode & 4) {
        if (fuzz::check(ze_source_foreground(rt, slot, fuzz::timeoutMs), "ze_source_foreground")
            == ZE_OK) {
            /* a few passes on screen */
            for (int i = 0; i < 3; i++) {
                json = nullptr;
                if (fuzz::check(ze_pages(rt, slot, &json, fuzz::timeoutMs), "ze_pages") == ZE_OK) {
                    ze_free(json);
                }
            }
            fuzz::check(ze_source_foreground(rt, -1, fuzz::timeoutMs), "ze_source_foreground");
        }
    }
}

} // namespace

FUZZ_TARGET(load)(const uint8_t *data, size_t size)
{
    if (size < 1) {
        return 0;
    }
    ze_runtime *rt = fuzz::runtime();
    const int mode = data[0];
    std::string body((const char *)data + 1, size - 1);
    std::string lua;
    bool haveLua = false;
    size_t at = body.find(separator);
    if (at != std::string::npos) {
        lua = body.substr(at + strlen(separator));
        body.resize(at);
        haveLua = true;
    }
    const std::string dir = fuzz::scratch();
    int result;
    if (mode % 4 == 2) {
        const std::string state = dir + "/in-state.json";
        fuzz::writeFile(state, (const uint8_t *)body.data(), body.size());
        result = fuzz::check(ze_state_set(rt, slot, state.c_str(), 60000), "ze_state_set");
    } else {
        const std::string epr = dir + (mode % 4 == 1 ? "/in.eproj" : "/in.epr");
        const std::string luaFile = dir + "/in.lua";
        fuzz::writeFile(epr, (const uint8_t *)body.data(), body.size());
        unlink(luaFile.c_str());
        if (mode % 4 == 0 && haveLua) {
            fuzz::writeFile(luaFile, (const uint8_t *)lua.data(), lua.size());
        }
        result = fuzz::check(ze_source_load(rt, slot, epr.c_str(), nullptr, nullptr, ZE_PORT_PORT1,
                                            60000),
                             "ze_source_load");
    }
    if (result == ZE_OK) {
        lookAt(rt, mode);
        fuzz::check(ze_source_unload(rt, slot, 60000), "ze_source_unload");
    }
    fuzz::drain();
    return 0;
}
