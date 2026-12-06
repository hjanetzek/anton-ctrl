/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*/

/**
 * @file Faces.h
 *
 * @brief The faces the build draws with: Fonts.h, or with ANTON_OPEN_FONTS
 * (the host build's default) FontsOpen.h, the same faces cut from open
 * typefaces with the same cells, baselines and advances
 * (tools/makefont/makefont.py --open). Include this rather than either.
 */

#pragma once

#ifdef ANTON_OPEN_FONTS
#include "FontsOpen.h"
#else
#include "Fonts.h"
#endif
