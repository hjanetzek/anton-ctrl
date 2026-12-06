/**
 * @file Performance.cpp
 *
 * @brief Reading and checking a performance file (Performance.h).
 */
#include "Performance.h"
#include "System.h"
#include "Hardware.h"

#include <cstring>

namespace
{
    constexpr size_t maxFileSize = 32768;

    bool fail(const char **reason, const char *what)
    {
        if (reason) {
            *reason = what;
        }
        return (false);
    }

    bool inRange(JsonVariantConst v, long min, long max)
    {
        if (!v.is<long>()) {
            return (false);
        }
        long n = v.as<long>();
        return ((n >= min) && (n <= max));
    }

    bool stringUpTo(JsonVariantConst v, size_t max)
    {
        return (v.is<const char *>() && (strlen(v.as<const char *>()) <= max));
    }

    bool validateValueRef(JsonVariantConst ref, const char **reason)
    {
        if (!ref.is<JsonObject>()) {
            return (fail(reason, "a value reference is not an object"));
        }
        if (!inRange(ref["controlId"], 1, 1023)) {
            return (fail(reason, "a value reference's controlId is not 1-1023"));
        }
        if (!ref["valueId"].isNull()
            && (!stringUpTo(ref["valueId"], 20) || (strlen(ref["valueId"]) == 0))) {
            return (fail(reason, "a value reference's valueId is not 1-20 characters"));
        }
        const char *mode = ref["mode"];
        if (!mode) {
            return (fail(reason, "a value reference has no mode"));
        }
        if (strcmp(mode, "modulate") == 0) {
            if (!inRange(ref["depth"], 0, 100)) {
                return (fail(reason, "modulate needs a depth 0-100"));
            }
        } else if (strcmp(mode, "dataPipe") == 0) {
            JsonVariantConst pipe = ref["pipe"];
            if (!pipe.is<JsonObject>()) {
                return (fail(reason, "dataPipe needs a pipe"));
            }
            if (!inRange(pipe["bankNumber"], 0, 5) || !inRange(pipe["slot"], 0, 11)
                || !stringUpTo(pipe["name"], 14)) {
                return (fail(reason, "a pipe needs bankNumber 0-5, slot 0-11, a name"));
            }
            if (!ref["depth"].isNull() && !inRange(ref["depth"], 0, 100)) {
                return (fail(reason, "a depth is 0-100"));
            }
        } else if (strcmp(mode, "setValue") != 0) {
            return (fail(reason, "a mode is setValue, modulate or dataPipe"));
        }
        return (true);
    }
} // namespace

bool Performance::validate(JsonVariantConst document, const char **reason)
{
    if (!document.is<JsonObject>()) {
        return (fail(reason, "not a JSON object"));
    }
    if (document["version"] != 1) {
        return (fail(reason, "version is not 1"));
    }
    JsonVariantConst references = document["references"];
    if (!references.is<JsonArray>()) {
        return (fail(reason, "no references array"));
    }
    for (JsonVariantConst reference : references.as<JsonArrayConst>()) {
        if (!reference.is<JsonObject>()) {
            return (fail(reason, "a reference is not an object"));
        }
        if (!inRange(reference["controlSetId"], 1, 3) || !inRange(reference["potId"], 1, 12)) {
            return (fail(reason, "a reference needs controlSetId 1-3 and potId 1-12"));
        }
        const bool simple = !reference["controlId"].isNull();
        const bool multi = !reference["valueRefs"].isNull();
        if (simple == multi) {
            return (fail(reason, "a reference has either controlId or valueRefs"));
        }
        if (simple && !inRange(reference["controlId"], 1, 1023)) {
            return (fail(reason, "a reference's controlId is not 1-1023"));
        }
        if (!reference["name"].isNull() && !stringUpTo(reference["name"], 14)) {
            return (fail(reason, "a reference's name is longer than 14"));
        }
        if (multi) {
            JsonVariantConst valueRefs = reference["valueRefs"];
            if (!valueRefs.is<JsonArray>() || (valueRefs.size() < 1)
                || (valueRefs.size() > 16)) {
                return (fail(reason, "valueRefs needs 1-16 value references"));
            }
            if (!reference["name"].is<const char *>()) {
                return (fail(reason, "a multi-reference needs a name"));
            }
            for (JsonVariantConst ref : valueRefs.as<JsonArrayConst>()) {
                if (!validateValueRef(ref, reason)) {
                    return (false);
                }
            }
        }
    }
    JsonVariantConst groups = document["groups"];
    if (!groups.isNull()) {
        if (!groups.is<JsonArray>()) {
            return (fail(reason, "groups is not an array"));
        }
        for (JsonVariantConst group : groups.as<JsonArrayConst>()) {
            JsonVariantConst bounds = group["bounds"];
            if (!group.is<JsonObject>() || !stringUpTo(group["name"], 40)
                || !bounds.is<JsonArray>() || (bounds.size() != 4)) {
                return (fail(reason, "a group needs a name and bounds [x, y, w, h]"));
            }
            for (JsonVariantConst b : bounds.as<JsonArrayConst>()) {
                if (!inRange(b, 0, 1024)) {
                    return (fail(reason, "a group's bounds are 0-1024"));
                }
            }
            if (!group["color"].isNull()
                && (!group["color"].is<const char *>() || (strlen(group["color"]) != 6))) {
                return (fail(reason, "a group's color is six hex digits"));
            }
        }
    }
    return (true);
}

bool Performance::readFile(const char *path, DynamicJsonDocument &document, const char **reason)
{
    File file = Hardware::sdcard.createInputStream(path);

    if (!file) {
        return (fail(reason, "cannot open the file"));
    }
    if (file.size() > maxFileSize) {
        file.close();
        return (fail(reason, "larger than 32 KB"));
    }
    DeserializationError error = deserializeJson(document, file);
    file.close();
    if (error) {
        return (fail(reason, error.c_str()));
    }
    return (true);
}

bool Performance::validateFile(const char *path, const char **reason)
{
    DynamicJsonDocument document(maxFileSize * 2);

    return (readFile(path, document, reason) && validate(document.as<JsonVariantConst>(), reason));
}

void Performance::clear(void)
{
    references.clear();
    groups.clear();
    present = false;
}

bool Performance::load(const char *path)
{
    clear();
    if (!Hardware::sdcard.exists(path)) {
        return (false);
    }

    DynamicJsonDocument document(maxFileSize * 2);
    const char *reason = "";

    if (!readFile(path, document, &reason)
        || !validate(document.as<JsonVariantConst>(), &reason)) {
        System::logger.write(LOG_ERROR, "performance: %s not used: %s", path, reason);
        return (false);
    }
    parse(document.as<JsonVariantConst>());
    present = true;
    System::logger.write(LOG_INFO,
                         "performance: loaded: %d references, %d groups",
                         (int)references.size(),
                         (int)groups.size());
    return (true);
}

void Performance::parse(JsonVariantConst document)
{
    for (JsonVariantConst r : document["references"].as<JsonArrayConst>()) {
        PerformanceReference reference;

        reference.controlSetId = r["controlSetId"].as<uint8_t>();
        reference.potId = r["potId"].as<uint8_t>();
        reference.controlId = r["controlId"] | 0;
        reference.name = r["name"] | "";
        for (JsonVariantConst v : r["valueRefs"].as<JsonArrayConst>()) {
            PerformanceValueRef ref;
            const char *mode = v["mode"];

            ref.controlId = v["controlId"].as<uint16_t>();
            ref.valueId = v["valueId"] | "value";
            ref.mode = (strcmp(mode, "modulate") == 0)   ? PerformanceValueRef::Mode::modulate
                       : (strcmp(mode, "dataPipe") == 0) ? PerformanceValueRef::Mode::dataPipe
                                                         : PerformanceValueRef::Mode::setValue;
            ref.depth = v["depth"] | 100;
            if (ref.mode == PerformanceValueRef::Mode::dataPipe) {
                ref.pipeName = v["pipe"]["name"] | "";
                ref.pipeBank = v["pipe"]["bankNumber"].as<uint8_t>();
                ref.pipeSlot = v["pipe"]["slot"].as<uint8_t>();
            }
            reference.valueRefs.push_back(ref);
        }
        reference.pipeSignal.assign(reference.valueRefs.size(), 0.0f);
        references.push_back(reference);
    }
    for (JsonVariantConst g : document["groups"].as<JsonArrayConst>()) {
        PerformanceGroup group;

        group.name = g["name"] | "";
        for (uint8_t i = 0; i < 4; i++) {
            group.bounds[i] = g["bounds"][i].as<uint16_t>();
        }
        group.colour = strtoul(g["color"] | "FFFFFF", nullptr, 16);
        group.highlighted = (strcmp(g["variant"] | "default", "highlighted") == 0);
        groups.push_back(group);
    }
}
