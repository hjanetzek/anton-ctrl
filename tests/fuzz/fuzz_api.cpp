/*
 * fuzz_api.cpp - the C API's surface (include/zynelectra.h) as a caller
 * could use it: a sequence of calls with arbitrary slots, pages, controls,
 * value ids, display values (NaN, infinities, huge), pots, deltas, flags,
 * touch events and coordinates, chosen by the input (FuzzedDataProvider),
 * against sources that stay loaded: Euclidean 1.2 (slot 0), CARTESIAN 1.0
 * (1), Send LFO (2) from data/ (when the link is there), the widget
 * fixtures widgets (3) and text (4), groups (5) and the surface fixture (6).
 * Slot 7 takes the state of another source now and then (ze_state_get,
 * ze_state_set).
 *
 * With FUZZ_SEED_DIR set, the first run writes seeds for the other
 * harnesses there: each source's state (load/, staging/) and its widgets'
 * display lists (display/) (tests/fuzz/seeds.sh).
 */
#include "fuzz.h"
#include "zynelectra.h"

#include <fuzzer/FuzzedDataProvider.h>

#include <math.h>
#include <stdlib.h>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace
{

const int sources = 7;
const int stateSlot = 7;

void writeSeeds(ze_runtime *rt)
{
    const char *dir = getenv("FUZZ_SEED_DIR");
    if (!dir || !dir[0]) {
        return;
    }
    const std::string root = dir;
    for (const char *sub : { "", "/load", "/staging", "/display" }) {
        mkdir((root + sub).c_str(), 0755);
    }
    for (int slot = 0; slot < sources; slot++) {
        const std::string state = fuzz::scratch() + "/seed-state.json";
        if (ze_state_get(rt, slot, state.c_str(), fuzz::timeoutMs) != ZE_OK) {
            continue;
        }
        FILE *in = fopen(state.c_str(), "rb");
        std::string text;
        char buffer[65536];
        size_t got;
        while (in && (got = fread(buffer, 1, sizeof buffer, in)) > 0) {
            text.append(buffer, got);
        }
        if (in) {
            fclose(in);
        }
        /* load: mode 2 (a state); staging: kind 2 (into slot 1) */
        const std::string name = "/state-" + std::to_string(slot);
        const std::string load = std::string(1, '\x02') + text;
        fuzz::writeFile(root + "/load" + name, (const uint8_t *)load.data(), load.size());
        fuzz::writeFile(root + "/staging" + name, (const uint8_t *)load.data(), load.size());
        for (int control = 1; control <= 200; control++) {
            if (ze_request_paint(rt, slot, control, fuzz::timeoutMs) != ZE_OK) {
                continue;
            }
            const void *ops = nullptr;
            int len = 0;
            uint32_t generation = 0;
            if (ze_widget_frame(rt, slot, control, &ops, &len, &generation) == ZE_OK && ops) {
                fuzz::writeFile(root + "/display/frame-" + std::to_string(slot) + "-"
                                    + std::to_string(control),
                                (const uint8_t *)ops, (size_t)len);
            }
        }
    }
}

void setup(void)
{
    static bool done = false;
    if (done) {
        return;
    }
    done = true;
    fuzz::loadFixture(0, "data/Euclidean 1.2.eproj");
    fuzz::loadFixture(1, "data/CARTESIAN 1.0.eproj");
    fuzz::loadFixture(2, "data/Send LFO.eproj");
    fuzz::loadFixture(3, "tests/fixtures/widgets/widgets.epr");
    fuzz::loadFixture(4, "tests/fixtures/widgets/text.epr");
    fuzz::loadFixture(5, "tests/fixtures/groups/groups.epr");
    fuzz::loadFixture(6, "tests/fixtures/surface/surface-view.epr");
    writeSeeds(fuzz::runtime());
    fuzz::drain();
}

int pickSlot(FuzzedDataProvider &in)
{
    switch (in.ConsumeIntegralInRange(0, 15)) {
        case 0:
            return in.ConsumeIntegral<int>();
        case 1:
            return in.ConsumeIntegralInRange(-2, 80);
        default:
            return in.ConsumeIntegralInRange(0, stateSlot);
    }
}

int pickInt(FuzzedDataProvider &in, int low, int high)
{
    switch (in.ConsumeIntegralInRange(0, 7)) {
        case 0:
            return in.ConsumeIntegral<int>();
        case 1: {
            const int edges[] = { 0, -1, 1, 255, 256, 65535, 65536, -32768, 32767, INT32_MIN,
                                  INT32_MAX };
            return edges[in.ConsumeIntegralInRange<size_t>(0, sizeof edges / sizeof *edges - 1)];
        }
        default:
            return in.ConsumeIntegralInRange(low, high);
    }
}

double pickDouble(FuzzedDataProvider &in)
{
    switch (in.ConsumeIntegralInRange(0, 9)) {
        case 0:
            return NAN;
        case 1:
            return in.ConsumeBool() ? INFINITY : -INFINITY;
        case 2:
            return in.ConsumeBool() ? 1e308 : -1e308;
        case 3:
            return in.ConsumeFloatingPoint<double>();
        case 4:
            return in.ConsumeBool() ? 2147483648.0 : -2147483649.0;
        case 5:
            return in.ConsumeProbability<double>();
        default:
            return in.ConsumeIntegralInRange(-200, 20000) / (in.ConsumeBool() ? 1.0 : 10.0);
    }
}

float pickFloat(FuzzedDataProvider &in)
{
    switch (in.ConsumeIntegralInRange(0, 7)) {
        case 0:
            return NAN;
        case 1:
            return in.ConsumeBool() ? INFINITY : -INFINITY;
        case 2:
            return in.ConsumeBool() ? 3e38f : -3e38f;
        case 3:
            return in.ConsumeFloatingPoint<float>();
        default:
            return (float)in.ConsumeIntegralInRange(-50, 1100);
    }
}

/* a value id: the common ones, none, or anything */
std::string valueId(FuzzedDataProvider &in, bool *none)
{
    *none = false;
    switch (in.ConsumeIntegralInRange(0, 11)) {
        case 0:
            *none = true;
            return "";
        case 1:
            return in.ConsumeRandomLengthString(40);
        case 2:
            return "attack";
        case 3:
            return "decay";
        case 4:
            return "";
        default:
            return "value";
    }
}

int pickTimeout(FuzzedDataProvider &in)
{
    /* now and then queued only (0): the call runs later */
    return in.ConsumeIntegralInRange(0, 15) == 0 ? 0 : fuzz::timeoutMs;
}

void freeJson(int result, char *json)
{
    if (result == ZE_OK) {
        ze_free(json);
    }
}

void call(ze_runtime *rt, FuzzedDataProvider &in)
{
    const int op = in.ConsumeIntegralInRange(0, 22);
    const int slot = pickSlot(in);
    char *json = nullptr;
    bool none = false;
    switch (op) {
        case 0: {
            const int page = pickInt(in, 0, 12);
            freeJson(fuzz::check(ze_page_view(rt, slot, page, &json, fuzz::timeoutMs),
                                 "ze_page_view"),
                     json);
            break;
        }
        case 1:
            freeJson(fuzz::check(ze_pages(rt, slot, &json, fuzz::timeoutMs), "ze_pages"), json);
            break;
        case 2: {
            const int control = pickInt(in, 0, 400);
            const std::string id = valueId(in, &none);
            const double value = pickDouble(in);
            fuzz::check(ze_set_value(rt, slot, control, none ? nullptr : id.c_str(), value,
                                     pickTimeout(in)),
                        "ze_set_value");
            break;
        }
        case 3: {
            const int control = pickInt(in, 0, 400);
            const std::string id = valueId(in, &none);
            const int steps = pickInt(in, -200, 200);
            fuzz::check(ze_step_value(rt, slot, control, none ? nullptr : id.c_str(), steps,
                                      pickTimeout(in)),
                        "ze_step_value");
            break;
        }
        case 4: {
            const int control = pickInt(in, 0, 400);
            const std::string id = valueId(in, &none);
            fuzz::check(ze_reset_value(rt, slot, control, none ? nullptr : id.c_str(),
                                       pickTimeout(in)),
                        "ze_reset_value");
            break;
        }
        case 5: {
            const int pot = pickInt(in, 0, 13);
            const int delta = pickInt(in, -600, 600);
            const int flags = pickInt(in, 0, 7);
            fuzz::check(ze_turn_pot(rt, slot, pot, delta, flags, pickTimeout(in)),
                        "ze_turn_pot");
            break;
        }
        case 6: {
            const int pot = pickInt(in, 0, 13);
            const int on = pickInt(in, 0, 1);
            fuzz::check(ze_touch_pot(rt, slot, pot, on, pickTimeout(in)), "ze_touch_pot");
            break;
        }
        case 7: {
            const int control = pickInt(in, 0, 400);
            const std::string id = valueId(in, &none);
            fuzz::check(ze_set_active_value(rt, slot, control, none ? nullptr : id.c_str(),
                                            pickTimeout(in)),
                        "ze_set_active_value");
            break;
        }
        case 8: {
            const int control = pickInt(in, 0, 400);
            const int direction = pickInt(in, -1, 1);
            fuzz::check(ze_step_active_value(rt, slot, control, direction, pickTimeout(in)),
                        "ze_step_active_value");
            break;
        }
        case 9: {
            const int control = pickInt(in, 0, 400);
            const int event = pickInt(in, 0, 7);
            const float x = pickFloat(in), y = pickFloat(in);
            const int id = pickInt(in, 0, 10);
            fuzz::check(ze_touch_control(rt, slot, control, event, x, y, id, pickTimeout(in)),
                        "ze_touch_control");
            break;
        }
        case 10: {
            const int control = pickInt(in, 0, 400);
            const int pot = pickInt(in, 0, 13);
            const int event = pickInt(in, 0, 6);
            const int delta = pickInt(in, -600, 600);
            fuzz::check(ze_pot_control(rt, slot, control, pot, event, delta, pickTimeout(in)),
                        "ze_pot_control");
            break;
        }
        case 11:
        case 12: {
            const int control = pickInt(in, 0, 400);
            fuzz::check(ze_request_paint(rt, slot, control, pickTimeout(in)), "ze_request_paint");
            const void *ops = nullptr;
            int len = 0;
            uint32_t generation = 0;
            fuzz::check(ze_widget_frame(rt, slot, control, &ops, &len, &generation),
                        "ze_widget_frame");
            /* the list is the caller's to read until the next call */
            volatile uint8_t sum = 0;
            for (int i = 0; ops && i < len; i++) {
                sum += ((const uint8_t *)ops)[i];
            }
            break;
        }
        case 13: {
            const int control = pickInt(in, 0, 400);
            const int on = pickInt(in, 0, 1);
            fuzz::check(ze_widget_watch(rt, slot, control, on, pickTimeout(in)),
                        "ze_widget_watch");
            break;
        }
        case 14: {
            const int target = in.ConsumeBool() ? -1 : slot;
            fuzz::check(ze_source_foreground(rt, target, fuzz::timeoutMs), "ze_source_foreground");
            break;
        }
        case 15:
            fuzz::drain();
            break;
        case 16:
            freeJson(fuzz::check(ze_lanes(rt, in.ConsumeBool() ? -1 : slot, &json,
                                          fuzz::timeoutMs),
                                 "ze_lanes"),
                     json);
            break;
        case 17:
            freeJson(fuzz::check(ze_stats(rt, &json), "ze_stats"), json);
            break;
        case 18: {
            /* a source's state into slot 7, now and then */
            if (in.ConsumeIntegralInRange(0, 7) != 0) {
                break;
            }
            const std::string state = fuzz::scratch() + "/api-state.json";
            if (fuzz::check(ze_state_get(rt, slot, state.c_str(), fuzz::timeoutMs),
                            "ze_state_get")
                == ZE_OK) {
                fuzz::check(ze_state_set(rt, stateSlot, state.c_str(), 60000), "ze_state_set");
            }
            break;
        }
        case 19: {
            const int control = pickInt(in, 0, 400);
            const void *ops = nullptr;
            int len = 0;
            uint32_t generation = 0;
            fuzz::check(ze_widget_frame(rt, slot, control, &ops, &len, &generation),
                        "ze_widget_frame");
            break;
        }
        case 20: {
            /* the calls' argument checks: null pointers, a stranger's
             * runtime */
            ze_page_view(rt, slot, 0, nullptr, fuzz::timeoutMs);
            ze_pages(rt, slot, nullptr, fuzz::timeoutMs);
            ze_widget_frame(rt, slot, 1, nullptr, nullptr, nullptr);
            ze_read_values(rt, nullptr, 4, nullptr);
            ze_read_view(rt, nullptr, 0, nullptr);
            ze_read_log(rt, nullptr, -1, nullptr);
            ze_read_lanes(rt, nullptr, 3, nullptr);
            ze_stats(rt, nullptr);
            ze_alive((ze_runtime *)&json);
            ze_set_value(nullptr, slot, 1, "value", 0, 0);
            ze_state_get(rt, slot, nullptr, fuzz::timeoutMs);
            ze_state_set(rt, slot, nullptr, fuzz::timeoutMs);
            ze_source_load(rt, slot, nullptr, nullptr, nullptr, 0, 0);
            char small[4];
            ze_last_error(rt, small, (int)in.ConsumeIntegralInRange(-1, 4));
            break;
        }
        case 21: {
            /* reads with odd sizes */
            const int max = pickInt(in, -2, 70);
            int overflow = 0;
            std::vector<ze_value_event> values(max > 0 && max < 4096 ? max : 1);
            std::vector<ze_view_event> views(values.size());
            std::vector<ze_log_line> lines(values.size());
            std::vector<ze_lane_sample> lanes(values.size());
            const int n = max > 0 && max < 4096 ? max : 0;
            ze_read_values(rt, values.data(), n, &overflow);
            ze_read_view(rt, views.data(), n, &overflow);
            ze_read_log(rt, lines.data(), n, &overflow);
            ze_read_lanes(rt, lanes.data(), n, &overflow);
            break;
        }
        case 22: {
            /* a second watch-off of everything, then the frames again */
            fuzz::check(ze_widget_watch(rt, slot, 0, 0, pickTimeout(in)), "ze_widget_watch");
            break;
        }
    }
}

} // namespace

FUZZ_TARGET(api)(const uint8_t *data, size_t size)
{
    setup();
    ze_runtime *rt = fuzz::runtime();
    FuzzedDataProvider in(data, size);
    for (int calls = 0; calls < 48 && in.remaining_bytes() > 0; calls++) {
        call(rt, in);
    }
    /* what was queued has run */
    char *json = nullptr;
    freeJson(fuzz::check(ze_pages(rt, 3, &json, fuzz::timeoutMs), "ze_pages"), json);
    fuzz::drain();
    return 0;
}
