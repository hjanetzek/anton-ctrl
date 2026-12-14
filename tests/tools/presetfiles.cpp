/*
 * presetfiles.cpp - build/presetfiles: host/linux/presetfiles.h on the
 * command line, with the arguments, output and exit status of the Python
 * tools it ports, so tests/presetfiles_test.py can run both the same way:
 *
 *   build/presetfiles load FILE --card DIR [--slot N] [--lua FILE] [--eeprom PATH]
 *                     [--layout auto|mk2|mini]
 *       as tools/load_preset.py FILE ...: "slot S bank B" on stdout, the
 *       note or the complaint on stderr, exit 1 on failure
 *   build/presetfiles restore STATE.json --card DIR [--slot N]
 *       as tools/state_tool.py restore ...: a line per preset on stdout
 *
 * Also the place for a timing of the C++ path alone (--repeat N: the work
 * done N times, the mean on stderr).
 */
#include "presetfiles.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <time.h>

static int usage(void)
{
    fprintf(stderr, "usage: presetfiles load FILE --card DIR [--slot N] [--lua FILE] "
                    "[--eeprom PATH] [--layout auto|mk2|mini] [--repeat N]\n"
                    "       presetfiles restore STATE --card DIR [--slot N] [--repeat N]\n");
    return 2;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        return usage();
    }
    const std::string command = argv[1];
    const std::string file = argv[2];
    std::string card, lua, eeprom, layout;
    int slot = -1;
    int repeat = 1;
    for (int i = 3; i < argc; i++) {
        const std::string option = argv[i];
        if (i + 1 >= argc) {
            return usage();
        }
        const char *value = argv[++i];
        if (option == "--card") {
            card = value;
        } else if (option == "--slot") {
            slot = atoi(value);
        } else if (option == "--lua") {
            lua = value;
        } else if (option == "--eeprom") {
            eeprom = value;
        } else if (option == "--layout") {
            layout = value;
            if (layout != "auto" && layout != "mk2" && layout != "mini") {
                return usage();
            }
        } else if (option == "--repeat") {
            repeat = atoi(value) > 0 ? atoi(value) : 1;
        } else {
            return usage();
        }
    }
    timespec started, ended;
    clock_gettime(CLOCK_MONOTONIC, &started);
    std::string problem, out, note;
    if (command == "load" && !card.empty()) {
        if (slot < 0) {
            slot = 1;
        }
        for (int r = 0; r < repeat; r++) {
            problem = presetFilesLoad(file, slot, lua, card, eeprom, &note, layout);
        }
        if (problem.empty()) {
            char line[64];
            snprintf(line, sizeof line, "slot %d bank %d\n", (slot - 1) % 12, (slot - 1) / 12);
            out = line;
        }
    } else if (command == "restore" && !card.empty()) {
        /* --slot 0 refused as the tool does, after the state's check (0
         * is "every preset" for presetFilesRestore) */
        for (int r = 0; r < repeat; r++) {
            problem = presetFilesRestore(file, card, slot < 0 ? 0 : slot == 0 ? -1 : slot, &out);
        }
        if (slot == 0 && problem == "state: --slot -1: slots are 1-72") {
            problem = "state: --slot 0: slots are 1-72";
        }
    } else {
        return usage();
    }
    clock_gettime(CLOCK_MONOTONIC, &ended);
    if (repeat > 1) {
        double ms = ((double)(ended.tv_sec - started.tv_sec) * 1e3
                     + (ended.tv_nsec - started.tv_nsec) / 1e6) / repeat;
        fprintf(stderr, "presetfiles: %.3f ms a run (%d runs)\n", ms, repeat);
    }
    if (!problem.empty()) {
        fprintf(stderr, "%s\n", problem.c_str());
        return 1;
    }
    fputs(out.c_str(), stdout);
    if (!note.empty()) {
        fprintf(stderr, "%s\n", note.c_str());
    }
    return 0;
}
