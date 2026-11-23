/**
 * @file luaContext.cpp
 *
 * @brief See luaContext.h.
 */

#include "luaContext.h"

namespace
{
PresetContext theContext;
}

PresetContext &foregroundContext(void)
{
    return (theContext);
}
