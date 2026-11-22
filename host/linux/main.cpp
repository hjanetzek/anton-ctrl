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
#include "hosthires.h"
#include "load.h"
#include "midi.h"
#include "panelmux.h"
#include "pinned.h"
#ifdef HOST_WITH_ALSA
#include "alsamidi.h"
#endif
#ifdef HOST_WITH_WINDOW
#include "window.h"
#endif
#ifdef HOST_WITH_HIRES
#include "qtfrontend.h"
#endif

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include <thread>
#include <time.h>
#include <unistd.h>

static void usage(const char *program)
{
    fprintf(stderr,
            "usage: %s [options]\n"
            "  --card DIR                 the SD card, a directory (default ./card)\n"
            "  --eeprom FILE              the EEPROM (default DIR.eeprom next to the card)\n"
            "  --headless                 no window (the firmware on the main thread)\n"
            "  --scale F                  the window's size, times 1304 x 870 (default 1)\n"
            "  --ui sdl|qt                the window: SDL (the default) or the Qt Quick front\n"
            "                             end (a Qt 6 Quick build)\n"
            "  --panel normal|compact     the Qt window's panel: 12 knobs (the default), or 6\n"
            "                             encoders and 6 row buttons, the rows muxed by the host\n"
            "                             (also headless: the control port's row buttons)\n"
            "  --rows dim|marker|button|marker,button\n"
            "                             how the active row shows: the firmware's dimming (the\n"
            "                             default; compact: marker,button), a marker beside the\n"
            "                             screen row, the row's button lit (Qt window)\n"
            "  --port N                   UDP control port on 127.0.0.1 (default 5000, 0: none)\n"
            "  --ram-model teensy|unlimited  the free RAM the firmware sees (default teensy)\n"
            "  --no-alsa                  no ALSA sequencer client (the virtual cables only)\n"
            "  --midi-trace               every MIDI message in and out on stderr\n"
            "  --usb-host NAME[,NAME]     ALSA clients whose names contain NAME are the\n"
            "                             devices in the USB host sockets\n"
            "  --through                  connect Electra CTRL both ways with Midi Through:0\n"
            "  --model mk1|mk2            the model the info reply and Lua report (default mk2;\n"
            "                             mk1 changes only that)\n"
            "  --trace FILE               the firmware's behavioural trace (a -DTRACE=ON build)\n"
            "  --load FILE                a preset into a slot before the boot (repeatable):\n"
            "                             an .epr (with FILE's .lua, or --lua) or an .eproj;\n"
            "                             checked first; the last one loaded is the active one\n"
            "  --slot N                   the slot of the --load before it (1-72; default:\n"
            "                             1, then the next)\n"
            "  --lua FILE                 the script of the --load before it\n"
            "  --hires N                  a hi-res display at N x (2-4) beside the exact one:\n"
            "                             in the window and \"screenshot FILE hires\" (Qt 6 build)\n"
            "  --boot-slot N              the slot the firmware boots into (1-72)\n"
            "  --pipe-peer PORT           the data pipes' samples also to the control port PORT\n"
            "                             (another instance; repeatable)\n"
            "  --pin SLOT[:PORT]          a pinned preset: SLOT runs in the background, in an\n"
            "                             instance of its own (headless, control port PORT, none\n"
            "                             by default), its data pipes reaching this one\n"
            "                             (repeatable; log in CARD.pinSLOT.log)\n",
            program);
}

static uint64_t nowMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static bool windowAttached = false;

/* --pin: started once the firmware has initialised the card */
static std::string pinCard, pinModel;
static unsigned pinPort = 0;

static void firmwareIdle(void)
{
    /* what is allocated here is the host's (replies, frame copies) */
    HostHeapUncounted host;
    controlPoll();
    hostInputPoll();
    /* the firmware's set and page, for the front ends and the row muxing */
    hostControlSetPoll();
    midiPoll();
    /* the window's copy of the panel, 60 times a second (also while the
     * firmware waits in delay(), as during the boot) */
    static uint64_t lastPublish = 0;
    if (windowAttached && nowMicros() - lastPublish > 16000) {
        lastPublish = nowMicros();
        hostPanelPublish();
#ifdef HOST_WITH_HIRES
        hiresPublish();
#endif
#ifdef HOST_WITH_QTQUICK
        /* the Qt window looks once (the hi-res renderer wakes it itself
         * when its frame is ready) */
        qtFrontendWake();
#endif
    }
}

static void onSignal(int)
{
    quitRequested = true;
}

/* the firmware: initialise() and the main loop until quit */
static void runFirmware(void)
{
    hostSetFirmwareThread();
    /* what the firmware sent goes out, also from inside a repaint (TODO.md
     * R5a): every 250 us, as the DIN lines and the USB host sockets send at
     * once on the unit; the USB device port's partly filled packet at the
     * start of each frame, every millisecond (hostMidiPollOutput) */
    hostAddTimer(midiPollOutput, 250);
    fprintf(stderr, "host: initialise\n");
    initialise();
    if (pinnedAny()) {
        HostHeapUncounted host;
        pinnedStart(pinCard, pinModel, pinPort);
    }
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

}

int main(int argc, char **argv)
{
    std::string card = "card";
    std::string eeprom;
    unsigned port = 5000;
    HostRamModel ramModel = HostRamModel::Teensy;
    bool headless = false;
    bool noAlsa = false;
    const char *usbHost = nullptr;
    bool through = false;
    double scale = 0;
    int hires = 0;
    std::string ui = "sdl";
    std::string panel = "normal";
    std::string rows;
    struct Load {
        std::string file;
        int slot;
        std::string lua;
    };
    std::vector<Load> loads;
    int bootSlot = 0;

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
        } else if (option == "--no-alsa") {
            noAlsa = true;
        } else if (option == "--usb-host") {
            usbHost = value();
        } else if (option == "--model") {
            std::string model = value();
            pinModel = model;
            if (model == "mk1") {
                hostSetControllerModel(1);
            } else if (model == "mk2") {
                hostSetControllerModel(2);
            } else {
                usage(argv[0]);
                return 2;
            }
        } else if (option == "--trace") {
            hostTraceSetFile(value());
        } else if (option == "--through") {
            through = true;
        } else if (option == "--midi-trace") {
            midiTrace = true;
        } else if (option == "--headless") {
            headless = true;
        } else if (option == "--scale") {
            scale = atof(value());
            if (scale <= 0.1 || scale > 8) {
                usage(argv[0]);
                return 2;
            }
        } else if (option == "--ui") {
            ui = value();
            if (ui != "sdl" && ui != "qt") {
                usage(argv[0]);
                return 2;
            }
        } else if (option == "--panel") {
            panel = value();
            if (panel != "normal" && panel != "compact") {
                usage(argv[0]);
                return 2;
            }
        } else if (option == "--rows") {
            rows = value();
            if (rows != "dim" && rows != "marker" && rows != "button" && rows != "marker,button"
                && rows != "button,marker") {
                usage(argv[0]);
                return 2;
            }
        } else if (option == "--load") {
            int next = loads.empty() ? 1 : loads.back().slot + 1;
            loads.push_back({ value(), next > 72 ? 72 : next, "" });
        } else if (option == "--slot" || option == "--lua") {
            if (loads.empty()) {
                fprintf(stderr, "%s: %s belongs to a --load before it\n", argv[0], option.c_str());
                return 2;
            }
            if (option == "--lua") {
                loads.back().lua = value();
            } else {
                loads.back().slot = atoi(value());
                if (loads.back().slot < 1 || loads.back().slot > 72) {
                    fprintf(stderr, "%s: --slot is 1-72\n", argv[0]);
                    return 2;
                }
            }
        } else if (option == "--hires") {
            hires = atoi(value());
            if (hires < 1 || hires > 4) {
                usage(argv[0]);
                return 2;
            }
        } else if (option == "--boot-slot") {
            bootSlot = atoi(value());
            if (bootSlot < 1 || bootSlot > 72) {
                fprintf(stderr, "%s: --boot-slot is 1-72\n", argv[0]);
                return 2;
            }
        } else if (option == "--pipe-peer") {
            int peer = atoi(value());
            if (peer <= 0 || peer > 65535) {
                usage(argv[0]);
                return 2;
            }
            controlAddPipePeer((unsigned)peer);
        } else if (option == "--pin") {
            if (!pinnedAdd(value())) {
                fprintf(stderr, "%s: --pin SLOT[:PORT], SLOT 1-72\n", argv[0]);
                return 2;
            }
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
    /* the presets to load, checked and written before the firmware reads
     * the card; the last one is the slot it boots into */
    for (size_t i = 0; i < loads.size(); i++) {
        std::string problem = loadPreset(loads[i].file, loads[i].slot, loads[i].lua, card,
                                         i + 1 == loads.size() ? eeprom : "");
        if (!problem.empty()) {
            fprintf(stderr, "%s: --load %s: %s\n", argv[0], loads[i].file.c_str(),
                    problem.c_str());
            return 2;
        }
        fprintf(stderr, "host: loaded %s into slot %d\n", loads[i].file.c_str(), loads[i].slot);
    }
    if (bootSlot > 0 && !hostWriteBootSlot(eeprom, bootSlot)) {
        fprintf(stderr, "%s: --boot-slot: cannot write %s\n", argv[0], eeprom.c_str());
        return 2;
    }
    if (pinnedAny()) {
        if (port == 0) {
            fprintf(stderr, "%s: --pin needs a control port (the pinned presets send to it)\n",
                    argv[0]);
            return 2;
        }
        pinCard = card;
        pinPort = port;
    }

    hostCardSetRoot(card.c_str());
    hostEepromSetFile(eeprom.c_str());
    hostSetRamModel(ramModel);

    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    signal(SIGPIPE, SIG_IGN);

    bool qtWindow = !headless && ui == "qt";
    const bool compact = panel == "compact";
    if (compact && !headless && !qtWindow) {
        fprintf(stderr, "%s: --panel compact is the Qt window's (--ui qt) or headless\n", argv[0]);
        return 2;
    }
    if (rows.empty()) {
        rows = compact ? "marker,button" : "dim";
    }
    const bool rowMarker = rows.find("marker") != std::string::npos;
    const bool rowButton = rows.find("button") != std::string::npos;
    /* the front end shows the active row: the firmware dims nothing
     * outside it (its dimming behind windows stays) */
    if (rowMarker || rowButton) {
        hostSetActiveControlSetType(0);
    }
    panelMuxEnable(compact);
#ifndef HOST_WITH_QTQUICK
    if (qtWindow) {
        fprintf(stderr, "host: built without Qt 6 Quick: no --ui qt\n");
        return 2;
    }
#endif
#ifdef HOST_WITH_HIRES
    /* the one QGuiApplication, here on the main thread before any other:
     * the Qt window's (the desktop's platform), or the hi-res display's
     * alone (offscreen) */
    if ((qtWindow || hires) && !hostQtApplication(argc, argv, !qtWindow)) {
        return 1;
    }
#endif
    if (hires) {
#ifdef HOST_WITH_HIRES
        if (!hiresStart(hires, argc, argv)) {
            return 1;
        }
#else
        fprintf(stderr, "host: built without Qt 6: no --hires\n");
        return 2;
#endif
    }

    if (port != 0 && !controlOpen(port)) {
        return 1;
    }
    /* the control port and the input are served also while the firmware
     * waits */
    hostSetIdleHandler(firmwareIdle);

    fprintf(stderr, "host: card %s, eeprom %s\n", card.c_str(), eeprom.c_str());

    hostMidiStart();
#ifdef HOST_WITH_ALSA
    if (!noAlsa) {
        midiAlsa = alsaMidiStart(usbHost, through);
    }
#else
    (void)noAlsa;
    (void)usbHost;
    (void)through;
#endif

#ifdef HOST_WITH_QTQUICK
    if (qtWindow) {
        /* the Qt event loop on the main thread, the firmware on its own */
        hostSetNoFirmwareThreadYet();
        windowAttached = true;
        /* as the SDL window: as large as a hi-res frame shows */
        QtFrontendOptions frontend;
        frontend.scale = scale > 0 ? scale : (hires > 1 ? hires : 1.0);
        frontend.compact = compact;
        frontend.rowMarker = rowMarker;
        frontend.rowButton = rowButton;
        if (!qtFrontendRun(frontend, runFirmware)) {
            fprintf(stderr, "host: no Qt window, use --headless\n");
            return 1;
        }
    } else
#endif
#ifdef HOST_WITH_WINDOW
    if (!headless) {
        /* SDL on the main thread, the firmware on its own (the MDT port's
         * model); they meet in the input queue and the published frame */
        hostSetNoFirmwareThreadYet();
        if (scale == 0) {
            /* a hi-res window as large as it shows (windowOpen keeps it on
             * the desktop) */
            scale = hires > 1 ? hires : 1.0;
        }
        if (!windowOpen(scale)) {
            fprintf(stderr, "host: no window, use --headless\n");
            return 1;
        }
        windowAttached = true;
        std::thread firmware(runFirmware);
        windowRun();
        quitRequested = true;
        firmware.join();
        windowClose();
    } else
#else
    if (!headless) {
        fprintf(stderr, "host: built without SDL2: headless\n");
    }
#endif
    {
        runFirmware();
    }

    fprintf(stderr, "host: quit after %llu main loop passes\n",
            (unsigned long long)loopStats.passes);
    pinnedStop();
    controlClose();
#ifdef HOST_WITH_HIRES
    hiresStop();
#endif
    /* without the static destructors: the firmware's objects are never
     * destroyed on the unit, and their destructors are not written for it */
    fflush(stdout);
    fflush(stderr);
    _exit(0);
}
