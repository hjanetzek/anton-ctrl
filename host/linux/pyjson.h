/*
 * pyjson.h - JSON as Python's json module reads and writes it, for the
 * card's files the C++ ports of tools/load_preset.py, tools/eproj_convert.py
 * and tools/state_tool.py restore stage (presetfiles.cpp, eproj.cpp): the files
 * must come out byte for byte as the tools write them
 * (tests/presetfiles_test.py), so this is not a general JSON library but
 * json.loads and json.dumps(separators=(",", ":")) of CPython:
 *
 *   - objects keep their keys in order; a duplicate key keeps the first
 *     one's place and the last one's value (a dict built from the pairs);
 *   - integers are kept as their digits (Python's are unbounded; "-0" is
 *     0); more than 4300 digits are refused, as int() does;
 *   - other numbers are doubles, written as repr(float) does (the shortest
 *     digits that read back, "1e-05", "1e+16", "100.0"); NaN, Infinity and
 *     -Infinity are read and written as Python does;
 *   - strings are UTF-8 with lone surrogates (from "\ud800") kept as their
 *     three-byte form (WTF-8); written ensure_ascii (every character
 *     outside ' '-'~' as \u, lower-case hex), as json.dumps does by
 *     default;
 *   - nesting deeper than 256 is refused (Python refuses at about 1000
 *     before 3.12, as deep as its stack allows from 3.12 on).
 *
 * The helpers follow Python's semantics where the tools rely on them:
 * truthiness, ==, int() and the dict operations get/setdefault/pop.
 * Nothing here touches the firmware or the host (also built into
 * build/presetfiles, the comparison test's driver).
 */
#pragma once

#include <stdint.h>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pyjson
{

struct Value;
using Member = std::pair<std::string, Value>;

struct Value {
    enum Type : uint8_t { Null, Bool, Int, Float, String, Array, Object };
    Type type = Null;
    bool boolean = false;
    double number = 0;           /* Float */
    std::string text;            /* Int: its digits; String: WTF-8 */
    std::vector<Value> items;    /* Array */
    std::vector<Member> members; /* Object, in order */

    Value() = default;
    static Value string(const std::string &text);
    static Value integer(int64_t value);
    static Value array(void);
    static Value object(void);

    bool isObject(void) const { return type == Object; }
    bool isArray(void) const { return type == Array; }
    bool isString(void) const { return type == String; }

    /* dict operations (the value is an object) */
    const Value *find(const std::string &key) const;
    Value *find(const std::string &key);
    bool has(const std::string &key) const { return find(key) != nullptr; }
    /* d[key] = value: in place when there, else appended */
    void set(const std::string &key, Value value);
    /* d.setdefault(key, value) */
    void setDefault(const std::string &key, Value value);
    /* d.pop(key, None): the value, or null when there was none */
    Value pop(const std::string &key);
};

/* what a conversion that Python would have failed on throws */
struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/* json.loads: false with *error (Python's wording, "Expecting value: line
 * 1 column 1 (char 0)") when it is not JSON. text: UTF-8 (strict, as a file
 * read with encoding="utf-8": check with validUtf8 first) or, wtf8, a
 * string from a JSON document (lone surrogates allowed). */
bool parse(const std::string &text, Value *out, std::string *error, bool wtf8 = false);
/* json.dumps(value, separators=(",", ":")) (sort_keys: also sort_keys=True) */
std::string dump(const Value &value, bool sortKeys = false);

/* bytes.decode("utf-8") would succeed (no overlong forms, no surrogates,
 * nothing above U+10FFFF) */
bool validUtf8(const std::string &text);
/* a string value as UTF-8 text for a file (str.encode("utf-8")): false when
 * it holds a lone surrogate */
bool encodableUtf8(const std::string &text);
/* the number of characters (code points) of a WTF-8 string */
size_t characters(const std::string &text);

/* bool(value) */
bool truthy(const Value &value);
/* a == b (1 == 1.0 == True; objects whatever their key order) */
bool equal(const Value &a, const Value &b);
/* int(value) as an int64; throws Error where Python's int() raises (or the
 * result does not fit) */
int64_t toInt(const Value &value);
/* repr(value), roughly (for messages) */
std::string repr(const Value &value);
/* repr(float(x)) as json.dumps writes it (NaN and the infinities as repr
 * names them, "nan", "inf", "-inf"; json.dumps's own names are dump's) */
std::string floatRepr(double x);

} // namespace pyjson
