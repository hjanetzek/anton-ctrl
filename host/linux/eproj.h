/*
 * eproj.h - an editor project (.eproj) as an mk2 preset (.epr): the C++
 * port of tools/eproj_convert.py's convert() (its docstring has the
 * layout rules), for load.cpp. The preset written from it
 * (pyjson::dump) is byte for byte the tool's (tests/presetfiles_test.py).
 */
#pragma once

#include "pyjson.h"

#include <string>

/* the project's mk2 preset (its mk2 layout, else its mini one; the older
 * format by its tiles' slot ids); throws pyjson::Error where the tool fails
 * (EprojRefused for the tool's own refusal, "the project has no mini layout
 * with controls"; the others where Python raises) */
pyjson::Value eprojConvert(const pyjson::Value &project);

/* the conversion was refused by the tool itself (SystemExit), not by a
 * Python error */
struct EprojRefused : pyjson::Error {
    using pyjson::Error::Error;
};
