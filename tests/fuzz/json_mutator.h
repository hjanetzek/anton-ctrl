/*
 * json_mutator.h - a JSON-aware libFuzzer mutator for the harnesses whose
 * input is a JSON document (fuzz_load, fuzz_staging): most byte mutations
 * break the JSON and the staging refuses it before the firmware sees it, so
 * half of the mutations here parse the document (pyjson.h), change its tree
 * (a number to an extreme, a string, a type, an element removed, doubled or
 * moved, a member with a key the parsers know added) and write it again; a
 * state's "epr" (a preset as a JSON string) is mutated inside. The other half
 * are libFuzzer's own. Only for the libFuzzer builds (not FUZZ_REPLAY).
 *
 * The input layout of both harnesses: a byte, the document, then optionally
 * "\n--LUA--\n" and a script (mutated by libFuzzer's mutator).
 */
#pragma once

#ifndef FUZZ_REPLAY

#include "pyjson.h"

#include <random>
#include <string.h>
#include <string>
#include <vector>

extern "C" size_t LLVMFuzzerMutate(uint8_t *data, size_t size, size_t maxSize);

namespace jsonmutator
{

typedef std::minstd_rand Random;

inline const std::vector<const char *> &keys(void)
{
    static const std::vector<const char *> list = {
        "version", "name", "projectId", "pages", "devices", "controls", "groups", "overlays",
        "id", "type", "values", "message", "min", "max", "defaultValue", "deviceId",
        "parameterNumber", "inputs", "potId", "valueId", "bounds", "pageId", "controlSetId",
        "visible", "color", "variant", "mode", "overlayId", "items", "value", "label", "port",
        "channel", "rate", "patch", "request", "responses", "header", "rules", "data",
        "formatter", "function", "onValue", "offValue", "lsbFirst", "signMode", "bitWidth",
        "relative", "accelerated", "events", "event", "action", "lua", "slot", "epr",
        "foreground", "performance", "format", "presets", "schemaVersion", "tiles", "layouts",
        "mk2", "mini", "bitmap", "icon", "decoupled", "pins", "sets", "settings", "pin" };
    return list;
}

inline pyjson::Value interestingNumber(Random &r)
{
    static const char *const ints[] = { "0", "1", "-1", "2", "7", "127", "128", "255", "256",
                                        "16383", "16384", "32767", "32768", "-32768", "65535",
                                        "65536", "2147483647", "2147483648", "-2147483649",
                                        "4294967296", "9223372036854775808", "12", "13",
                                        "72", "73", "1024", "600" };
    static const double floats[] = { 0.5, -0.5, 1e9, -1e9, 1e300, -1e-300, 3.4e38, 127.5 };
    pyjson::Value v;
    if (r() % 4 == 0) {
        v.type = pyjson::Value::Float;
        v.number = floats[r() % (sizeof floats / sizeof *floats)];
    } else {
        v.type = pyjson::Value::Int;
        v.text = ints[r() % (sizeof ints / sizeof *ints)];
    }
    return v;
}

inline pyjson::Value randomValue(Random &r, int depth = 0)
{
    switch (r() % (depth > 2 ? 4 : 7)) {
        case 0:
            return interestingNumber(r);
        case 1: {
            static const char *const strings[] = { "", "value", "fader", "list", "pad",
                                                   "cc7", "nrpn", "sysex", "virtual",
                                                   "FFFFFF", "zz", "attack", "custom", "%s%n",
                                                   "\xc3\xa9", "knob", "default" };
            return pyjson::Value::string(strings[r() % (sizeof strings / sizeof *strings)]);
        }
        case 2: {
            pyjson::Value v;
            v.type = pyjson::Value::Bool;
            v.boolean = r() % 2;
            return v;
        }
        case 3:
            return pyjson::Value();
        case 4:
        case 5: {
            pyjson::Value v = pyjson::Value::array();
            for (unsigned i = r() % 4; i > 0; i--) {
                v.items.push_back(randomValue(r, depth + 1));
            }
            return v;
        }
        default: {
            pyjson::Value v = pyjson::Value::object();
            for (unsigned i = r() % 4; i > 0; i--) {
                v.set(keys()[r() % keys().size()], randomValue(r, depth + 1));
            }
            return v;
        }
    }
}

inline void collect(pyjson::Value &v, std::vector<pyjson::Value *> &out)
{
    out.push_back(&v);
    for (pyjson::Value &item : v.items) {
        collect(item, out);
    }
    for (pyjson::Member &member : v.members) {
        collect(member.second, out);
    }
}

inline bool mutateDocument(pyjson::Value &root, Random &r);

/* a string holding JSON (a state's "epr"): mutated inside */
inline bool mutateEmbedded(pyjson::Value &v, Random &r)
{
    pyjson::Value inner;
    std::string error;
    if (!v.isString() || v.text.empty() || v.text[0] != '{'
        || !pyjson::parse(v.text, &inner, &error, true)) {
        return false;
    }
    mutateDocument(inner, r);
    v.text = pyjson::dump(inner);
    return true;
}

inline bool mutateDocument(pyjson::Value &root, Random &r)
{
    std::vector<pyjson::Value *> nodes;
    collect(root, nodes);
    pyjson::Value &v = *nodes[r() % nodes.size()];
    switch (r() % 11) {
        case 0:
        case 1:
            if (v.type == pyjson::Value::Int || v.type == pyjson::Value::Float) {
                v = interestingNumber(r);
                return true;
            }
            if (mutateEmbedded(v, r)) {
                return true;
            }
            v = interestingNumber(r);
            return true;
        case 2:
            v = randomValue(r);
            return true;
        case 3:
            if (v.isArray() && !v.items.empty()) {
                v.items.erase(v.items.begin() + r() % v.items.size());
                return true;
            }
            if (v.isObject() && !v.members.empty()) {
                v.members.erase(v.members.begin() + r() % v.members.size());
                return true;
            }
            return false;
        case 4:
            if (v.isArray() && !v.items.empty() && v.items.size() < 4096) {
                pyjson::Value copy = v.items[r() % v.items.size()];
                v.items.insert(v.items.begin() + r() % (v.items.size() + 1), copy);
                return true;
            }
            return false;
        case 5:
            if (v.isArray() && v.items.size() > 1) {
                std::swap(v.items[r() % v.items.size()], v.items[r() % v.items.size()]);
                return true;
            }
            return false;
        case 6:
        case 7:
            if (v.isObject()) {
                v.set(keys()[r() % keys().size()], randomValue(r));
                return true;
            }
            if (v.isArray()) {
                v.items.push_back(randomValue(r));
                return true;
            }
            return false;
        case 8:
            if (v.isString()) {
                if (mutateEmbedded(v, r)) {
                    return true;
                }
                switch (r() % 4) {
                    case 0:
                        v.text.clear();
                        break;
                    case 1:
                        v.text.append(v.text.empty() ? std::string(300, 'A') : v.text);
                        break;
                    case 2:
                        v.text = keys()[r() % keys().size()];
                        break;
                    default:
                        if (!v.text.empty()) {
                            v.text[r() % v.text.size()] = (char)(0x20 + r() % 0x5F);
                        }
                }
                return true;
            }
            return false;
        case 9:
            /* a member's value copied over another's (ids alike, references
             * to what is not there) */
            if (v.isObject() && v.members.size() > 1) {
                v.members[r() % v.members.size()].second =
                    v.members[r() % v.members.size()].second;
                return true;
            }
            return false;
        default:
            if (v.isArray() || v.isObject()) {
                /* a whole subtree from elsewhere in the document */
                pyjson::Value copy = *nodes[r() % nodes.size()];
                if (v.isArray()) {
                    v.items.push_back(copy);
                } else {
                    v.set(keys()[r() % keys().size()], copy);
                }
                return true;
            }
            return false;
    }
}

/* the mutator: data is [byte][document][\n--LUA--\n script] */
inline size_t mutate(uint8_t *data, size_t size, size_t maxSize, unsigned seed)
{
    Random r(seed);
    if (size < 3 || r() % 2 == 0) {
        return LLVMFuzzerMutate(data, size, maxSize);
    }
    static const char separator[] = "\n--LUA--\n";
    std::string body((const char *)data + 1, size - 1);
    std::string tail;
    size_t at = body.find(separator);
    if (at != std::string::npos) {
        tail = body.substr(at);
        body.resize(at);
    }
    pyjson::Value root;
    std::string error;
    if (!pyjson::parse(body, &root, &error, true)) {
        return LLVMFuzzerMutate(data, size, maxSize);
    }
    if (r() % 8 == 0 && tail.size() > strlen(separator)) {
        /* the script instead, by libFuzzer's mutator */
        std::vector<uint8_t> script(tail.begin() + strlen(separator), tail.end());
        script.resize(script.size() + 64);
        size_t n = LLVMFuzzerMutate(script.data(), script.size() - 64, script.size());
        tail = std::string(separator) + std::string((const char *)script.data(), n);
    } else {
        for (unsigned i = 1 + r() % 3; i > 0; i--) {
            mutateDocument(root, r);
        }
        body = pyjson::dump(root);
    }
    std::string out = std::string(1, (char)data[0]) + body + tail;
    if (out.size() > maxSize) {
        return LLVMFuzzerMutate(data, size, maxSize);
    }
    memcpy(data, out.data(), out.size());
    return out.size();
}

} // namespace jsonmutator

#define FUZZ_JSON_MUTATOR                                                                     \
    extern "C" size_t LLVMFuzzerCustomMutator(uint8_t *data, size_t size, size_t maxSize,     \
                                              unsigned int seed)                              \
    {                                                                                         \
        return jsonmutator::mutate(data, size, maxSize, seed);                                \
    }

#else
#define FUZZ_JSON_MUTATOR
#endif
