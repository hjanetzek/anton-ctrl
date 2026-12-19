/*
 * load.cpp - see load.h: presetFilesLoad, timed and logged (the line of
 * its result and how long it took; a failure's reason).
 */
#include "load.h"
#include "hostapi.h"
#include "hostnumber.h"
#include "presetfiles.h"

#include <time.h>

static double secondsSince(const timespec &start)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)(now.tv_sec - start.tv_sec) + (now.tv_nsec - start.tv_nsec) / 1e9;
}

std::string loadPreset(const std::string &file, int slot, const std::string &lua,
                       const std::string &card, const std::string &eeprom,
                       const std::string &layout)
{
    timespec started;
    clock_gettime(CLOCK_MONOTONIC, &started);
    std::string note;
    std::string problem = presetFilesLoad(file, slot, lua, card, eeprom, &note, layout);
    if (problem.empty()) {
        hostLogf("host: %s (%s ms)", note.c_str(), hostFixed(secondsSince(started) * 1000, 1).c_str());
    } else {
        hostLogf("host: preset load failed: %s", problem.c_str());
    }
    return problem;
}
