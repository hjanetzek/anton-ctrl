/**
 * @file Performance.h
 *
 * @brief A preset's performance (the mk2's performance.json, v4.0's
 *        JSON-PerformanceFormat): an extra page of references to the preset's
 *        controls - simple references (a control on another cell) and
 *        multi-references (a macro driving several control values). Kept per
 *        preset context; the page is PageView's performance mode
 *        (docs/pinning-performance-plan.md P3-P5).
 */
#pragma once

#include <stdint.h>
#include <string>
#include <vector>

#include "ArduinoJson.h"

struct PerformanceValueRef {
    enum class Mode : uint8_t { setValue, modulate, dataPipe };

    uint16_t controlId = 0;
    std::string valueId = "value";
    Mode mode = Mode::setValue;
    /* modulate's depth (0-100); dataPipe takes one too, 100 without */
    uint8_t depth = 100;
    /* dataPipe: the sender, 0-based as in the file (bank 0-5, slot 0-11) */
    std::string pipeName;
    uint8_t pipeBank = 0;
    uint8_t pipeSlot = 0;
};

struct PerformanceReference {
    /* 1-3 and 1-12, as in the file */
    uint8_t controlSetId = 1;
    uint8_t potId = 1;
    /* a simple reference: the control; 0 for a multi-reference */
    uint16_t controlId = 0;
    /* a multi-reference: its name and value references */
    std::string name;
    std::vector<PerformanceValueRef> valueRefs;
    /* a multi-reference's own value, 0-127 (kept while the preset is in
     * memory) */
    int16_t macroValue = 0;
    /* the last data pipe sample for each value reference */
    std::vector<float> pipeSignal;

    bool isMulti(void) const
    {
        return (controlId == 0);
    }
    /* the slot (1-36) of its cell on the page */
    uint8_t slot(void) const
    {
        return ((uint8_t)((controlSetId - 1) * 12 + potId));
    }
};

struct PerformanceGroup {
    std::string name;
    uint16_t bounds[4] = { 0, 0, 0, 0 };
    uint32_t colour = 0xFFFFFF;
    bool highlighted = false;
};

class Performance
{
public:
    /** @brief Whether a document is a performance as the format describes
     *  it; @p reason says what is wrong when not. */
    static bool validate(JsonVariantConst document, const char **reason);

    /** @brief Whether the file at @p path holds a valid performance. */
    static bool validateFile(const char *path, const char **reason);

    /** @brief Reads the performance at @p path (none when the file is
     *  missing or not valid: logged). */
    bool load(const char *path);

    void clear(void);

    bool isPresent(void) const
    {
        return (present);
    }

    std::vector<PerformanceReference> references;
    std::vector<PerformanceGroup> groups;

private:
    static bool readFile(const char *path, DynamicJsonDocument &document, const char **reason);
    void parse(JsonVariantConst document);

    bool present = false;
};
