/*
 * eproj.cpp - see eproj.h. Follows tools/eproj_convert.py statement by
 * statement (convert, convert_v2, mk2_place, mini_bounds, mini_place,
 * mini_pot, project_is_mini, case), Python's
 * dict semantics included: a key set again keeps its place, setdefault
 * and pop as there. Where Python would raise (a tile that is not an
 * object, a span that is no number) this throws; the few inputs Python
 * would turn into something odd but valid (a float slot id: float
 * coordinates; a placement given as a four-character string) are refused
 * as well.
 */
#include "eproj.h"

#include <algorithm>
#include <map>
#include <math.h>
#include <unordered_map>

using pyjson::Error;
using pyjson::Value;

namespace
{

const char *const skipKeys[] = { "id",       "reference", "span",      "vspan",
                                 "primaryValue", "deviceId", "placement", "importOrder" };

bool skipped(const std::string &key)
{
    for (const char *k : skipKeys) {
        if (key == k) {
            return true;
        }
    }
    return false;
}

const Value &object(const Value &v, const char *what)
{
    if (!v.isObject()) {
        throw Error(std::string(what) + " is not an object: " + pyjson::repr(v));
    }
    return v;
}

/* d.get(key, fallback) */
Value get(const Value &d, const std::string &key, const Value &fallback = Value())
{
    const Value *found = object(d, "a value read with .get").find(key);
    return found ? *found : fallback;
}

/* d[key] */
const Value &at(const Value &d, const std::string &key)
{
    const Value *found = object(d, "a value read with []").find(key);
    if (!found) {
        throw Error("KeyError: '" + key + "'");
    }
    return *found;
}

/* a page's "detail": true (an Anton extension, pages.showDetail) passed
 * through when the project's page entry has it (tools/eproj_convert.py's
 * page_entry) */
void setDetail(Value &page, const Value &from)
{
    if (pyjson::truthy(get(from, "detail"))) {
        Value yes;
        yes.type = Value::Bool;
        yes.boolean = true;
        page.set("detail", yes);
    }
}

/* `for x in v`: a list's items; an empty string or dict iterates nothing
 * (any other string or dict would give characters or keys, which every
 * use here then fails on) */
std::vector<Value> iterate(const Value &v, const char *what)
{
    if (v.isArray()) {
        return v.items;
    }
    if ((v.isString() && v.text.empty()) || (v.isObject() && v.members.empty())) {
        return {};
    }
    throw Error(std::string(what) + " is not a list: " + pyjson::repr(v));
}

Value stringValue(const char *text)
{
    return Value::string(text);
}

/* int(tile.get(key) or fallback), kept to a sane range */
int64_t intOr(const Value &tile, const char *key, int64_t fallback)
{
    Value v = get(tile, key);
    int64_t n = pyjson::truthy(v) ? pyjson::toInt(v) : fallback;
    if (n > 1000000 || n < -1000000) {
        throw Error(std::string(key) + " " + std::to_string(n) + " out of range");
    }
    return n;
}

int64_t floorDiv(int64_t a, int64_t b)
{
    int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

int64_t floorMod(int64_t a, int64_t b)
{
    return a - floorDiv(a, b) * b;
}

/* a slot id for divmod: an int (a bool counts); a float would make float
 * coordinates, refused */
int64_t slotNumber(const Value &v)
{
    if (v.type != Value::Int && v.type != Value::Bool) {
        throw Error("slot id " + pyjson::repr(v) + " is not an integer");
    }
    int64_t n = pyjson::toInt(v);
    if (n > (int64_t)1 << 40 || n < -((int64_t)1 << 40)) {
        throw Error("slot id out of range");
    }
    return n;
}

Value ints(std::initializer_list<int64_t> values)
{
    Value a = Value::array();
    for (int64_t v : values) {
        a.items.push_back(Value::integer(v));
    }
    return a;
}

struct Placed {
    int64_t page = 0;
    Value bounds;
    bool hasCell = false;
    bool button = false; /* the mini's context buttons: ("button", column) */
    int64_t row = 0, column = 0;
};

bool isLabel(const Value &kind)
{
    return kind.isString() && kind.text == "label";
}

/* mk2_place: false where it answers None */
bool mk2Place(int64_t slot, const Value &tile, const Value &kind, Placed *out)
{
    const int64_t page = floorDiv(slot, 72), index = floorMod(slot, 72);
    const int64_t band = floorDiv(index, 6), column = floorMod(index, 6);
    const int64_t row = floorDiv(band, 2);
    const int64_t span = intOr(tile, "span", 1);
    const int64_t vspan = intOr(tile, "vspan", 0);
    out->page = page + 1;
    if (isLabel(kind)) {
        const int64_t width = 158 + 167 * (span - 1);
        const int64_t height = vspan == 0 ? 16 : 90 * vspan - 9;
        out->bounds = ints({ 14 + 167 * column, 6 + 90 * row, width, height });
        return true;
    }
    if (floorMod(band, 2) == 0) {
        /* a control in a label band: not a place the editor uses */
        return false;
    }
    const int64_t width = 146 + 167 * (span - 1);
    const int64_t height = 56 + 90 * vspan;
    out->bounds = ints({ 20 + 167 * column, 28 + 90 * row, width, height });
    out->hasCell = true;
    out->row = row;
    out->column = column;
    return true;
}

/* Python's round(float) (half to even), as an int */
int64_t roundHalfEven(double x)
{
    if (!isfinite(x)) {
        throw Error("cannot round " + pyjson::floatRepr(x));
    }
    double r = nearbyint(x);
    if (fabs(r) > 9e15) {
        throw Error("a coordinate out of range");
    }
    return (int64_t)r;
}

const double miniSx = 1024.0 / 800.0, miniSy = 565.0 / 440.0;

Value scaled(int64_t x, int64_t y, int64_t w, int64_t h)
{
    return ints({ roundHalfEven((double)x * miniSx), roundHalfEven((double)y * miniSy),
                  roundHalfEven((double)w * miniSx), roundHalfEven((double)h * miniSy) });
}

/* mini_scaled: the Mini's pixels on the mk2 screen */
Value miniScaled(const Value &bounds)
{
    return scaled(pyjson::toInt(bounds.items[0]), pyjson::toInt(bounds.items[1]),
                  pyjson::toInt(bounds.items[2]), pyjson::toInt(bounds.items[3]));
}

/* mini_bounds: the place in the Mini's own pixels, false where it answers
 * None */
bool miniBounds(int64_t slot, const Value &tile, const Value &kind, Placed *out)
{
    const int64_t page = floorDiv(slot, 24), index = floorMod(slot, 24);
    const int64_t band = floorDiv(index, 4), column = floorMod(index, 4);
    const int64_t span = intOr(tile, "span", 1);
    const int64_t vspan = intOr(tile, "vspan", 0);
    out->page = page + 1;
    if (band == 5) { /* the context buttons */
        out->bounds = ints({ 277 + 130 * column, 363, 117, 51 });
        out->hasCell = true;
        out->button = true;
        out->column = column;
        return true;
    }
    const int64_t row = floorDiv(band, 2);
    const int64_t width = 175 + 196 * (span - 1);
    if (isLabel(kind)) {
        const int64_t height = vspan == 0 ? 16 : 162 * vspan - 9;
        out->bounds = ints({ 20 + 196 * column, 14 + 162 * row, width, height });
        return true;
    }
    if (floorMod(band, 2) == 0) {
        /* a control in a label band: not a place the editor uses */
        return false;
    }
    out->bounds = ints({ 20 + 196 * column, 36 + 162 * row, width, 122 + 162 * vspan });
    out->hasCell = true;
    out->row = row;
    out->column = column;
    return true;
}

bool miniPlace(int64_t slot, const Value &tile, const Value &kind, Placed *out)
{
    if (!miniBounds(slot, tile, kind, out)) {
        return false;
    }
    out->bounds = miniScaled(out->bounds);
    return true;
}

/* mini_pot: 1-4 the upper row, 5-8 the lower, 9-12 the context buttons */
int64_t miniPot(const Placed &placed)
{
    return placed.button ? 9 + placed.column : 4 * placed.row + placed.column + 1;
}

/* project_is_mini: an older project's device, its layout's (targetDevice,
 * or tagetDevice), else its own */
bool projectIsMini(const Value &project)
{
    const Value mini = stringValue("mini");
    const Value layout = get(project, "layout");
    if (layout.isObject()) {
        Value device = get(layout, "targetDevice");
        if (!pyjson::truthy(device)) {
            device = get(layout, "tagetDevice");
        }
        if (pyjson::truthy(device)) {
            return pyjson::equal(device, mini);
        }
    }
    return pyjson::equal(get(project, "targetDevice"), mini);
}

/* str.upper() for the scripts the editor's names use (Latin, Greek,
 * Cyrillic); other characters are left as they are */
std::string upper(const std::string &text)
{
    std::string out;
    size_t i = 0;
    auto put = [&out](unsigned long cp) {
        if (cp < 0x80) {
            out += (char)cp;
        } else if (cp < 0x800) {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    };
    while (i < text.size()) {
        unsigned char c = (unsigned char)text[i];
        if (c < 0x80) {
            out += (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
            i++;
            continue;
        }
        /* two- and three-byte forms; longer ones (and anything odd)
         * copied */
        unsigned long cp;
        size_t length;
        if ((c & 0xE0) == 0xC0 && i + 1 < text.size()) {
            cp = ((c & 0x1Fu) << 6) | (text[i + 1] & 0x3F);
            length = 2;
        } else {
            size_t start = i++;
            while (i < text.size() && ((unsigned char)text[i] & 0xC0) == 0x80) {
                i++;
            }
            out.append(text, start, i - start);
            continue;
        }
        i += length;
        if (cp == 0xDF) {
            out += "SS";
        } else if (cp == 0xB5) {
            put(0x39C);
        } else if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7) {
            put(cp - 0x20);
        } else if (cp == 0xFF) {
            put(0x178);
        } else if (cp == 0x131) {
            put('I');
        } else if (cp == 0x17F) {
            put('S');
        } else if (cp == 0x149) {
            put(0x2BC);
            put('N');
        } else if ((cp >= 0x100 && cp <= 0x137) || (cp >= 0x14A && cp <= 0x177)) {
            put(cp & 1 ? cp - 1 : cp);
        } else if ((cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17E)) {
            put(cp & 1 ? cp : cp - 1);
        } else if (cp == 0x3C2) {
            put(0x3A3);
        } else if (cp >= 0x3B1 && cp <= 0x3CB) {
            put(cp - 0x20);
        } else if (cp >= 0x430 && cp <= 0x44F) {
            put(cp - 0x20);
        } else if (cp >= 0x450 && cp <= 0x45F) {
            put(cp - 0x50);
        } else {
            put(cp);
        }
    }
    return out;
}

struct Converter {
    bool upperCase = false;
    Value overlays = Value::array();
    std::map<std::string, int64_t> overlayIds;
    Value controls = Value::array();
    Value groups = Value::array();

    /* case(): older projects' names upper-cased */
    Value caseOf(const Value &name)
    {
        if (!upperCase) {
            return name;
        }
        if (!name.isString()) {
            throw Error("a name is not a string: " + pyjson::repr(name));
        }
        return Value::string(upper(name.text));
    }

    int64_t overlayFor(const Value &items)
    {
        const std::string key = pyjson::dump(items, true);
        auto found = overlayIds.find(key);
        if (found != overlayIds.end()) {
            return found->second;
        }
        const int64_t id = (int64_t)overlays.items.size() + 1;
        overlayIds.emplace(key, id);
        Value overlay = Value::object();
        overlay.set("id", Value::integer(id));
        overlay.set("items", items);
        overlays.items.push_back(std::move(overlay));
        return id;
    }

    void addGroup(const Value &tile, int64_t page, const Value &bounds)
    {
        Value group = Value::object();
        group.set("id", at(tile, "reference"));
        group.set("pageId", Value::integer(page));
        group.set("name", caseOf(get(tile, "name", stringValue(""))));
        group.set("color", get(tile, "color", stringValue("FFFFFF")));
        group.set("bounds", bounds);
        groups.items.push_back(std::move(group));
    }

    /* the control's values with their inline lists as overlays (v2: the
     * items without their "index") */
    void overlayValues(Value &control, bool dropIndex)
    {
        const Value *list = control.find("values");
        Value values = Value::array();
        for (const Value &item : iterate(list ? *list : Value::array(), "values")) {
            Value value = object(item, "a value");
            Value items = value.pop("textValues");
            if (pyjson::truthy(items)) {
                if (dropIndex) {
                    Value stripped = Value::array();
                    for (const Value &entry : iterate(items, "textValues")) {
                        Value copy = Value::object();
                        for (const pyjson::Member &m : object(entry, "a list item").members) {
                            if (m.first != "index") {
                                copy.members.push_back(m);
                            }
                        }
                        stripped.items.push_back(std::move(copy));
                    }
                    items = std::move(stripped);
                }
                value.set("overlayId", Value::integer(overlayFor(items)));
            }
            values.items.push_back(std::move(value));
        }
        if (!values.items.empty()) {
            control.set("values", std::move(values));
        }
    }

    Value devices(const Value &project)
    {
        Value out = Value::array();
        for (const Value &d : iterate(get(project, "devices", Value::array()), "devices")) {
            Value device = Value::object();
            for (const pyjson::Member &m : object(d, "a device").members) {
                if (m.first != "instrumentId") {
                    device.members.push_back(m);
                }
            }
            out.items.push_back(std::move(device));
        }
        return out;
    }
};

/* the sort keys of sorted(..., key=...): numbers (as Python compares
 * them) */
bool numericLess(const Value &a, const Value &b)
{
    auto isInt = [](const Value &v) { return v.type == Value::Int || v.type == Value::Bool; };
    if (isInt(a) && isInt(b)) {
        return pyjson::toInt(a) < pyjson::toInt(b);
    }
    auto asDouble = [&](const Value &v) {
        return v.type == Value::Float ? v.number : (double)pyjson::toInt(v);
    };
    return asDouble(a) < asDouble(b);
}

void checkSortKey(const Value &v)
{
    if ((v.type != Value::Int && v.type != Value::Bool && v.type != Value::Float)
        || (v.type == Value::Float && isnan(v.number))) {
        throw Error("a sort key is not a number: " + pyjson::repr(v));
    }
    if (v.type == Value::Int) {
        pyjson::toInt(v);
    }
}

/* list(own) == bounds for the tile's stored bounds (truthy): a list
 * compared item by item; a string's characters or a dict's keys are never
 * a bounds list of ints */
bool sameBounds(const Value &own, const Value &bounds)
{
    if (own.isArray()) {
        return pyjson::equal(own, bounds);
    }
    if (own.isString() || own.isObject()) {
        return false;
    }
    throw Error("bounds " + pyjson::repr(own) + " is not iterable");
}

Value convertV2(const Value &project, Converter &cv)
{
    const bool mini = projectIsMini(project);
    std::vector<Value> tiles = iterate(get(project, "tiles", Value::array()), "tiles");
    std::vector<Value> keys;
    for (const Value &t : tiles) {
        Value key = get(t, "slotId");
        if (!pyjson::truthy(key)) {
            key = Value::integer(0);
        }
        checkSortKey(key);
        keys.push_back(key);
    }
    std::vector<size_t> order(tiles.size());
    for (size_t i = 0; i < order.size(); i++) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) { return numericLess(keys[a], keys[b]); });
    for (size_t i : order) {
        const Value &tile = tiles[i];
        const Value *slotId = tile.find("slotId");
        if (!tile.has("reference") || !slotId || slotId->type == Value::Null) {
            continue;
        }
        const Value kind = get(tile, "type");
        Placed placed;
        const int64_t slotValue = slotNumber(*slotId);
        bool place = mini ? miniBounds(slotValue, tile, kind, &placed)
                          : mk2Place(slotValue, tile, kind, &placed);
        const Value own = get(tile, "bounds");
        if (!place) {
            continue;
        }
        const bool stale = pyjson::truthy(own) && !sameBounds(own, placed.bounds);
        if (mini) {
            placed.bounds = miniScaled(placed.bounds);
        }
        if (isLabel(kind)) {
            cv.addGroup(tile, placed.page, placed.bounds);
            continue;
        }
        Value control = Value::object();
        control.set("id", at(tile, "reference"));
        for (const pyjson::Member &m : tile.members) {
            if (!skipped(m.first) && m.first != "slotId" && m.first != "categoryId") {
                control.set(m.first, m.second);
            }
        }
        if (stale) {
            control.pop("inputs");
            control.pop("controlSetId");
        }
        if (Value *name = control.find("name")) {
            if (name->isString()) {
                *name = cv.caseOf(*name);
            }
        }
        control.setDefault("color", stringValue("FFFFFF"));
        control.set("bounds", placed.bounds);
        control.set("pageId", Value::integer(placed.page));
        int64_t pot;
        if (mini) {
            control.setDefault("controlSetId", Value::integer(1));
            pot = miniPot(placed);
        } else {
            control.setDefault("controlSetId", Value::integer(floorDiv(placed.row, 2) + 1));
            pot = 6 * floorMod(placed.row, 2) + placed.column + 1;
        }
        const Value *values = control.find("values");
        if (!control.has("inputs") && values && pyjson::truthy(*values)) {
            Value input = Value::object();
            input.set("potId", Value::integer(pot));
            Value primary = get(tile, "primaryValue");
            input.set("valueId", pyjson::truthy(primary) ? primary : stringValue("value"));
            Value inputs = Value::array();
            inputs.items.push_back(std::move(input));
            control.set("inputs", std::move(inputs));
        }
        cv.overlayValues(control, true);
        cv.controls.items.push_back(std::move(control));
    }

    Value pages = Value::array();
    for (const Value &p : iterate(get(project, "pages", Value::array()), "pages")) {
        Value page = Value::object();
        page.set("id", at(p, "id"));
        page.set("name", get(p, "name", stringValue("")));
        setDetail(page, p);
        pages.items.push_back(std::move(page));
    }
    Value preset = Value::object();
    preset.set("version", Value::integer(2));
    preset.set("name", get(project, "name", stringValue("")));
    preset.set("projectId", get(project, "id", stringValue("")));
    if (mini) {
        preset.set("targetDevice", stringValue("mini"));
    }
    preset.set("pages", std::move(pages));
    preset.set("groups", std::move(cv.groups));
    preset.set("devices", cv.devices(project));
    preset.set("overlays", std::move(cv.overlays));
    preset.set("controls", std::move(cv.controls));
    return preset;
}

/* a dict key (hashable: 1, 1.0 and True are one key) */
std::string hashKey(const Value &v)
{
    switch (v.type) {
        case Value::Null:
            return "n";
        case Value::String:
            return "s" + v.text;
        case Value::Bool:
        case Value::Int:
            return "i" + (v.type == Value::Bool ? std::string(v.boolean ? "1" : "0") : v.text);
        case Value::Float: {
            if (isfinite(v.number) && v.number == floor(v.number) && fabs(v.number) < 9e15) {
                return "i" + std::to_string((int64_t)v.number);
            }
            /* NaN is never found again; a huge integral float is not one
             * of the ints the files use */
            return "f" + pyjson::repr(v);
        }
        default:
            throw Error("unhashable type: " + pyjson::repr(v));
    }
}

} // namespace

pyjson::Value eprojConvert(const pyjson::Value &project, const std::string &layoutWanted)
{
    object(project, "the project");
    Converter cv;
    cv.upperCase = !project.has("presetVersion");
    const Value schema = get(project, "schemaVersion");
    if (!pyjson::truthy(get(project, "layouts")) || pyjson::equal(schema, Value::integer(2))) {
        return convertV2(project, cv);
    }
    /* {l["targetDevice"]: l}: the last of each name */
    std::map<std::string, Value> layouts;
    for (const Value &l : iterate(get(project, "layouts", Value::array()), "layouts")) {
        const Value device = at(l, "targetDevice");
        hashKey(device);
        if (device.isString()) {
            layouts[device.text] = l;
        }
    }
    std::string layoutName = layoutWanted;
    if (layoutName.empty() || layoutName == "auto") {
        layoutName = "mini";
        auto mk2 = layouts.find("mk2");
        if (mk2 != layouts.end() && pyjson::truthy(get(mk2->second, "slots"))) {
            layoutName = "mk2";
        }
    }
    auto chosen = layouts.find(layoutName);
    if (chosen == layouts.end() || !pyjson::truthy(chosen->second)
        || !pyjson::truthy(get(chosen->second, "slots"))) {
        throw EprojRefused("the project has no " + layoutName + " layout with controls");
    }
    const Value &layout = chosen->second;
    const bool isMk2 = layoutName == "mk2";

    std::vector<Value> tileList;
    std::unordered_map<std::string, size_t> tiles;
    for (const Value &t : iterate(get(project, "tiles", Value::array()), "tiles")) {
        std::string key = hashKey(at(t, "id"));
        auto found = tiles.find(key);
        if (found != tiles.end()) {
            tileList[found->second] = t;
        } else {
            tiles.emplace(key, tileList.size());
            tileList.push_back(t);
        }
    }

    std::vector<Value> slots = iterate(at(layout, "slots"), "slots");
    std::vector<Value> keys;
    for (const Value &s : slots) {
        keys.push_back(at(s, "id"));
        checkSortKey(keys.back());
    }
    std::vector<size_t> order(slots.size());
    for (size_t i = 0; i < order.size(); i++) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) { return numericLess(keys[a], keys[b]); });

    for (size_t i : order) {
        const Value &slot = slots[i];
        const Value ref = get(slot, "tile", Value::object());
        const Value *tile = &ref;
        if (pyjson::equal(get(ref, "type"), stringValue("ref"))) {
            auto found = tiles.find(hashKey(get(ref, "tileId")));
            if (found != tiles.end()) {
                tile = &tileList[found->second];
            }
        }
        if (!pyjson::truthy(*tile) || !object(*tile, "a tile").has("reference")) {
            continue;
        }
        const Value kind = get(*tile, "type");
        Placed placed;
        const int64_t slotId = slotNumber(at(slot, "id"));
        if (!(isMk2 ? mk2Place(slotId, *tile, kind, &placed)
                    : miniPlace(slotId, *tile, kind, &placed))) {
            continue;
        }
        /* a tile resized by hand carries its own bounds (in the layout's
         * coordinates) */
        Value placement = get(*tile, "placement");
        if (!pyjson::truthy(placement)) {
            placement = Value::object();
        }
        const Value own = get(placement, "bounds");
        if (pyjson::truthy(own)) {
            size_t length;
            if (own.isArray()) {
                length = own.items.size();
            } else if (own.isString()) {
                length = pyjson::characters(own.text);
            } else if (own.isObject()) {
                length = own.members.size();
            } else {
                throw Error("placement bounds " + pyjson::repr(own) + " has no len()");
            }
            if (length == 4) {
                if (!own.isArray()) {
                    throw Error("placement bounds " + pyjson::repr(own) + " is not a list");
                }
                if (isMk2) {
                    placed.bounds = own;
                } else {
                    Value b = Value::array();
                    const double factors[4][2] = { { 1024, 800 }, { 565, 440 }, { 1024, 800 },
                                                   { 565, 440 } };
                    for (size_t k = 0; k < 4; k++) {
                        const Value &n = own.items[k];
                        double x;
                        if (n.type == Value::Float) {
                            x = n.number * factors[k][0] / factors[k][1];
                        } else if (n.type == Value::Int || n.type == Value::Bool) {
                            /* int * int / int: the exact quotient rounded */
                            int64_t product = pyjson::toInt(n);
                            if (product > ((int64_t)1 << 42) || product < -((int64_t)1 << 42)) {
                                throw Error("placement bounds out of range");
                            }
                            x = (double)(product * (int64_t)factors[k][0]) / factors[k][1];
                        } else {
                            throw Error("placement bounds " + pyjson::repr(own)
                                        + " are not numbers");
                        }
                        b.items.push_back(Value::integer(roundHalfEven(x)));
                    }
                    placed.bounds = std::move(b);
                }
            }
        }
        if (isLabel(kind)) {
            cv.addGroup(*tile, placed.page, placed.bounds);
            continue;
        }
        Value control = Value::object();
        control.set("id", at(*tile, "reference"));
        for (const pyjson::Member &m : tile->members) {
            if (!skipped(m.first)) {
                control.set(m.first, m.second);
            }
        }
        if (Value *name = control.find("name")) {
            if (name->isString()) {
                *name = cv.caseOf(*name);
            }
        }
        control.setDefault("color", stringValue("FFFFFF"));
        control.set("bounds", placed.bounds);
        control.set("pageId", Value::integer(placed.page));
        int64_t pot = 0;
        if (isMk2) {
            control.set("controlSetId", Value::integer(floorDiv(placed.row, 2) + 1));
            pot = 6 * floorMod(placed.row, 2) + placed.column + 1;
        } else {
            control.set("controlSetId", Value::integer(1));
            pot = miniPot(placed);
        }
        const Value *values = control.find("values");
        if (!tile->has("inputs") && values && pyjson::truthy(*values)) {
            Value input = Value::object();
            input.set("potId", Value::integer(pot));
            Value primary = get(*tile, "primaryValue");
            input.set("valueId", pyjson::truthy(primary) ? primary : stringValue("value"));
            Value inputs = Value::array();
            inputs.items.push_back(std::move(input));
            control.set("inputs", std::move(inputs));
        }
        cv.overlayValues(control, false);
        if (Value *events = control.find("events")) {
            if (events->isArray()) {
                for (Value &event : events->items) {
                    if (!event.isObject()) {
                        throw Error("an event is not an object: " + pyjson::repr(event));
                    }
                    event.pop("mode");
                }
            } else {
                iterate(*events, "events");
            }
        }
        cv.controls.items.push_back(std::move(control));
    }

    /* the layout's pages by number */
    const Value pageMap = get(layout, "pages", Value::object());
    object(pageMap, "the layout's pages");
    std::vector<std::pair<int64_t, const Value *>> numbered;
    for (const pyjson::Member &m : pageMap.members) {
        numbered.emplace_back(pyjson::toInt(Value::string(m.first)), &m.second);
    }
    std::stable_sort(numbered.begin(), numbered.end(),
                     [](const auto &a, const auto &b) { return a.first < b.first; });
    Value pages = Value::array();
    for (const auto &entry : numbered) {
        Value page = Value::object();
        page.set("id", Value::integer(entry.first));
        page.set("name", get(*entry.second, "name", stringValue("")));
        setDetail(page, *entry.second);
        pages.items.push_back(std::move(page));
    }
    Value preset = Value::object();
    preset.set("version", Value::integer(3));
    preset.set("name", get(project, "name", stringValue("")));
    preset.set("projectId", get(project, "id", stringValue("")));
    preset.set("targetDevice", stringValue(isMk2 ? "mk2" : "mini"));
    preset.set("pages", std::move(pages));
    preset.set("groups", std::move(cv.groups));
    preset.set("devices", cv.devices(project));
    preset.set("overlays", std::move(cv.overlays));
    preset.set("controls", std::move(cv.controls));
    return preset;
}
