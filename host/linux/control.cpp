/*
 * control.cpp - the UDP control port (see control.h).
 *
 *   ping           -> pong
 *   uptime         -> seconds, main loop passes, timer calls, longest pass
 *   tasks          -> each firmware task: runs, last run, longest run
 *   log [N]        -> the last N (20) lines of the firmware log
 *   logsearch REGEX -> the last of the kept lines (5000) that matches, or
 *                     "none"
 *   screenshot [FILE [hires]] -> a PNG of what the panel shows (hires: of
 *                     the hi-res display, --hires N); without FILE to
 *                     screenshot-N.png in the working directory; the reply
 *                     is "ok FILE"
 *   load FILE [SLOT] -> a preset (.epr with its .lua, or .eproj) into slot
 *                     SLOT (1-72, default 1), checked, and switched to
 *   pixel X Y      -> the panel's pixel as RRGGBB
 *   touch X Y [MS] -> a touch of MS ms (default 100) at X, Y on the screen
 *   touchdown X Y, touchmove X Y, touchup
 *   pot N STEPS    -> turn knob N (1-12, top row 1-6) by STEPS (signed) of
 *                     1/64 turn; the knob counts as touched for 300 ms
 *   potTouch N 0|1 -> touch or release knob N
 *                     (--panel compact: pot and potTouch 1-6 are the
 *                     encoders of the active row; rawpot and rawpotTouch the
 *                     firmware's pots 1-12)
 *   row            -> the compact panel's active row, "row N" (1-6)
 *   button NAME [down|up] -> leftTop, leftMiddle, leftBottom, rightTop,
 *                     rightMiddle, rightBottom (or 1-6), row1-row6 (the
 *                     compact panel's row buttons); without down or up a
 *                     press of 120 ms
 *   wscreenshot FILE -> a PNG of the whole window (window mode)
 *   wpixel X Y     -> a pixel of the composed window, RRGGBB
 *   winput ...     -> SDL events into the window as if from the user (with
 *                     --ui qt: press/release/move X Y, click X Y [MS], Qt
 *                     mouse events, window pixels)
 *   wstats         -> the Qt window's frame upload statistics since the last
 *                     call (--ui qt)
 *                     (window.cpp: click/press/release/move X Y, wheel X Y N
 *                     [fine], key/keydown/keyup NAME; logical window pixels)
 *   vmidi send CABLE HEX -> MIDI into a cable: port1 port2 ctrl din1 din2
 *                     (HEX: bytes, spaces optional)
 *   vmidi log on|off -> what the firmware sends comes to this sender as
 *                     datagrams "vmidi CABLE HEX"
 *   vmidi attach host1|host2 NAME [VID PID] -> a virtual device plugged into
 *                     a USB host socket (NAME: its product string; VID and
 *                     PID hexadecimal, default 0000 0000)
 *   vmidi detach host1|host2
 *   vmidi send host1[:CABLE] HEX -> MIDI from the device (cable 1-16);
 *                     what the firmware sends to it comes back as
 *                     "vmidi host1[:CABLE] HEX"
 *   pipe list      -> the firmware's data pipes and subscriptions
 *   pipe send BANK SLOT NAME VALUE -> a sample into the firmware's
 *                     subscriptions, as if the preset in that slot (bank
 *                     1-6, slot 1-12) had sent it
 *   pipe sample BANK SLOT NAME VALUE [TIME] -> the same with no reply (what
 *                     a peer sends; TIME: CLOCK_MONOTONIC microseconds)
 *   pipe watch on|off -> every sample the preset sends comes to this sender
 *                     as a datagram "pipe sample BANK SLOT NAME VALUE TIME"
 *   pipe peer PORT -> the same to the control port PORT on 127.0.0.1 (a
 *                     second instance; --pipe-peer)
 *                     (NAME: %XX for a space, a control character or %)
 *   quit           -> bye, and the program ends
 */
#include "control.h"
#include "hostapi.h"
#include "hosthires.h"
#include "load.h"
#include "midi.h"
#include "panelmux.h"
#ifdef HOST_WITH_WINDOW
#include "window.h"
#endif
#ifdef HOST_WITH_QTQUICK
#include "qtfrontend.h"
#endif

#include <arpa/inet.h>
#include <ctype.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <regex>
#include <string>
#include <vector>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

LoopStats loopStats = {};
std::atomic<bool> quitRequested{ false };

static int controlSocket = -1;
static bool vmidiLog = false;
static sockaddr_in vmidiTarget;

void controlVmidiOut(int port, int cable, const uint8_t *message, size_t length)
{
    if (!vmidiLog || controlSocket < 0) {
        return;
    }
    std::string text = std::string("vmidi ") + hostMidiPortName(port);
    if (port >= hostMidiHostPort1 && cable > 0) {
        text += ":" + std::to_string(cable + 1);
    }
    char hex[4];
    /* a datagram holds about 21,000 bytes as hex: longer ones are cut */
    size_t n = length < 21000 ? length : 21000;
    for (size_t i = 0; i < n; i++) {
        snprintf(hex, sizeof hex, " %02X", message[i]);
        text += hex;
    }
    if (n < length) {
        text += " ...";
    }
    sendto(controlSocket, text.data(), text.size(), 0, (sockaddr *)&vmidiTarget, sizeof vmidiTarget);
}

/* --- data pipes (docs/mk2-lua-gaps.md: data pipes) --- */

/* the firmware's (apps/controller/src/Lua/luaPipe.h) */
void pipe_fromOutside(uint8_t bank, uint8_t slot, const char *name, float value, uint32_t timeUs);
size_t pipe_describe(char *buffer, size_t size);
extern "C" uint32_t micros(void);

static bool pipeWatch = false;
static sockaddr_in pipeWatchTarget;
static std::vector<sockaddr_in> pipePeers;
/* what samples go out from when there is no control port (a pinned
 * instance started with --port 0) */
static int pipeOutSocket = -1;

static uint64_t monotonicMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

void controlAddPipePeer(unsigned port)
{
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (const sockaddr_in &peer : pipePeers) {
        if (peer.sin_port == address.sin_port) {
            return;
        }
    }
    pipePeers.push_back(address);
}

/* a sample the running preset sent (pipe.send, firmware thread): to the
 * watcher and the peers; nothing is allocated */
void hostPipeOut(uint8_t bank, uint8_t slot, const char *name, float value, uint32_t timeUs)
{
    if (!pipeWatch && pipePeers.empty()) {
        return;
    }
    int out = controlSocket;
    if (out < 0) {
        if (pipeOutSocket < 0) {
            pipeOutSocket = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        }
        out = pipeOutSocket;
    }
    if (out < 0) {
        return;
    }
    char escaped[3 * 32 + 1];
    size_t e = 0;
    for (const char *p = name; *p && e + 4 < sizeof escaped; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= ' ' || c == '%' || c >= 0x7F) {
            e += snprintf(escaped + e, sizeof escaped - e, "%%%02X", c);
        } else {
            escaped[e++] = (char)c;
        }
    }
    escaped[e] = '\0';
    /* when it was sent, on CLOCK_MONOTONIC: the same clock in every
     * instance on this machine */
    const uint64_t time = monotonicMicros() - (uint32_t)(micros() - timeUs);
    char text[192];
    int n = snprintf(text, sizeof text, "pipe sample %u %u %s %.9g %llu", bank, slot, escaped,
                     (double)value, (unsigned long long)time);
    if (n <= 0 || (size_t)n >= sizeof text) {
        return;
    }
    if (pipeWatch && controlSocket >= 0) {
        sendto(controlSocket, text, (size_t)n, 0, (sockaddr *)&pipeWatchTarget,
               sizeof pipeWatchTarget);
    }
    for (const sockaddr_in &peer : pipePeers) {
        sendto(out, text, (size_t)n, 0, (const sockaddr *)&peer, sizeof peer);
    }
}

static bool unescapeName(const char *in, char *out, size_t size)
{
    size_t o = 0;
    for (const char *p = in; *p; p++) {
        if (o + 1 >= size) {
            return false;
        }
        unsigned value;
        if (*p == '%' && sscanf(p + 1, "%2x", &value) == 1 && isxdigit((unsigned char)p[1])
            && isxdigit((unsigned char)p[2])) {
            out[o++] = (char)value;
            p += 2;
        } else {
            out[o++] = *p;
        }
    }
    out[o] = '\0';
    return o > 0;
}

/* "" for "pipe sample": no reply */
static std::string pipeCommand(const char *arguments, const sockaddr_in &sender)
{
    char verb[16] = "";
    int consumed = 0;
    sscanf(arguments, "%15s %n", verb, &consumed);
    const char *rest = arguments + consumed;
    if (strcmp(verb, "list") == 0) {
        char text[8192];
        pipe_describe(text, sizeof text);
        return text;
    }
    if (strcmp(verb, "send") == 0 || strcmp(verb, "sample") == 0) {
        const bool quiet = verb[1] == 'a';
        unsigned bank = 0, slot = 0;
        char raw[128] = "", name[32];
        double value = 0;
        unsigned long long time = 0;
        int got = sscanf(rest, "%u %u %127s %lf %llu", &bank, &slot, raw, &value, &time);
        if (got < 4 || bank < 1 || bank > 6 || slot < 1 || slot > 12
            || !unescapeName(raw, name, sizeof name)) {
            return quiet ? "" : "error: pipe send BANK(1-6) SLOT(1-12) NAME VALUE";
        }
        uint32_t timeUs = micros();
        if (got == 5) {
            const uint64_t now = monotonicMicros();
            const uint64_t age = now > time ? now - time : 0;
            timeUs -= (uint32_t)(age < 60000000 ? age : 60000000);
        }
        pipe_fromOutside((uint8_t)bank, (uint8_t)slot, name, (float)value, timeUs);
        return quiet ? "" : "ok";
    }
    if (strcmp(verb, "watch") == 0) {
        pipeWatch = strncmp(rest, "on", 2) == 0;
        pipeWatchTarget = sender;
        return "ok";
    }
    if (strcmp(verb, "peer") == 0) {
        int port = atoi(rest);
        if (port <= 0 || port > 65535) {
            return "error: pipe peer PORT";
        }
        controlAddPipePeer((unsigned)port);
        return "ok";
    }
    return "error: pipe list | send BANK SLOT NAME VALUE | watch on|off | peer PORT";
}

static std::string vmidiCommand(const char *arguments, const sockaddr_in &sender)
{
    char verb[16] = "", cable[16] = "";
    int consumed = 0;
    sscanf(arguments, "%15s %15s %n", verb, cable, &consumed);
    if (strcmp(verb, "log") == 0) {
        if (strcmp(cable, "on") == 0) {
            vmidiLog = true;
            vmidiTarget = sender;
        } else {
            vmidiLog = false;
        }
        return "ok";
    }
    if (strcmp(verb, "attach") == 0 || strcmp(verb, "detach") == 0) {
        int port = midiPortByName(cable);
        if (port < hostMidiHostPort1) {
            return "error: vmidi attach host1|host2 NAME [VID PID] | vmidi detach host1|host2";
        }
        int slot = port - hostMidiHostPort1;
        if (verb[0] == 'd') {
            hostUsbHostDetach(slot);
            return "ok";
        }
        char name[64] = "";
        unsigned vid = 0, pid = 0;
        if (sscanf(arguments + consumed, "%63s %x %x", name, &vid, &pid) < 1) {
            return "error: vmidi attach host1|host2 NAME [VID PID]";
        }
        hostUsbHostAttach(slot, "virtual", name, "", (uint16_t)vid, (uint16_t)pid);
        return "ok";
    }
    if (strcmp(verb, "send") == 0) {
        int hostCable = 0;
        if (char *colon = strchr(cable, ':')) {
            hostCable = atoi(colon + 1) - 1;
            *colon = '\0';
        }
        int port = midiPortByName(cable);
        if (port < 0 || consumed == 0) {
            return "error: vmidi send port1|port2|ctrl|din1|din2|host1[:CABLE]|host2[:CABLE] HEX";
        }
        std::vector<uint8_t> bytes;
        const char *p = arguments + consumed;
        while (*p) {
            while (*p == ' ') {
                p++;
            }
            if (!*p) {
                break;
            }
            unsigned value;
            int used = 0;
            if (sscanf(p, "%2x%n", &value, &used) != 1 || used == 0) {
                return "error: bad hex";
            }
            bytes.push_back((uint8_t)value);
            p += used;
        }
        if (port >= hostMidiHostPort1) {
            if (hostCable < 0 || hostCable > 15) {
                return "error: cable 1-16";
            }
            midiFromUsbHostDevice(port - hostMidiHostPort1, hostCable, bytes.data(), bytes.size(),
                                  "vmidi");
        } else {
            midiFromOutside(port, bytes.data(), bytes.size(), "vmidi");
        }
        return "ok";
    }
    return "error: vmidi send CABLE HEX | vmidi log on|off";
}

bool controlOpen(unsigned port)
{
    controlSocket = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (controlSocket < 0) {
        perror("control: socket");
        return false;
    }
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(controlSocket, (sockaddr *)&address, sizeof address) < 0) {
        fprintf(stderr, "control: cannot bind to UDP port %u: %s\n", port, strerror(errno));
        close(controlSocket);
        controlSocket = -1;
        return false;
    }
    fprintf(stderr, "host: control port 127.0.0.1:%u\n", port);
    return true;
}

void controlClose(void)
{
    if (controlSocket >= 0) {
        close(controlSocket);
        controlSocket = -1;
    }
}

static timespec startTime = {};

void controlStartClock(void)
{
    clock_gettime(CLOCK_MONOTONIC, &startTime);
}

static double uptimeSeconds(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - startTime.tv_sec) + (now.tv_nsec - startTime.tv_nsec) / 1e9;
}

static std::string handle(const char *command, const sockaddr_in &sender)
{
    char word[32] = "";
    int argument = -1;
    sscanf(command, "%31s %d", word, &argument);

    if (strcmp(word, "ping") == 0) {
        return "pong";
    }
    if (strcmp(word, "uptime") == 0) {
        HostStats stats = hostStats();
        char reply[256];
        snprintf(reply,
                 sizeof reply,
                 "uptime %.3f loops %llu timers %llu preempted %llu longest-pass-us %u heap %zu "
                 "heap-peak %zu",
                 uptimeSeconds(),
                 (unsigned long long)loopStats.passes,
                 (unsigned long long)stats.timerCalls,
                 (unsigned long long)stats.preemptRuns,
                 loopStats.longestPassUs,
                 hostHeapUsed(),
                 hostHeapPeak());
        return reply;
    }
    if (strcmp(word, "tasks") == 0) {
        return hostTaskReport();
    }
    if (strcmp(word, "logsearch") == 0) {
        const char *pattern = command + strlen("logsearch");
        while (*pattern == ' ') {
            pattern++;
        }
        try {
            std::regex re(pattern, std::regex::extended);
            std::string log = hostLogTail(5000), found = "none";
            size_t start = 0;
            while (start < log.size()) {
                size_t end = log.find('\n', start);
                if (end == std::string::npos) {
                    end = log.size();
                }
                std::string line = log.substr(start, end - start);
                if (std::regex_search(line, re)) {
                    found = line;
                }
                start = end + 1;
            }
            return found;
        } catch (const std::regex_error &) {
            return "error: bad regular expression";
        }
    }
    if (strcmp(word, "log") == 0) {
        return hostLogTail(argument > 0 ? argument : 20);
    }
    if (strcmp(word, "load") == 0) {
        /* load FILE [SLOT]: written into the card and switched to, with no
         * MIDI upload (the firmware loads it as a preset switch does) */
        char file[1024] = "";
        int slot = 1;
        if (sscanf(command, "%*s %1023s %d", file, &slot) < 1 || slot < 1 || slot > 72) {
            return "error: load FILE [SLOT 1-72]";
        }
        std::string problem = loadPreset(file, slot, "", hostCardRoot(), "");
        if (!problem.empty()) {
            return "error: " + problem;
        }
        const uint8_t sw[] = { 0xF0, 0x00, 0x21, 0x45, 0x09, 0x08,
                               (uint8_t)((slot - 1) / 12), (uint8_t)((slot - 1) % 12), 0xF7 };
        hostMidiIn(2, sw, sizeof sw);
        return "ok slot " + std::to_string(slot);
    }
    if (strcmp(word, "screenshot") == 0) {
        static int count = 0;
        char file[1024] = "";
        char mode[16] = "";
        if (sscanf(command, "%*s %1023s %15s", file, mode) < 1) {
            snprintf(file, sizeof file, "screenshot-%d.png", ++count);
        }
        if (strcmp(mode, "hires") == 0) {
#ifdef HOST_WITH_HIRES
            if (hiresScale() == 0) {
                return "error: no hi-res display (--hires N)";
            }
            if (!hiresScreenshot(file)) {
                return std::string("error: cannot write ") + file;
            }
            return std::string("ok ") + file;
#else
            return "error: built without the hi-res display";
#endif
        } else if (mode[0]) {
            return "error: screenshot [FILE [hires]]";
        }
        if (!hostScreenshot(file)) {
            return std::string("error: cannot write ") + file;
        }
        return std::string("ok ") + file;
    }
    if (strcmp(word, "pixel") == 0) {
        int x = -1, y = -1, width, height;
        hostPanelSize(&width, &height);
        if (sscanf(command, "%*s %d %d", &x, &y) != 2 || x < 0 || y < 0 || x >= width
            || y >= height) {
            return "error: pixel X Y";
        }
        char reply[16];
        snprintf(reply, sizeof reply, "%06X", hostPanelPixel(x, y));
        return reply;
    }
    if (strcmp(word, "touch") == 0 || strcmp(word, "touchdown") == 0
        || strcmp(word, "touchmove") == 0) {
        int x, y, ms = 100;
        if (sscanf(command, "%*s %d %d %d", &x, &y, &ms) < 2) {
            return std::string("error: ") + word + " X Y";
        }
        if (strcmp(word, "touch") == 0) {
            hostInputTouch(x, y, ms);
        } else if (strcmp(word, "touchdown") == 0) {
            hostInputTouchDown(x, y);
        } else {
            hostInputTouchMove(x, y);
        }
        return "ok";
    }
    if (strcmp(word, "touchup") == 0) {
        hostInputTouchUp();
        return "ok";
    }
    /* with --panel compact, pot and potTouch 1-6 are the encoders of the
     * active row (panelmux.h); rawpot and rawpotTouch are the firmware's
     * 12 pots always */
    bool raw = strcmp(word, "rawpot") == 0 || strcmp(word, "rawpotTouch") == 0;
    if (strcmp(word, "pot") == 0 || strcmp(word, "rawpot") == 0) {
        int n, steps;
        if (sscanf(command, "%*s %d %d", &n, &steps) != 2 || n < 1 || n > 12) {
            return "error: pot N STEPS (N 1-12)";
        }
        int pot = n - 1;
        if (!raw && panelMuxEnabled() && n <= 6) {
            pot = panelMuxPot(n - 1);
        }
        hostInputPot(pot, steps * hostKnobStep, true);
        return "ok";
    }
    if (strcmp(word, "potTouch") == 0 || strcmp(word, "rawpotTouch") == 0) {
        int n, on;
        if (sscanf(command, "%*s %d %d", &n, &on) != 2 || n < 1 || n > 12) {
            return "error: potTouch N 0|1 (N 1-12)";
        }
        if (!raw && panelMuxEnabled() && n <= 6) {
            panelMuxEncoderTouch(n - 1, on != 0);
        } else {
            hostInputPotTouch(n - 1, on != 0);
        }
        return "ok";
    }
    if (strcmp(word, "row") == 0) {
        /* the compact panel's active row, 1-6 */
        if (!panelMuxEnabled()) {
            return "error: row: not the compact panel (--panel compact)";
        }
        return "row " + std::to_string(panelMuxActiveRow() + 1);
    }
    if (strcmp(word, "button") == 0) {
        static const char *const names[] = { "leftTop",  "leftMiddle",  "leftBottom",
                                             "rightTop", "rightMiddle", "rightBottom" };
        char name[32] = "", action[16] = "";
        sscanf(command, "%*s %31s %15s", name, action);
        /* the compact panel's row buttons: row1-row6 */
        if (strncasecmp(name, "row", 3) == 0 && name[3] >= '1' && name[3] <= '6' && !name[4]) {
            if (!panelMuxEnabled()) {
                return "error: button rowN: not the compact panel (--panel compact)";
            }
            int row = name[3] - '1';
            if (strcmp(action, "down") == 0) {
                panelMuxRowButton(row, true);
            } else if (strcmp(action, "up") == 0) {
                panelMuxRowButton(row, false);
            } else {
                panelMuxRowPress(row, 120);
            }
            return "ok";
        }
        int button = -1;
        for (int i = 0; i < 6; i++) {
            if (strcasecmp(name, names[i]) == 0 || (name[0] == '1' + i && name[1] == 0)) {
                button = i;
            }
        }
        if (button < 0) {
            return "error: button leftTop|leftMiddle|leftBottom|rightTop|rightMiddle|rightBottom "
                   "[down|up]";
        }
        if (strcmp(action, "down") == 0) {
            hostInputButton(button, true);
        } else if (strcmp(action, "up") == 0) {
            hostInputButton(button, false);
        } else {
            hostInputButtonPress(button, 120);
        }
        return "ok";
    }
#ifdef HOST_WITH_QTQUICK
    /* the Qt front end's window (--ui qt), when it is the open one */
    if (qtWindowIsOpen()) {
        if (strcmp(word, "wscreenshot") == 0) {
            char file[1024] = "";
            if (sscanf(command, "%*s %1023s", file) != 1) {
                return "error: wscreenshot FILE";
            }
            std::string result = qtWindowScreenshot(file);
            return result.empty() ? std::string("ok ") + file : result;
        }
        if (strcmp(word, "wpixel") == 0) {
            int x = -1, y = -1;
            sscanf(command, "%*s %d %d", &x, &y);
            return qtWindowPixel(x, y);
        }
        if (strcmp(word, "winput") == 0) {
            std::string result = qtWindowInput(command + strlen("winput"));
            return result.empty() ? "ok" : result;
        }
        if (strcmp(word, "wstats") == 0) {
            return qtWindowStats();
        }
    }
#endif
#ifdef HOST_WITH_WINDOW
    if (strcmp(word, "wscreenshot") == 0) {
        char file[1024] = "";
        if (sscanf(command, "%*s %1023s", file) != 1) {
            return "error: wscreenshot FILE";
        }
        std::string result = windowScreenshot(file);
        return result.empty() ? std::string("ok ") + file : result;
    }
    if (strcmp(word, "wpixel") == 0) {
        int x = -1, y = -1;
        sscanf(command, "%*s %d %d", &x, &y);
        return windowPixel(x, y);
    }
    if (strcmp(word, "winput") == 0) {
        std::string result = windowInput(command + strlen("winput"));
        return result.empty() ? "ok" : result;
    }
#endif
    if (strcmp(word, "vmidi") == 0) {
        return vmidiCommand(command + strlen("vmidi"), sender);
    }
    if (strcmp(word, "pipe") == 0) {
        return pipeCommand(command + strlen("pipe"), sender);
    }
    if (strcmp(word, "quit") == 0) {
        quitRequested = true;
        return "bye";
    }
    return std::string("error: unknown command: ") + command;
}

void controlPoll(void)
{
    if (controlSocket < 0) {
        return;
    }
    for (;;) {
        /* a UDP datagram is at most 65507 bytes; MSG_TRUNC tells the real
         * length, so a longer one is refused rather than run cut short */
        static char buffer[65536];
        sockaddr_in sender;
        socklen_t senderLength = sizeof sender;
        ssize_t length = recvfrom(controlSocket, buffer, sizeof buffer - 1, MSG_TRUNC,
                                  (sockaddr *)&sender, &senderLength);
        if (length <= 0) {
            return;
        }
        if ((size_t)length > sizeof buffer - 1) {
            std::string reply = "error: command too long (" + std::to_string(length) + " bytes)";
            sendto(controlSocket, reply.data(), reply.size(), 0, (sockaddr *)&sender,
                   senderLength);
            continue;
        }
        buffer[length] = '\0';
        while (length > 0 && (buffer[length - 1] == '\n' || buffer[length - 1] == '\r')) {
            buffer[--length] = '\0';
        }
        std::string reply = handle(buffer, sender);
        if (reply.empty()) {
            continue; /* a one-way datagram (pipe sample) */
        }
        sendto(controlSocket, reply.data(), reply.size(), 0, (sockaddr *)&sender, senderLength);
    }
}
