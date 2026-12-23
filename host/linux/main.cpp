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
#include "hostmpe.h"
#include "hosthires.h"
#include "load.h"
#include "midi.h"
#include "panelmux.h"
#ifdef HOST_WITH_ALSA
#include "alsamidi.h"
#endif
#ifdef HOST_WITH_JACK
#include "jackmidi.h"
#endif
#ifdef HOST_WITH_HIRES
#include "qtfrontend.h"
#endif

#include <errno.h>
#include <signal.h>
#include <sys/stat.h>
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
            "  --ui qt                    the window: the Qt Quick front end (the only one;\n"
            "                             accepted for compatibility; needs a Qt 6 Quick build)\n"
            "  --panel normal|compact     the window's panel: 12 knobs (the default), or 6\n"
            "                             encoders and 6 row buttons, the rows muxed by the host\n"
            "                             (also headless: the control port's row buttons)\n"
            "  --rows dim|marker|button|marker,button\n"
            "                             how the active row shows: the firmware's dimming (the\n"
            "                             default; compact: marker,button), a marker beside the\n"
            "                             screen row, the row's button lit (window)\n"
            "  --port N|none              UDP control port on 127.0.0.1 (default 5000; 0: a free\n"
            "                             one, printed in the ready line; none: no port)\n"
            "  --instance DIR             an instance of its own (an engine's): the card\n"
            "                             DIR/card, the EEPROM DIR/card.eeprom, headless, a free\n"
            "                             control port unless --port says; DIR is created\n"
            "  --midi alsa|jack|none      the MIDI backend: the ALSA sequencer client (default),\n"
            "                             a JACK MIDI client, or none (the virtual cables only)\n"
            "  --client-name NAME         the ALSA or JACK client's name (default\n"
            "                             \"Electra Controller\", JACK: \"anton\"; JACK uses it exactly)\n"
            "  --transport midi|jack|internal\n"
            "                             where the presets' external clock comes from: MIDI clock\n"
            "                             arriving on the inputs (default; with --midi jack: jack),\n"
            "                             JACK transport (incoming MIDI clock dropped), or none\n"
            "                             (incoming MIDI clock dropped, the presets' own clocks)\n"
            "  --clock-port NAME          the input the JACK transport's clock arrives on: port1\n"
            "                             port2 ctrl din1 din2 (default din1: MIDI IO port 1)\n"
            "  --jack-out NAME            what the JACK port midi_out carries: port1 (default)\n"
            "                             port2 ctrl din1 din2, or merge (port1 port2 din1 din2)\n"
            "  --mpe-out NAME[:SPEC]      the JACK output NAME (port1 port2 ctrl din1 din2) and\n"
            "                             midi_out from it encoded MPE (docs/mpe-plan.md B3): SPEC\n"
            "                             a comma list of lower|upper, members=N (1-15, 15),\n"
            "                             bend=ST (48), master-bend=ST (2), release=MS (500),\n"
            "                             choke, no-rpn (no RPN 0 after the MCM); repeatable\n"
            "  --mpe-in learn|off|lower|upper|both\n"
            "                             the inputs' MPE decoding (default learn: the zones from\n"
            "                             the device's MCM; lower/upper: 15 members, both: 7 + 7)\n"
            "  --ram-model teensy|unlimited  the free RAM the firmware sees (default teensy)\n"
            "  --no-alsa                  --midi none\n"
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
            "  --layout auto|mk2|mini     the layout of the --load before it, an .eproj with\n"
            "                             both (default auto: mk2 when it has one)\n"
            "  --hires N                  a hi-res display at N x (2-4) beside the exact one:\n"
            "                             in the window and \"screenshot FILE hires\" (Qt 6 build)\n"
            "  --pin SLOT                 a pinned preset (1-72, repeatable): loaded in the\n"
            "                             background once the firmware has started, running\n"
            "                             while another preset is shown (the control port's\n"
            "                             \"pin SLOT\" does the same at any time)\n"
            "  --max-suspended N          presets left (not pinned) kept in memory, suspended,\n"
            "                             resumed as they were when shown again (0-15,\n"
            "                             default 4; 0: a preset left ends, onExit)\n"
            "  --paint-purity off|warn|refuse\n"
            "                             calls with side effects (values set, MIDI sent, timers,\n"
            "                             persist, page switches, other controls repainted, ...)\n"
            "                             from a paint callback: warn (the default) logs each\n"
            "                             control and API once, then a count every 10 s, and\n"
            "                             lets the call through; refuse skips it too (nil to the\n"
            "                             script); off checks nothing (control port: purity)\n",
            program);
}

static uint64_t nowMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static bool windowAttached = false;

/* the window's copy of the panel, 60 times a second (also while the
 * firmware waits in delay(), as during the boot); the runtime's late idle
 * hook */
static void publishPanel(void)
{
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

/* what the ready line says (main) */
static std::string readyLine;

/* "ready ..." on stdout, once: the engine's handshake (README "Running as a
 * zynthian engine") */
static void announceReady(void)
{
    fprintf(stderr, "host: ready\n");
    printf("%s\n", readyLine.c_str());
    fflush(stdout);
}

static void onSignal(int)
{
    quitRequested = true;
}

/* the firmware: the core's firmware thread (host/core/runtime.cpp), with
 * the control port and the window as its hooks */
static void runFirmware(void)
{
    RuntimeHooks hooks;
    hooks.idle = controlPoll;
    hooks.idleLate = publishPanel;
    hooks.ready = announceReady;
    runtimeRunFirmware(hooks);
}

int main(int argc, char **argv)
{
    std::string card = "card";
    std::string eeprom;
    std::string instance;
    int port = -1; /* -1: the default (5000, an instance: 0), -2: none */
    std::string midi = "alsa";
    std::string clientName;
    std::string transport;
    int clockPort = 3;
    int jackOut = 0;
    /* --mpe-out's ports and zones, --mpe-in's decoding (0: learn) */
    std::vector<std::pair<int, uint64_t>> mpeOut;
    uint64_t mpeIn = 0;
    HostRamModel ramModel = HostRamModel::Teensy;
    bool headless = false;
    bool noAlsa = false;
    const char *usbHost = nullptr;
    bool through = false;
    double scale = 0;
    int hires = 0;
    std::string ui = "qt";
    std::string panel = "normal";
    std::string rows;
    struct Load {
        std::string file;
        int slot;
        std::string lua;
        std::string layout;
    };
    std::vector<Load> loads;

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
        } else if (option == "--midi") {
            midi = value();
            if (midi != "alsa" && midi != "jack" && midi != "none") {
                usage(argv[0]);
                return 2;
            }
        } else if (option == "--client-name") {
            clientName = value();
            if (clientName.empty()) {
                fprintf(stderr, "%s: --client-name needs a name\n", argv[0]);
                return 2;
            }
        } else if (option == "--transport") {
            transport = value();
            if (transport != "midi" && transport != "jack" && transport != "internal") {
                usage(argv[0]);
                return 2;
            }
        } else if (option == "--clock-port") {
            clockPort = midiPortByName(value());
            if (clockPort < 0 || clockPort > 4) {
                fprintf(stderr, "%s: --clock-port port1|port2|ctrl|din1|din2\n", argv[0]);
                return 2;
            }
        } else if (option == "--jack-out") {
            std::string out = value();
            jackOut = out == "merge" ? -1 : midiPortByName(out.c_str());
            if (jackOut < -1 || jackOut > 4) {
                fprintf(stderr, "%s: --jack-out port1|port2|ctrl|din1|din2|merge\n", argv[0]);
                return 2;
            }
        } else if (option == "--mpe-out") {
            std::string spec = value();
            const size_t colon = spec.find(':');
            const int port = midiPortByName(spec.substr(0, colon).c_str());
            HostMpeOutSettings mpe;
            bool ok = port >= 0 && port <= 4;
            std::string rest = colon == std::string::npos ? "" : spec.substr(colon + 1);
            while (ok && !rest.empty()) {
                const size_t comma = rest.find(',');
                const std::string word = rest.substr(0, comma);
                rest = comma == std::string::npos ? "" : rest.substr(comma + 1);
                const size_t eq = word.find('=');
                const std::string key = word.substr(0, eq);
                const double number = eq == std::string::npos ? -1 : atof(word.c_str() + eq + 1);
                if (word == "lower" || word == "upper") {
                    mpe.upper = word == "upper";
                } else if (word == "choke") {
                    mpe.choke = true;
                } else if (word == "no-rpn") {
                    mpe.sendBend = false;
                } else if (key == "members" && number >= 1 && number <= 15) {
                    mpe.members = (uint8_t)number;
                } else if ((key == "bend" || key == "master-bend") && number >= 0 && number <= 96) {
                    (key == "bend" ? mpe.memberCents : mpe.masterCents) =
                        (uint16_t)(number * 100 + 0.5);
                } else if (key == "release" && number >= 0 && number <= 60000) {
                    mpe.releaseMs = (uint16_t)number;
                } else {
                    ok = false;
                }
            }
            if (!ok) {
                fprintf(stderr,
                        "%s: --mpe-out port1|port2|ctrl|din1|din2[:lower|upper,members=N,bend=ST,"
                        "master-bend=ST,release=MS,choke,no-rpn]\n",
                        argv[0]);
                return 2;
            }
            mpeOut.push_back({ port, mpe.pack() });
        } else if (option == "--mpe-in") {
            const std::string mode = value();
            HostMpeInSettings mpe;
            if (mode == "off") {
                mpe.decode = mpe.learn = false;
            } else if (mode == "lower") {
                mpe.lower = 15;
            } else if (mode == "upper") {
                mpe.upper = 15;
            } else if (mode == "both") {
                mpe.lower = mpe.upper = 7;
            } else if (mode != "learn") {
                fprintf(stderr, "%s: --mpe-in learn|off|lower|upper|both\n", argv[0]);
                return 2;
            }
            mpeIn = mpe.pack();
        } else if (option == "--instance") {
            instance = value();
        } else if (option == "--usb-host") {
            usbHost = value();
        } else if (option == "--model") {
            std::string model = value();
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
            if (ui == "sdl") {
                fprintf(stderr, "%s: the SDL window is gone: the window is the Qt one "
                        "(--ui qt, the default)\n", argv[0]);
                return 2;
            }
            if (ui != "qt") {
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
            loads.push_back({ value(), next > 72 ? 72 : next, "", "" });
        } else if (option == "--slot" || option == "--lua" || option == "--layout") {
            if (loads.empty()) {
                fprintf(stderr, "%s: %s belongs to a --load before it\n", argv[0], option.c_str());
                return 2;
            }
            if (option == "--lua") {
                loads.back().lua = value();
            } else if (option == "--layout") {
                loads.back().layout = value();
                if (loads.back().layout != "auto" && loads.back().layout != "mk2"
                    && loads.back().layout != "mini") {
                    fprintf(stderr, "%s: --layout is auto, mk2 or mini\n", argv[0]);
                    return 2;
                }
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
        } else if (option == "--pin") {
            int slot = atoi(value());
            if (slot < 1 || slot > 72) {
                fprintf(stderr, "%s: --pin SLOT, SLOT 1-72\n", argv[0]);
                return 2;
            }
            hostRequestPin(slot);
        } else if (option == "--max-suspended") {
            int count = atoi(value());
            if (count < 0 || count > 15) {
                fprintf(stderr, "%s: --max-suspended N, N 0-15\n", argv[0]);
                return 2;
            }
            hostSetMaxSuspended(count);
        } else if (option == "--port") {
            std::string text = value();
            if (text == "none") {
                port = -2;
            } else {
                char *end = nullptr;
                long n = strtol(text.c_str(), &end, 10);
                if (text.empty() || *end || n < 0 || n > 65535) {
                    fprintf(stderr, "%s: --port N (0-65535; 0: a free one) or none\n", argv[0]);
                    return 2;
                }
                port = (int)n;
            }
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
        } else if (option == "--paint-purity") {
            std::string mode = value();
            if (mode == "off") {
                hostSetPaintPurity(HostPaintPurityOff);
            } else if (mode == "warn") {
                hostSetPaintPurity(HostPaintPurityWarn);
            } else if (mode == "refuse") {
                hostSetPaintPurity(HostPaintPurityRefuse);
            } else {
                fprintf(stderr, "%s: --paint-purity off|warn|refuse\n", argv[0]);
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

    if (!instance.empty()) {
        while (instance.size() > 1 && instance.back() == '/') {
            instance.pop_back();
        }
        if (mkdir(instance.c_str(), 0755) != 0 && errno != EEXIST) {
            fprintf(stderr, "%s: --instance %s: %s\n", argv[0], instance.c_str(), strerror(errno));
            return 2;
        }
        card = instance + "/card";
        headless = true;
        if (port == -1) {
            port = 0;
        }
    }
    if (port == -1) {
        port = 5000;
    }
    if (noAlsa) {
        midi = "none";
    }
    if (transport.empty()) {
        transport = midi == "jack" ? "jack" : "midi";
    }
    if (transport == "jack" && midi != "jack") {
        fprintf(stderr, "%s: --transport jack needs --midi jack\n", argv[0]);
        return 2;
    }
    midiDropClockIn = transport != "midi";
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
                                         i + 1 == loads.size() ? eeprom : "", loads[i].layout);
        if (!problem.empty()) {
            fprintf(stderr, "%s: --load %s: %s\n", argv[0], loads[i].file.c_str(),
                    problem.c_str());
            return 2;
        }
        fprintf(stderr, "host: loaded %s into slot %d\n", loads[i].file.c_str(), loads[i].slot);
    }
    hostCardSetRoot(card.c_str());
    hostEepromSetFile(eeprom.c_str());
    hostSetRamModel(ramModel);

    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    signal(SIGPIPE, SIG_IGN);

    /* the window is the Qt Quick front end's */
    bool qtWindow = !headless;
    const bool compact = panel == "compact";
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
        fprintf(stderr, "host: built without Qt 6 Quick: no window; run with --headless "
                "(or build with Qt 6 Quick, README \"Build\")\n");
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

    unsigned boundPort = 0;
    if (port >= 0) {
        boundPort = controlOpen((unsigned)port);
        if (boundPort == 0) {
            return 1;
        }
    }
    fprintf(stderr, "host: card %s, eeprom %s\n", card.c_str(), eeprom.c_str());

    hostMidiStart();
    /* the inputs' MPE decoding (the firmware thread's decoders, before it
     * runs) */
    hostNoteMpeInput(mpeIn);
    std::string actualClient;
    if (midi == "alsa") {
#ifdef HOST_WITH_ALSA
        if (clientName.empty()) {
            clientName = "Electra Controller";
        }
        midiAlsa = alsaMidiStart(usbHost, through, clientName.c_str());
        if (midiAlsa) {
            actualClient = clientName;
        }
#else
        fprintf(stderr, "host: built without ALSA: no sequencer client\n");
#endif
    } else if (midi == "jack") {
#ifdef HOST_WITH_JACK
        JackMidiOptions jack;
        if (!clientName.empty()) {
            jack.clientName = clientName;
        }
        jack.transport = transport == "jack";
        jack.clockPort = clockPort;
        jack.mainOut = jackOut;
        midiJack = jackMidiStart(jack);
        if (!midiJack) {
            return 1;
        }
        for (const auto &out : mpeOut) {
            jackMidiSetEncoding(out.first, MidiEncodingMpe, out.second);
        }
        actualClient = jackMidiClientName();
#else
        fprintf(stderr, "%s: built without JACK: no --midi jack\n", argv[0]);
        return 2;
#endif
    }
    (void)usbHost;
    (void)through;
    /* the ready line (printed once the firmware runs); the client's name
     * last, as it may hold spaces */
    readyLine = "ready port=" + std::to_string(boundPort) + " midi=" + midi + " transport="
                + transport + " pid=" + std::to_string(getpid())
                + (actualClient.empty() ? "" : " client=" + actualClient);

#ifdef HOST_WITH_QTQUICK
    if (qtWindow) {
        /* the Qt event loop on the main thread, the firmware on its own */
        hostSetNoFirmwareThreadYet();
        windowAttached = true;
        /* as large as a hi-res frame shows */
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
    {
        runFirmware();
    }

    fprintf(stderr, "host: quit after %llu main loop passes\n",
            (unsigned long long)loopStats.passes);
    controlClose();
#ifdef HOST_WITH_JACK
    jackMidiStop();
#endif
#ifdef HOST_WITH_HIRES
    hiresStop();
#endif
    /* without the static destructors: the firmware's objects are never
     * destroyed on the unit, and their destructors are not written for it */
    fflush(stdout);
    fflush(stderr);
    _exit(0);
}
