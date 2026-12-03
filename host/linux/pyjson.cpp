/*
 * pyjson.cpp - see pyjson.h. CPython's json module (Lib/json/decoder.py,
 * Modules/_json.c) and float repr (Python/pystrtod.c, mode 'r') are the
 * reference; tests/presetfiles_test.py compares the files written.
 */
#include "pyjson.h"

#include <algorithm>
#include <charconv>
#include <math.h>
#include <memory>
#include <stdio.h>
#include <string.h>
#include <unordered_map>

namespace pyjson
{

Value Value::string(const std::string &text)
{
    Value v;
    v.type = String;
    v.text = text;
    return v;
}

Value Value::integer(int64_t value)
{
    Value v;
    v.type = Int;
    v.text = std::to_string(value);
    return v;
}

Value Value::array(void)
{
    Value v;
    v.type = Array;
    return v;
}

Value Value::object(void)
{
    Value v;
    v.type = Object;
    return v;
}

const Value *Value::find(const std::string &key) const
{
    for (const Member &m : members) {
        if (m.first == key) {
            return &m.second;
        }
    }
    return nullptr;
}

Value *Value::find(const std::string &key)
{
    for (Member &m : members) {
        if (m.first == key) {
            return &m.second;
        }
    }
    return nullptr;
}

void Value::set(const std::string &key, Value value)
{
    if (Value *there = find(key)) {
        *there = std::move(value);
    } else {
        members.emplace_back(key, std::move(value));
    }
}

void Value::setDefault(const std::string &key, Value value)
{
    if (!find(key)) {
        members.emplace_back(key, std::move(value));
    }
}

Value Value::pop(const std::string &key)
{
    for (size_t i = 0; i < members.size(); i++) {
        if (members[i].first == key) {
            Value v = std::move(members[i].second);
            members.erase(members.begin() + (ptrdiff_t)i);
            return v;
        }
    }
    return Value();
}

/* --- UTF-8 --- */

namespace
{

/* the code point at text[*i] (WTF-8: surrogates allowed), *i past it; -1
 * for a malformed sequence */
long nextCodePoint(const std::string &text, size_t *i, bool surrogates)
{
    const unsigned char *s = (const unsigned char *)text.data();
    const size_t n = text.size();
    unsigned char c = s[*i];
    if (c < 0x80) {
        (*i)++;
        return c;
    }
    int length;
    long cp;
    long minimum;
    if (c >= 0xC2 && c <= 0xDF) {
        length = 2;
        cp = c & 0x1F;
        minimum = 0x80;
    } else if (c >= 0xE0 && c <= 0xEF) {
        length = 3;
        cp = c & 0x0F;
        minimum = 0x800;
    } else if (c >= 0xF0 && c <= 0xF4) {
        length = 4;
        cp = c & 0x07;
        minimum = 0x10000;
    } else {
        return -1;
    }
    if (*i + (size_t)length > n) {
        return -1;
    }
    for (int k = 1; k < length; k++) {
        unsigned char next = s[*i + (size_t)k];
        if ((next & 0xC0) != 0x80) {
            return -1;
        }
        cp = (cp << 6) | (next & 0x3F);
    }
    if (cp < minimum || cp > 0x10FFFF || (!surrogates && cp >= 0xD800 && cp <= 0xDFFF)) {
        return -1;
    }
    *i += (size_t)length;
    return cp;
}

void appendCodePoint(std::string *out, unsigned long cp)
{
    if (cp < 0x80) {
        *out += (char)cp;
    } else if (cp < 0x800) {
        *out += (char)(0xC0 | (cp >> 6));
        *out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        *out += (char)(0xE0 | (cp >> 12));
        *out += (char)(0x80 | ((cp >> 6) & 0x3F));
        *out += (char)(0x80 | (cp & 0x3F));
    } else {
        *out += (char)(0xF0 | (cp >> 18));
        *out += (char)(0x80 | ((cp >> 12) & 0x3F));
        *out += (char)(0x80 | ((cp >> 6) & 0x3F));
        *out += (char)(0x80 | (cp & 0x3F));
    }
}

} // namespace

bool validUtf8(const std::string &text)
{
    size_t i = 0;
    while (i < text.size()) {
        if (nextCodePoint(text, &i, false) < 0) {
            return false;
        }
    }
    return true;
}

bool encodableUtf8(const std::string &text)
{
    return validUtf8(text);
}

size_t characters(const std::string &text)
{
    size_t count = 0;
    for (unsigned char c : text) {
        count += (c & 0xC0) != 0x80;
    }
    return count;
}

/* --- reading --- */

namespace
{

/* nesting refused beyond this (Python before 3.12: at about 1000, its
 * recursion limit; newer ones go deeper, as far as their stack allows): a
 * level costs this parser about 300 bytes of the caller's stack, which may
 * be a small thread's (musl: 128 KiB). Presets and states nest less than
 * ten deep. */
const int maxDepth = 256;

struct Parser {
    const std::string &text;
    const char *s;
    size_t n;
    size_t pos = 0;
    bool wtf8;
    std::string error;

    Parser(const std::string &t, bool w) : text(t), s(t.data()), n(t.size()), wtf8(w) {}

    __attribute__((noinline)) bool fail(const std::string &message, size_t at)
    {
        if (!error.empty()) {
            return false;
        }
        /* Python's position: characters, lines from 1, columns from 1 */
        size_t chars = 0, line = 1, column = 1;
        for (size_t i = 0; i < at && i < n; i++) {
            if (((unsigned char)s[i] & 0xC0) == 0x80) {
                continue;
            }
            chars++;
            if (s[i] == '\n') {
                line++;
                column = 1;
            } else {
                column++;
            }
        }
        char where[96];
        snprintf(where, sizeof where, ": line %zu column %zu (char %zu)", line, column, chars);
        error = message + where;
        return false;
    }

    void skipSpace(void)
    {
        while (pos < n && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r')) {
            pos++;
        }
    }

    bool literal(const char *word)
    {
        size_t length = strlen(word);
        if (n - pos >= length && memcmp(s + pos, word, length) == 0) {
            pos += length;
            return true;
        }
        return false;
    }

    static int hexDigit(char c)
    {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        return -1;
    }

    /* four hex digits at at, or -1 */
    long hex4(size_t at)
    {
        if (at + 4 > n) {
            return -1;
        }
        long v = 0;
        for (size_t k = 0; k < 4; k++) {
            int d = hexDigit(s[at + k]);
            if (d < 0) {
                return -1;
            }
            v = v * 16 + d;
        }
        return v;
    }

    /* the string whose opening quote is at pos */
    __attribute__((noinline)) bool string(std::string *out)
    {
        const size_t begin = pos;
        pos++;
        for (;;) {
            size_t run = pos;
            while (run < n && s[run] != '"' && s[run] != '\\' && (unsigned char)s[run] >= 0x20) {
                run++;
            }
            out->append(s + pos, run - pos);
            pos = run;
            if (pos >= n) {
                return fail("Unterminated string starting at", begin);
            }
            char c = s[pos];
            if (c == '"') {
                pos++;
                return true;
            }
            if (c != '\\') {
                return fail("Invalid control character at", pos);
            }
            pos++;
            if (pos >= n) {
                return fail("Unterminated string starting at", begin);
            }
            c = s[pos];
            if (c != 'u') {
                static const char from[] = "\"\\/bfnrt";
                static const char to[] = "\"\\/\b\f\n\r\t";
                const char *which = strchr(from, c);
                if (!which || c == '\0') {
                    return fail(std::string("Invalid \\escape: '") + c + "'", pos - 1);
                }
                *out += to[which - from];
                pos++;
                continue;
            }
            /* \uXXXX: pos at the 'u' */
            long cp = hex4(pos + 1);
            if (cp < 0) {
                return fail("Invalid \\uXXXX escape", pos - 1);
            }
            size_t end = pos + 5;
            if (cp >= 0xD800 && cp <= 0xDBFF && end + 6 < n && s[end] == '\\' && s[end + 1] == 'u') {
                long low = hex4(end + 2);
                if (low < 0) {
                    return fail("Invalid \\uXXXX escape", end);
                }
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                    end += 6;
                }
            }
            appendCodePoint(out, (unsigned long)cp);
            pos = end;
        }
    }

    __attribute__((noinline)) bool number(Value *out)
    {
        const size_t begin = pos;
        size_t i = pos;
        if (i < n && s[i] == '-') {
            i++;
        }
        if (i < n && s[i] >= '1' && s[i] <= '9') {
            while (i < n && s[i] >= '0' && s[i] <= '9') {
                i++;
            }
        } else if (i < n && s[i] == '0') {
            i++;
        } else {
            return fail("Expecting value", begin);
        }
        const size_t integerEnd = i;
        bool isFloat = false;
        if (i + 1 < n && s[i] == '.' && s[i + 1] >= '0' && s[i + 1] <= '9') {
            isFloat = true;
            i += 2;
            while (i < n && s[i] >= '0' && s[i] <= '9') {
                i++;
            }
        }
        if (i < n && (s[i] == 'e' || s[i] == 'E')) {
            size_t e = i + 1;
            if (e < n && (s[e] == '+' || s[e] == '-')) {
                e++;
            }
            size_t digits = e;
            while (e < n && s[e] >= '0' && s[e] <= '9') {
                e++;
            }
            if (e > digits) {
                isFloat = true;
                i = e;
            }
        }
        pos = i;
        if (!isFloat) {
            out->type = Value::Int;
            size_t digits = integerEnd - begin - (s[begin] == '-' ? 1 : 0);
            if (digits > 4300) {
                return fail("Exceeds the limit (4300 digits) for integer string conversion",
                            begin);
            }
            out->text.assign(s + begin, integerEnd - begin);
            if (out->text == "-0") {
                out->text = "0";
            }
            return true;
        }
        out->type = Value::Float;
        double value = 0;
        auto result = std::from_chars(s + begin, s + i, value);
        if (result.ec == std::errc::result_out_of_range) {
            /* float() gives inf or 0.0 where from_chars refuses: the
             * decimal exponent of the first significant digit says which */
            long exponent = 0;
            size_t k = begin + (s[begin] == '-' ? 1 : 0);
            long firstDigit = 0;
            bool seen = false;
            long place = 0;
            for (; k < i && s[k] != 'e' && s[k] != 'E'; k++) {
                if (s[k] == '.') {
                    continue;
                }
                if (!seen && s[k] != '0') {
                    seen = true;
                    firstDigit = place;
                }
                place++;
            }
            long integerDigits = (long)(integerEnd - begin - (s[begin] == '-' ? 1 : 0));
            if (k < i) {
                const char *e = s + k + 1;
                bool negative = *e == '-';
                if (*e == '+' || *e == '-') {
                    e++;
                }
                for (; e < s + i; e++) {
                    exponent = exponent > 100000 ? exponent : exponent * 10 + (*e - '0');
                }
                exponent = negative ? -exponent : exponent;
            }
            long magnitude = exponent + integerDigits - firstDigit;
            value = magnitude > 0 ? HUGE_VAL : 0.0;
            if (s[begin] == '-') {
                value = -value;
            }
        } else if (result.ec != std::errc() || result.ptr != s + i) {
            return fail("Expecting value", begin);
        }
        out->number = value;
        return true;
    }

    bool value(Value *out, int depth)
    {
        if (depth > maxDepth) {
            return fail("maximum recursion depth exceeded", pos);
        }
        if (pos >= n) {
            return fail("Expecting value", pos);
        }
        char c = s[pos];
        switch (c) {
            case '"':
                out->type = Value::String;
                return string(&out->text);
            case '{':
                return object(out, depth);
            case '[':
                return array(out, depth);
            case 'n':
                if (literal("null")) {
                    out->type = Value::Null;
                    return true;
                }
                break;
            case 't':
                if (literal("true")) {
                    out->type = Value::Bool;
                    out->boolean = true;
                    return true;
                }
                break;
            case 'f':
                if (literal("false")) {
                    out->type = Value::Bool;
                    out->boolean = false;
                    return true;
                }
                break;
            case 'N':
                if (literal("NaN")) {
                    out->type = Value::Float;
                    out->number = NAN;
                    return true;
                }
                break;
            case 'I':
                if (literal("Infinity")) {
                    out->type = Value::Float;
                    out->number = HUGE_VAL;
                    return true;
                }
                break;
            case '-':
                if (literal("-Infinity")) {
                    out->type = Value::Float;
                    out->number = -HUGE_VAL;
                    return true;
                }
                return number(out);
            default:
                if (c >= '0' && c <= '9') {
                    return number(out);
                }
        }
        return fail("Expecting value", pos);
    }

    /* the member just parsed (the last) when its key came before: its value
     * into the first one's place, the last dropped */
    static __attribute__((noinline)) void
    duplicate(Value *out, std::unique_ptr<std::unordered_map<std::string, size_t>> *index)
    {
        std::vector<Member> &members = out->members;
        const size_t last = members.size() - 1;
        const std::string &key = members[last].first;
        if (!*index && last >= 16) {
            index->reset(new std::unordered_map<std::string, size_t>());
            for (size_t i = 0; i < last; i++) {
                (*index)->emplace(members[i].first, i);
            }
        }
        size_t earlier = last;
        if (*index) {
            auto found = (*index)->find(key);
            if (found != (*index)->end()) {
                earlier = found->second;
            } else {
                (*index)->emplace(key, last);
            }
        } else {
            for (size_t i = 0; i < last; i++) {
                if (members[i].first == key) {
                    earlier = i;
                    break;
                }
            }
        }
        if (earlier != last) {
            members[earlier].second = std::move(members[last].second);
            members.pop_back();
        }
    }

    __attribute__((noinline)) bool object(Value *out, int depth)
    {
        out->type = Value::Object;
        pos++;
        skipSpace();
        if (pos < n && s[pos] == '}') {
            pos++;
            return true;
        }
        /* duplicate keys: the first one's place, the last one's value (an
         * index once the object is large) */
        std::unique_ptr<std::unordered_map<std::string, size_t>> index;
        for (;;) {
            if (pos >= n || s[pos] != '"') {
                return fail("Expecting property name enclosed in double quotes", pos);
            }
            /* parsed in place (no copy on this function's stack, which a
             * nesting level costs) */
            out->members.emplace_back();
            if (!string(&out->members.back().first)) {
                return false;
            }
            skipSpace();
            if (pos >= n || s[pos] != ':') {
                return fail("Expecting ':' delimiter", pos);
            }
            pos++;
            skipSpace();
            if (!value(&out->members.back().second, depth + 1)) {
                return false;
            }
            duplicate(out, &index);
            skipSpace();
            if (pos < n && s[pos] == '}') {
                pos++;
                return true;
            }
            if (pos >= n || s[pos] != ',') {
                return fail("Expecting ',' delimiter", pos);
            }
            pos++;
            skipSpace();
        }
    }

    __attribute__((noinline)) bool array(Value *out, int depth)
    {
        out->type = Value::Array;
        pos++;
        skipSpace();
        if (pos < n && s[pos] == ']') {
            pos++;
            return true;
        }
        for (;;) {
            out->items.emplace_back();
            if (!value(&out->items.back(), depth + 1)) {
                return false;
            }
            skipSpace();
            if (pos < n && s[pos] == ']') {
                pos++;
                return true;
            }
            if (pos >= n || s[pos] != ',') {
                return fail("Expecting ',' delimiter", pos);
            }
            pos++;
            skipSpace();
        }
    }
};

} // namespace

bool parse(const std::string &text, Value *out, std::string *error, bool wtf8)
{
    Parser p(text, wtf8);
    *out = Value();
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        *error = "Unexpected UTF-8 BOM (decode using utf-8-sig): line 1 column 1 (char 0)";
        return false;
    }
    p.skipSpace();
    if (!p.value(out, 0)) {
        *error = p.error;
        return false;
    }
    p.skipSpace();
    if (p.pos != p.n) {
        p.fail("Extra data", p.pos);
        *error = p.error;
        return false;
    }
    return true;
}

/* --- writing --- */

std::string floatRepr(double x)
{
    if (x == 0) {
        return signbit(x) ? "-0.0" : "0.0";
    }
    /* repr's names; to_chars writes no exponent for them, and the digits
     * below were looked for up to an 'e' that is not there (a stack buffer
     * read past its end: eproj's round() of an Infinity; tests/fuzz) */
    if (isnan(x)) {
        return "nan";
    }
    if (isinf(x)) {
        return x > 0 ? "inf" : "-inf";
    }
    char buffer[64];
    auto result = std::to_chars(buffer, buffer + sizeof buffer, x, std::chars_format::scientific);
    std::string scientific(buffer, result.ptr);
    std::string sign;
    size_t i = 0;
    if (scientific[0] == '-') {
        sign = "-";
        i = 1;
    }
    size_t e = scientific.find('e');
    std::string digits;
    for (size_t k = i; k < e; k++) {
        if (scientific[k] != '.') {
            digits += scientific[k];
        }
    }
    const int decpt = atoi(scientific.c_str() + e + 1) + 1;
    const int count = (int)digits.size();
    std::string out = sign;
    if (decpt <= -4 || decpt > 16) {
        out += digits[0];
        if (count > 1) {
            out += "." + digits.substr(1);
        }
        int exponent = decpt - 1;
        char tail[16];
        snprintf(tail, sizeof tail, "e%c%02d", exponent < 0 ? '-' : '+', exponent < 0 ? -exponent : exponent);
        out += tail;
    } else if (decpt <= 0) {
        out += "0." + std::string((size_t)-decpt, '0') + digits;
    } else if (decpt >= count) {
        out += digits + std::string((size_t)(decpt - count), '0') + ".0";
    } else {
        out += digits.substr(0, (size_t)decpt) + "." + digits.substr((size_t)decpt);
    }
    return out;
}

namespace
{

void dumpString(std::string *out, const std::string &text)
{
    static const char hex[] = "0123456789abcdef";
    *out += '"';
    size_t i = 0;
    while (i < text.size()) {
        unsigned char c = (unsigned char)text[i];
        if (c >= 0x20 && c <= 0x7E && c != '"' && c != '\\') {
            *out += (char)c;
            i++;
            continue;
        }
        long cp = nextCodePoint(text, &i, true);
        if (cp < 0) {
            /* not from parse: a byte as it is (never happens) */
            cp = c;
            i++;
        }
        switch (cp) {
            case '"':
                *out += "\\\"";
                continue;
            case '\\':
                *out += "\\\\";
                continue;
            case '\b':
                *out += "\\b";
                continue;
            case '\f':
                *out += "\\f";
                continue;
            case '\n':
                *out += "\\n";
                continue;
            case '\r':
                *out += "\\r";
                continue;
            case '\t':
                *out += "\\t";
                continue;
        }
        auto unit = [&](unsigned long u) {
            *out += "\\u";
            *out += hex[(u >> 12) & 15];
            *out += hex[(u >> 8) & 15];
            *out += hex[(u >> 4) & 15];
            *out += hex[u & 15];
        };
        if (cp >= 0x10000) {
            unsigned long v = (unsigned long)cp - 0x10000;
            unit(0xD800 | (v >> 10));
            unit(0xDC00 | (v & 0x3FF));
        } else {
            unit((unsigned long)cp);
        }
    }
    *out += '"';
}

void dumpTo(std::string *out, const Value &v, bool sortKeys)
{
    switch (v.type) {
        case Value::Null:
            *out += "null";
            return;
        case Value::Bool:
            *out += v.boolean ? "true" : "false";
            return;
        case Value::Int:
            *out += v.text;
            return;
        case Value::Float:
            if (isnan(v.number)) {
                *out += "NaN";
            } else if (isinf(v.number)) {
                *out += v.number > 0 ? "Infinity" : "-Infinity";
            } else {
                *out += floatRepr(v.number);
            }
            return;
        case Value::String:
            dumpString(out, v.text);
            return;
        case Value::Array: {
            *out += '[';
            bool first = true;
            for (const Value &item : v.items) {
                if (!first) {
                    *out += ',';
                }
                first = false;
                dumpTo(out, item, sortKeys);
            }
            *out += ']';
            return;
        }
        case Value::Object: {
            *out += '{';
            std::vector<const Member *> order;
            order.reserve(v.members.size());
            for (const Member &m : v.members) {
                order.push_back(&m);
            }
            if (sortKeys) {
                /* str order is code point order: UTF-8 (and WTF-8) byte
                 * order */
                std::sort(order.begin(), order.end(),
                          [](const Member *a, const Member *b) { return a->first < b->first; });
            }
            bool first = true;
            for (const Member *m : order) {
                if (!first) {
                    *out += ',';
                }
                first = false;
                dumpString(out, m->first);
                *out += ':';
                dumpTo(out, m->second, sortKeys);
            }
            *out += '}';
            return;
        }
    }
}

} // namespace

std::string dump(const Value &value, bool sortKeys)
{
    std::string out;
    dumpTo(&out, value, sortKeys);
    return out;
}

/* --- Python semantics --- */

bool truthy(const Value &v)
{
    switch (v.type) {
        case Value::Null:
            return false;
        case Value::Bool:
            return v.boolean;
        case Value::Int:
            return v.text != "0";
        case Value::Float:
            return v.number != 0 || isnan(v.number);
        case Value::String:
            return !v.text.empty();
        case Value::Array:
            return !v.items.empty();
        case Value::Object:
            return !v.members.empty();
    }
    return false;
}

namespace
{

bool isNumber(const Value &v)
{
    return v.type == Value::Int || v.type == Value::Float || v.type == Value::Bool;
}

/* an integer's digits, a bool's 0/1 */
std::string integerText(const Value &v)
{
    return v.type == Value::Bool ? (v.boolean ? "1" : "0") : v.text;
}

bool numbersEqual(const Value &a, const Value &b)
{
    if (a.type != Value::Float && b.type != Value::Float) {
        return integerText(a) == integerText(b);
    }
    if (a.type == Value::Float && b.type == Value::Float) {
        return a.number == b.number;
    }
    const Value &f = a.type == Value::Float ? a : b;
    const Value &i = a.type == Value::Float ? b : a;
    if (!isfinite(f.number) || f.number != floor(f.number)) {
        return false;
    }
    /* the float's exact integer digits */
    char buffer[400];
    auto result = std::to_chars(buffer, buffer + sizeof buffer, f.number, std::chars_format::fixed, 0);
    std::string digits(buffer, result.ptr);
    if (digits == "-0") {
        digits = "0";
    }
    return digits == integerText(i);
}

} // namespace

bool equal(const Value &a, const Value &b)
{
    if (isNumber(a) && isNumber(b)) {
        return numbersEqual(a, b);
    }
    if (a.type != b.type) {
        return false;
    }
    switch (a.type) {
        case Value::Null:
            return true;
        case Value::String:
            return a.text == b.text;
        case Value::Array:
            if (a.items.size() != b.items.size()) {
                return false;
            }
            for (size_t i = 0; i < a.items.size(); i++) {
                if (!equal(a.items[i], b.items[i])) {
                    return false;
                }
            }
            return true;
        case Value::Object:
            if (a.members.size() != b.members.size()) {
                return false;
            }
            for (const Member &m : a.members) {
                const Value *other = b.find(m.first);
                if (!other || !equal(m.second, *other)) {
                    return false;
                }
            }
            return true;
        default:
            return false;
    }
}

namespace
{

bool parseInt64(const std::string &digits, int64_t *out)
{
    const char *begin = digits.data();
    const char *end = begin + digits.size();
    auto result = std::from_chars(begin, end, *out);
    return result.ec == std::errc() && result.ptr == end;
}

} // namespace

int64_t toInt(const Value &v)
{
    int64_t out = 0;
    switch (v.type) {
        case Value::Bool:
            return v.boolean ? 1 : 0;
        case Value::Int:
            if (!parseInt64(v.text, &out)) {
                throw Error("integer " + v.text + " out of range");
            }
            return out;
        case Value::Float:
            if (!isfinite(v.number)) {
                throw Error("cannot convert float " + repr(v) + " to integer");
            }
            if (fabs(v.number) >= 9.2e18) {
                throw Error("integer " + repr(v) + " out of range");
            }
            return (int64_t)v.number;
        case Value::String: {
            /* int(str): blanks around, a sign, digits with single
             * underscores between them */
            const std::string &t = v.text;
            size_t i = 0, end = t.size();
            auto blank = [](char c) {
                return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
            };
            while (i < end && blank(t[i])) {
                i++;
            }
            while (end > i && blank(t[end - 1])) {
                end--;
            }
            std::string digits;
            if (i < end && (t[i] == '+' || t[i] == '-')) {
                if (t[i] == '-') {
                    digits += '-';
                }
                i++;
            }
            bool valid = i < end;
            bool lastDigit = false;
            for (; i < end && valid; i++) {
                if (t[i] >= '0' && t[i] <= '9') {
                    digits += t[i];
                    lastDigit = true;
                } else if (t[i] == '_' && lastDigit && i + 1 < end) {
                    lastDigit = false;
                } else {
                    valid = false;
                }
            }
            if (!valid || !lastDigit || !parseInt64(digits, &out)) {
                throw Error("invalid literal for int() with base 10: " + repr(v));
            }
            return out;
        }
        default:
            throw Error("int() argument must be a string or a number, not " + repr(v));
    }
}

std::string repr(const Value &v)
{
    switch (v.type) {
        case Value::Null:
            return "None";
        case Value::Bool:
            return v.boolean ? "True" : "False";
        case Value::Float:
            if (isnan(v.number)) {
                return "nan";
            }
            if (isinf(v.number)) {
                return v.number > 0 ? "inf" : "-inf";
            }
            return floatRepr(v.number);
        case Value::String:
            return "'" + v.text + "'";
        default:
            return dump(v);
    }
}

} // namespace pyjson
