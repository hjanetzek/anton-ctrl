/*
* Electra One MIDI Controller Firmware
* See COPYRIGHT file at the top of the source tree.
*
* This product includes software developed by the
* Electra One Project (http://electra.one/).
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.
*/

/**
 * @file CustomValueIds.cpp
 *
 * @brief The ids a preset gave the values of its Custom controls.
 */

#include "CustomValueIds.h"
#include "Pool.h"

#include <algorithm>
#include <cstring>
#include <vector>
#include <map>
#include "Control.h"

namespace
{
    struct Entry {
        const Control *control;
        const char *ids;
        /* the bytes of ids, which never read past them */
        size_t size;
        uint8_t count;
        /* the preset the control belongs to */
        const void *owner;
    };

    /* Sorted by the control's address, which does not move: a control lives
     * in a pool until the preset goes. */
    std::vector<Entry> entries;

    /* the ids' storage, one arena per preset, so one preset's can go
     * while another's stay (docs/per-preset-contexts.md) */
    std::map<const void *, Pool<char, 512>> arenas;

    const Entry *findEntry(const Control *control)
    {
        auto entry = std::lower_bound(
            entries.begin(),
            entries.end(),
            control,
            [](const Entry &e, const Control *c) { return (e.control < c); });

        return (((entry == entries.end()) || (entry->control != control))
                    ? nullptr
                    : &*entry);
    }
} // namespace

void CustomValueIds::set(const Control *control,
                         const char *packed,
                         size_t size,
                         uint8_t count)
{
    const void *owner = control ? (const void *)control->getPreset() : nullptr;
    char *ids = arenas[owner].allocate(size);

    if (!ids) {
        return;
    }

    memcpy(ids, packed, size);

    const Entry entry{ control, ids, size, count, owner };

    entries.insert(std::lower_bound(entries.begin(),
                                    entries.end(),
                                    entry,
                                    [](const Entry &a, const Entry &b) {
                                        return (a.control < b.control);
                                    }),
                   entry);
}

const char *CustomValueIds::get(const Control *control, uint8_t index)
{
    const Entry *entry = findEntry(control);

    if (!entry || (index >= entry->count)) {
        return (nullptr);
    }

    const char *id = entry->ids;
    const char *end = entry->ids + entry->size;

    for (uint8_t i = 0; i < index; i++) {
        id += strnlen(id, end - id) + 1;
        if (id >= end) {
            return (nullptr);
        }
    }

    return ((memchr(id, '\0', end - id) != nullptr) ? id : nullptr);
}

bool CustomValueIds::find(const Control *control,
                          const char *id,
                          uint8_t &index)
{
    const Entry *entry = findEntry(control);

    if (!entry) {
        return (false);
    }

    const char *candidate = entry->ids;
    const char *end = entry->ids + entry->size;

    for (uint8_t i = 0; (i < entry->count) && (candidate < end); i++) {
        const size_t length = strnlen(candidate, end - candidate);

        if ((length < (size_t)(end - candidate)) && (strcmp(candidate, id) == 0)) {
            index = i;
            return (true);
        }
        candidate += length + 1;
    }

    return (false);
}

void CustomValueIds::clear(const void *owner)
{
    entries.erase(std::remove_if(entries.begin(),
                                 entries.end(),
                                 [owner](const Entry &e) { return (e.owner == owner); }),
                  entries.end());
    if (entries.empty()) {
        entries.shrink_to_fit();
    }
    arenas.erase(owner);
}
