/*
 * eproj.h - an editor project (.eproj) as a preset (.epr): the C++
 * port of tools/eproj_convert.py's convert() (its docstring has the
 * layout rules), for load.cpp. The preset written from it
 * (pyjson::dump) is byte for byte the tool's (tests/presetfiles_test.py).
 */
#pragma once

#include "pyjson.h"

#include <string>

/* the project's preset: layout "mk2" or "mini" its layout of that name, ""
 * or "auto" its mk2 layout when that has controls, else its mini one (the
 * tool's --layout); the older format by its tiles' slot ids, on the grid of
 * the project's own device. A mini layout's preset says "targetDevice":
 * "mini" (docs/mini-plan.md). Throws pyjson::Error where the tool fails
 * (EprojRefused for the tool's own refusal, "the project has no mini layout
 * with controls"; the others where Python raises) */
pyjson::Value eprojConvert(const pyjson::Value &project, const std::string &layout = "");

/* the conversion was refused by the tool itself (SystemExit), not by a
 * Python error */
struct EprojRefused : pyjson::Error {
    using pyjson::Error::Error;
};
