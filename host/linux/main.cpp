/*
 * main.cpp - the Electra One mk1 firmware on Linux (PLAN.md).
 *
 * The firmware runs on the main thread: initialise() once, then the main
 * loop. Each pass runs the due IntervalTimer callbacks (the "ISRs"), one
 * TaskScheduler pass (processEvents(), as bsp/main.cpp), and the control
 * port. The options follow cynthian/port host/linux/main.cpp, at 11dc641.
 */
#include "control.h"
#include "hostapi.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <time.h>
#include <unistd.h>

static void usage(const char *program)
{
    fprintf(stderr,
            "usage: %s [options]\n"
            "  --card DIR                 the SD card, a directory (default ./card)\n"
            "  --eeprom FILE              the EEPROM (default DIR.eeprom next to the card)\n"
            "  --headless                 no window (the only mode so far)\n"
            "  --port N                   UDP control port on 127.0.0.1 (default 5000, 0: none)\n"
            "  --ram-model teensy|unlimited  the free RAM the firmware sees (default teensy)\n",
            program);
}

static uint64_t nowMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static void firmwareIdle(void)
{
    controlPoll();
    hostInputPoll();
}

static void onSignal(int)
{
    quitRequested = true;
}

int main(int argc, char **argv)
{
    std::string card = "card";
    std::string eeprom;
    unsigned port = 5000;
    HostRamModel ramModel = HostRamModel::Teensy;

    for (int i = 1; i < argc; i++) {
        std::string option = argv[i];
        auto value = [&](void) -> const char * {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: %s needs a value\n", argv[0], option.c_str());
                exit(2);
            }
            return argv[++i];
        };
        if (option == "--card") {
            card = value();
        } else if (option == "--eeprom") {
            eeprom = value();
        } else if (option == "--headless") {
            /* the only mode so far: the window is phase 4 */
        } else if (option == "--port") {
            port = (unsigned)atoi(value());
        } else if (option == "--ram-model") {
            std::string model = value();
            if (model == "teensy") {
                ramModel = HostRamModel::Teensy;
            } else if (model == "unlimited") {
                ramModel = HostRamModel::Unlimited;
            } else {
                usage(argv[0]);
                return 2;
            }
        } else if (option == "--help" || option == "-h") {
            usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "%s: unknown option %s\n", argv[0], option.c_str());
            usage(argv[0]);
            return 2;
        }
    }

    while (card.size() > 1 && card.back() == '/') {
        card.pop_back();
    }
    if (eeprom.empty()) {
        eeprom = card + ".eeprom";
    }

    controlStartClock();
    hostSetCommandLine(argc, argv);
    hostSetFirmwareThread();
    hostCardSetRoot(card.c_str());
    hostEepromSetFile(eeprom.c_str());
    hostSetRamModel(ramModel);

    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    signal(SIGPIPE, SIG_IGN);

    if (port != 0 && !controlOpen(port)) {
        return 1;
    }
    /* the control port and the input are served also while the firmware
     * waits */
    hostSetIdleHandler(firmwareIdle);

    fprintf(stderr, "host: card %s, eeprom %s\n", card.c_str(), eeprom.c_str());
    fprintf(stderr, "host: initialise\n");
    initialise();
    fprintf(stderr, "host: main loop\n");

    loopStats.mainLoopSinceMs = (uint32_t)(nowMicros() / 1000);
    while (!quitRequested) {
        uint64_t start = nowMicros();
        hostRunDueTimers();
        processEvents();
        hostRunDueTimers();
        uint32_t took = (uint32_t)(nowMicros() - start);
        if (took > loopStats.longestPassUs) {
            loopStats.longestPassUs = took;
        }
        loopStats.passes++;
        firmwareIdle();

        /* idle: until the next timer, at most 100 us (the 1 ms tasks and
         * the 500 us MIDI timer keep their rates) */
        double next = hostNextTimerDueIn();
        uint64_t sleep = next < 100 ? (uint64_t)next : 100;
        if (sleep > 0) {
            timespec t = { 0, (long)sleep * 1000 };
            nanosleep(&t, nullptr);
        }
    }

    fprintf(stderr, "host: quit after %llu main loop passes\n",
            (unsigned long long)loopStats.passes);
    controlClose();
    /* without the static destructors: the firmware's objects are never
     * destroyed on the unit, and their destructors are not written for it */
    fflush(stdout);
    fflush(stderr);
    _exit(0);
}
