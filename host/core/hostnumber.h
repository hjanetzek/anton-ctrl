/*
 * hostnumber.h - floats as text and back without the locale: printf's
 * "%.Nf" and "%.Ng" and strtod, always with a '.', whatever the host
 * process's LC_NUMERIC (std::to_chars and std::from_chars are defined to
 * behave as in the C locale). anton-ctrl's own code formats and parses its
 * floats (JSON, stats, state, port maps, replies) only through these;
 * integers need nothing (no locale touches them). See hostlocale.h.
 */
#pragma once

#include <charconv>
#include <string>

/* printf("%.<precision>f", value) in the C locale */
inline std::string hostFixed(double value, int precision)
{
    char text[400];
    auto result = std::to_chars(text, text + sizeof text, value, std::chars_format::fixed, precision);
    return result.ec == std::errc() ? std::string(text, result.ptr) : std::string("0");
}

/* printf("%.<precision>g", value) in the C locale */
inline std::string hostGeneral(double value, int precision)
{
    char text[64];
    auto result = std::to_chars(text, text + sizeof text, value, std::chars_format::general, precision);
    return result.ec == std::errc() ? std::string(text, result.ptr) : std::string("0");
}

/* strtod in the C locale: leading blanks and a '+' skipped, *stop after the
 * number (begin when there was none, value then fallback) */
inline double hostParseDouble(const char *begin, const char *end, double fallback = 0,
                              const char **stop = nullptr)
{
    const char *p = begin;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    if (p < end && *p == '+') {
        p++;
    }
    double value = fallback;
    auto result = std::from_chars(p, end, value);
    if (result.ec == std::errc::invalid_argument) {
        if (stop) {
            *stop = begin;
        }
        return fallback;
    }
    if (stop) {
        *stop = result.ptr;
    }
    return value;
}

inline double hostParseDouble(const std::string &text, double fallback = 0)
{
    return hostParseDouble(text.data(), text.data() + text.size(), fallback);
}
