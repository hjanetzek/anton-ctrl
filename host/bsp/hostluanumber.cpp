/*
 * hostluanumber.cpp - the Lua's numbers without the locale
 * (firmware-mk1/lib/lua/luaconf.h, ANTON_HOST): tostring, .., tonumber, the
 * lexer's numerals and string.format's floats write and read a '.' whatever
 * the thread's LC_NUMERIC, so a script is right on any thread of any host
 * (Qt's setlocale(LC_ALL, "") under de_DE made tostring(0.5) "0,5").
 * tostring through std::to_chars; tonumber's strtod and string.format's
 * %a, %e, %f and %g (printf's flags and widths) in the C locale for the one
 * call (hostlocale.h).
 */
#include "../core/hostlocale.h" /* (host/core is not on the firmware's path) */

#include <charconv>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {

/* lua_number2str: printf(format, n) for LUA_NUMBER_FMT ("%.7g", "%.14g") */
int anton_lua_number2str(char *s, size_t size, const char *format, double n)
{
    int precision = 14;
    if (format[0] == '%' && format[1] == '.') {
        precision = atoi(format + 2);
    }
    auto result = std::to_chars(s, s + (size ? size - 1 : 0), n, std::chars_format::general,
                                precision);
    if (result.ec != std::errc() || size == 0) {
        /* (no room: printf's truncation, in the C locale) */
        HostCLocaleScope cLocale;
        return snprintf(s, size, format, n);
    }
    *result.ptr = '\0';
    return (int)(result.ptr - s);
}

/* lua_str2number and lua_strx2number: strtod (strtof for 32-bit floats,
 * single) in the C locale for the one call: its exact syntax (blanks, a sign,
 * decimal and 0x numerals, inf), overflow and *end */
double anton_lua_str2number(const char *s, char **end, int single)
{
    HostCLocaleScope cLocale;
    return single ? (double)strtof(s, end) : strtod(s, end);
}

/* string.format's floats (l_sprintffloat, lua_number2strx): format is one
 * conversion of a double, printf's in the C locale */
int anton_lua_format_float(char *s, size_t size, const char *format, double n)
{
    HostCLocaleScope cLocale;
    return snprintf(s, size, format, n);
}

} // extern "C"
