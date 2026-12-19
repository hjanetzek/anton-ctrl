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
 *   load FILE [SLOT [LAYOUT]] -> a preset (.epr with its .lua, or .eproj)
 *                     into slot SLOT (1-72, default 1), checked, and
 *                     switched to; LAYOUT an .eproj's: auto (default), mk2
 *                     or mini (tools/eproj_convert.py --layout)
 *   pixel X Y      -> the panel's pixel as RRGGBB
 *   touch X Y [MS] -> a touch of MS ms (default 100) at X, Y on the screen
 *   touchdown X Y, touchmove X Y, touchup
 *   pot N STEPS    -> turn knob N (1-12, top row 1-6) by STEPS (signed) of
 *                     1/64 turn; the knob counts as touched for 300 ms
 *   potTouch N 0|1 -> touch or release knob N
 *   potSwitch N 0|1 -> push or release knob N: the control the knob turns
 *                     hears it in its setSwitchCallback (the mk2 has no knob
 *                     switch; a Mini preset's knobs are 1-4 and 7-10, its
 *                     context buttons knobs 5, 6, 11, 12: MiniLayout.h)
 *                     (--panel compact: pot, potTouch and potSwitch 1-6 are
 *                     the encoders of the active row; rawpot, rawpotTouch
 *                     and rawpotSwitch the firmware's knobs 1-12)
 *   switchControl SLOT CONTROL POT 0|1 -> push or release knob POT (1-12, one
 *                     of the control's inputs) of control CONTROL of the
 *                     preset in SLOT (1-72) to its setSwitchCallback, on
 *                     any page, on screen or not (anton_switch_control)
 *   row            -> the compact panel's active row, "row N" (1-6)
 *   button NAME [down|up] -> leftTop, leftMiddle, leftBottom, rightTop,
 *                     rightMiddle, rightBottom (or 1-6), row1-row6 (the
 *                     compact panel's row buttons); without down or up a
 *                     press of 120 ms
 *   wscreenshot FILE -> a PNG of the whole window (window mode)
 *   wpixel X Y     -> a pixel of the composed window, RRGGBB
 *   winput ...     -> Qt input events into the window as if from the user:
 *                     click/press/release/move X Y, wheel X Y N [fine],
 *                     key/keydown/keyup NAME, resize W H (the panel's
 *                     logical pixels; host/qt/frontend.cpp)
 *   wstats         -> the window's frame upload statistics since the last
 *                     call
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
 *   pipe sample BANK SLOT NAME VALUE [TIME] -> the same with no reply
 *                     (TIME: CLOCK_MONOTONIC microseconds)
 *   pipe watch on|off -> every sample the preset sends comes to this sender
 *                     as a datagram "pipe sample BANK SLOT NAME VALUE TIME"
 *                     (NAME: %XX for a space, a control character or %)
 *   pin SLOT       -> the preset in SLOT (1-72) pinned: loaded in the
 *                     background, running while another is shown
 *   unpin SLOT     -> unpinned (one in the background is suspended)
 *   lua SLOT TEXT  -> Lua run in the state of the preset of SLOT (1-72) in
 *                     memory, a pinned one too (its print() to the log)
 *   contexts       -> the presets in memory, a line each: "context BANK SLOT
 *                     [foreground] [pinned] [suspended] NAME"
 *   performance    -> Toggle Performance: the preset's performance page, or back
 *                     to its page (an error when it has none)
 *   lanes list     -> every data pipe the presets in memory acquired, a line
 *                     each, "lane BANK SLOT NAME sent N min X max Y range R"
 *                     (the values seen so far; R 0..1 or -1..1 when they fit,
 *                     else raw; "range unknown" before any; the range a
 *                     modulation declares for its pipe from the start), and the subscriber
 *                     ("subscriber HOST:PORT rate R datagrams N"); "none"
 *   lanes subscribe [HOST:]PORT [RATE] -> the lane tap: each pipe's latest
 *                     sample pushed to HOST:PORT (default 127.0.0.1) as a
 *                     datagram "lane BANK SLOT NAME VALUE", at most RATE
 *                     (1-2000, default 200) a second per pipe and only when a
 *                     new sample came; one subscriber (a new one replaces it)
 *   lanes unsubscribe
 *   state get [FILE] -> the presets in memory, their files, Lua data and
 *                     values as one JSON document (state.cpp); with FILE
 *                     written there, the reply "ok FILE BYTES" (a state is
 *                     larger than a datagram as soon as a script is)
 *   state set FILE | state set {JSON} -> restored; the reply comes when the
 *                     presets are up: "ok state restored foreground N pinned
 *                     M", or an error
 *   jack           -> the JACK client: rate, period, transport, tempo, counts
 *   hosttransport ... -> a simulated host transport, the tests' (simtransport.h)
 *   purity         -> the paint purity check (--paint-purity): its mode and
 *                     counts as JSON, {"mode","total","byApi","byControl"}
 *                     (include/anton.h "Paint purity")
 *   quit           -> bye, and the program ends
 */
#include "control.h"
#include "portmap.h"
#include "hostapi.h"
#include "hostnumber.h"
#include "hosthires.h"
#include "load.h"
#include "midi.h"
#include "panelmux.h"
#include "simtransport.h"
#include "state.h"
#ifdef HOST_WITH_JACK
#include "jackmidi.h"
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
#include <errno.h>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int controlSocket = -1;
static bool vmidiLog = false;
static sockaddr_in vmidiTarget;

void controlVmidiOut(int port, int cable, const uint8_t *message, size_t length)
{
    /* the USB HOST ports as such (the library's JACK ports) are not the
     * sockets' devices: not told */
    if (!vmidiLog || controlSocket < 0 || port >= hostMidiHostOut1) {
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

static uint64_t monotonicMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* a pipe's name for a text line: %XX for a space, a control character or % */
static void escapeName(const char *name, char *escaped, size_t size)
{
    size_t e = 0;
    for (const char *p = name; *p && e + 4 < size; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= ' ' || c == '%' || c >= 0x7F) {
            e += snprintf(escaped + e, size - e, "%%%02X", c);
        } else {
            escaped[e++] = (char)c;
        }
    }
    escaped[e] = '\0';
}

/* --- the lane tap ("lanes"): the latest sample of every pipe, pushed to a
 * subscriber as datagrams "lane BANK SLOT NAME VALUE", at most RATE a
 * second per pipe, only when a new sample came. All on the firmware thread:
 * the samples (hostPipeOut) and the flush (controlPoll). --- */

struct Lane {
    bool used;
    bool fresh;
    uint8_t bank;
    uint8_t slot;
    char name[3 * 32 + 1]; /* escaped */
    float value;
};
static const int maxLanes = 64;
static Lane lanes[maxLanes];
static bool lanesOn = false;
static sockaddr_in lanesTarget;
static double lanesRate = 200;
static uint64_t lanesNext = 0;
static uint64_t lanesSent = 0;

static void laneSample(uint8_t bank, uint8_t slot, const char *escaped, float value)
{
    Lane *free = nullptr;
    for (Lane &lane : lanes) {
        if (lane.used && lane.bank == bank && lane.slot == slot
            && strcmp(lane.name, escaped) == 0) {
            lane.value = value;
            lane.fresh = true;
            return;
        }
        if (!lane.used && !free) {
            free = &lane;
        }
    }
    if (free) {
        free->used = true;
        free->fresh = true;
        free->bank = bank;
        free->slot = slot;
        snprintf(free->name, sizeof free->name, "%s", escaped);
        free->value = value;
    }
}

static void lanesFlush(void)
{
    if (!lanesOn || controlSocket < 0) {
        return;
    }
    const uint64_t now = monotonicMicros();
    if (now < lanesNext) {
        return;
    }
    const uint64_t period = (uint64_t)(1e6 / lanesRate);
    lanesNext = lanesNext + period > now ? lanesNext + period : now + period;
    for (Lane &lane : lanes) {
        if (!lane.used || !lane.fresh) {
            continue;
        }
        lane.fresh = false;
        char text[192];
        int n = snprintf(text, sizeof text, "lane %u %u %s %s", lane.bank, lane.slot, lane.name,
                         hostGeneral(lane.value, 9).c_str());
        if (n > 0 && (size_t)n < sizeof text) {
            sendto(controlSocket, text, (size_t)n, 0, (sockaddr *)&lanesTarget,
                   sizeof lanesTarget);
            lanesSent++;
        }
    }
}

static bool parseHostPort(const char *text, sockaddr_in &address)
{
    char host[64] = "127.0.0.1";
    unsigned port = 0;
    const char *colon = strrchr(text, ':');
    if (colon) {
        size_t n = (size_t)(colon - text);
        if (n == 0 || n >= sizeof host) {
            return false;
        }
        memcpy(host, text, n);
        host[n] = '\0';
        if (sscanf(colon + 1, "%u", &port) != 1) {
            return false;
        }
    } else if (sscanf(text, "%u", &port) != 1) {
        return false;
    }
    if (port == 0 || port > 65535) {
        return false;
    }
    address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);
    if (strcmp(host, "localhost") == 0) {
        snprintf(host, sizeof host, "127.0.0.1");
    }
    return inet_pton(AF_INET, host, &address.sin_addr) == 1;
}

/* every pipe's values seen so far (whether subscribed or not), for the
 * range "lanes list" reports */
struct LaneRange {
    bool used;
    uint8_t bank;
    uint8_t slot;
    char name[3 * 32 + 1];
    float min;
    float max;
};
static LaneRange laneRanges[maxLanes];

static void laneObserve(uint8_t bank, uint8_t slot, const char *escaped, float value)
{
    LaneRange *free = nullptr;
    for (LaneRange &r : laneRanges) {
        if (r.used && r.bank == bank && r.slot == slot && strcmp(r.name, escaped) == 0) {
            r.min = value < r.min ? value : r.min;
            r.max = value > r.max ? value : r.max;
            return;
        }
        if (!r.used && !free) {
            free = &r;
        }
    }
    if (free) {
        free->used = true;
        free->bank = bank;
        free->slot = slot;
        snprintf(free->name, sizeof free->name, "%s", escaped);
        free->min = free->max = value;
    }
}

/* "lane B S NAME sent N" + " min X max Y range 0..1|-1..1|raw", or
 * " range unknown" before the first sample; a range the sender declared
 * (the modulation engine's "declared R") is the range from the start */
static std::string withRanges(const std::string &lines)
{
    std::string out;
    size_t start = 0;
    while (start < lines.size()) {
        size_t end = lines.find('\n', start);
        if (end == std::string::npos) {
            end = lines.size();
        }
        std::string line = lines.substr(start, end - start);
        unsigned bank = 0, slot = 0;
        char name[128] = "";
        if (sscanf(line.c_str(), "lane %u %u %127s", &bank, &slot, name) == 3) {
            std::string declared;
            const size_t at = line.find(" declared ");
            if (at != std::string::npos) {
                declared = line.substr(at + 10);
                line.erase(at);
            }
            std::string extra = " range " + (declared.empty() ? std::string("unknown") : declared);
            for (const LaneRange &r : laneRanges) {
                if (r.used && r.bank == bank && r.slot == slot && strcmp(r.name, name) == 0) {
                    const char *seen = (r.min >= 0 && r.max <= 1)    ? "0..1"
                                       : (r.min >= -1 && r.max <= 1) ? "-1..1"
                                                                     : "raw";
                    char text[96];
                    snprintf(text, sizeof text, " min %s max %s range %s",
                             hostGeneral(r.min, 6).c_str(), hostGeneral(r.max, 6).c_str(),
                             declared.empty() ? seen : declared.c_str());
                    extra = text;
                }
            }
            line += extra;
        }
        out += (out.empty() ? "" : "\n") + line;
        start = end + 1;
    }
    return out;
}

static std::string lanesCommand(const char *arguments, const sockaddr_in &sender)
{
    char verb[16] = "", target[96] = "";
    double rate = 200;
    int consumed = 0;
    int got = sscanf(arguments, "%15s %95s %n", verb, target, &consumed);
    if (got == 2 && consumed > 0) {
        const char *from = arguments + consumed, *stop = from;
        const double given = hostParseDouble(from, from + strlen(from), rate, &stop);
        if (stop != from) {
            rate = given;
            got = 3;
        }
    }
    if (strcmp(verb, "list") == 0) {
        std::string text = withRanges(hostDescribeLanes());
        if (lanesOn) {
            char line[160];
            char host[INET_ADDRSTRLEN] = "";
            inet_ntop(AF_INET, &lanesTarget.sin_addr, host, sizeof host);
            snprintf(line, sizeof line, "%ssubscriber %s:%u rate %s datagrams %llu",
                     text.empty() ? "" : "\n", host, ntohs(lanesTarget.sin_port),
                     hostGeneral(lanesRate, 6).c_str(),
                     (unsigned long long)lanesSent);
            text += line;
        }
        return text.empty() ? "none" : text;
    }
    if (strcmp(verb, "subscribe") == 0) {
        sockaddr_in address;
        if (got < 2 || !parseHostPort(target, address) || rate < 1 || rate > 2000) {
            return "error: lanes subscribe [HOST:]PORT [RATE 1-2000, default 200]";
        }
        lanesTarget = address;
        lanesRate = rate;
        lanesNext = 0;
        lanesSent = 0;
        for (Lane &lane : lanes) {
            lane.used = false;
        }
        lanesOn = true;
        char reply[160];
        char host[INET_ADDRSTRLEN] = "";
        inet_ntop(AF_INET, &address.sin_addr, host, sizeof host);
        snprintf(reply, sizeof reply, "ok lanes %s:%u rate %s", host, ntohs(address.sin_port),
                 hostGeneral(rate, 6).c_str());
        return reply;
    }
    if (strcmp(verb, "unsubscribe") == 0) {
        lanesOn = false;
        return "ok";
    }
    (void)sender;
    return "error: lanes list | subscribe [HOST:]PORT [RATE] | unsubscribe";
}

/* a sample a preset sent (pipe.send, firmware thread; a tap of the
 * runtime's): to the watcher and the lane tap; nothing is allocated */
static void controlPipeOut(uint8_t bank, uint8_t slot, const char *name, float value,
                           uint32_t timeUs)
{
    char escaped[3 * 32 + 1];
    escapeName(name, escaped, sizeof escaped);
    laneObserve(bank, slot, escaped, value);
    if (controlSocket < 0 || (!pipeWatch && !lanesOn)) {
        return;
    }
    if (lanesOn) {
        laneSample(bank, slot, escaped, value);
    }
    if (!pipeWatch) {
        return;
    }
    /* when it was sent, on CLOCK_MONOTONIC: the same clock in every
     * instance on this machine */
    const uint64_t time = monotonicMicros() - (uint32_t)(micros() - timeUs);
    char text[192];
    int n = snprintf(text, sizeof text, "pipe sample %u %u %s %s %llu", bank, slot, escaped,
                     hostGeneral(value, 9).c_str(), (unsigned long long)time);
    if (n <= 0 || (size_t)n >= sizeof text) {
        return;
    }
    sendto(controlSocket, text, (size_t)n, 0, (sockaddr *)&pipeWatchTarget,
           sizeof pipeWatchTarget);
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
        int at = 0;
        int got = sscanf(rest, "%u %u %127s %n", &bank, &slot, raw, &at);
        if (got == 3 && at > 0) {
            const char *from = rest + at, *stop = from;
            value = hostParseDouble(from, from + strlen(from), 0, &stop);
            if (stop != from) {
                got = 4 + (sscanf(stop, "%llu", &time) == 1 ? 1 : 0);
            }
        }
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
    return "error: pipe list | send BANK SLOT NAME VALUE | watch on|off";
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

unsigned controlOpen(unsigned port)
{
    controlSocket = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (controlSocket < 0) {
        perror("control: socket");
        return 0;
    }
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof address;
    if (bind(controlSocket, (sockaddr *)&address, sizeof address) < 0
        || getsockname(controlSocket, (sockaddr *)&address, &length) < 0) {
        fprintf(stderr, "control: cannot bind to UDP port %u: %s\n", port, strerror(errno));
        close(controlSocket);
        controlSocket = -1;
        return 0;
    }
    unsigned bound = ntohs(address.sin_port);
    /* what the presets send into pipes and out of the ports */
    runtimeAddPipeTap(controlPipeOut);
    midiAddOutputTap(controlVmidiOut);
    fprintf(stderr, "host: control port 127.0.0.1:%u\n", bound);
    return bound;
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

/* --- state get / state set (state.cpp) --- */

/* a "state set" answered when the presets are up */
static bool stateReplyPending = false;
static sockaddr_in stateReplyTo;

/* the largest reply a datagram carries */
static const size_t maxReply = 65000;

static std::string stateCommand(const char *arguments, const sockaddr_in &sender)
{
    while (*arguments == ' ') {
        arguments++;
    }
    if (strncmp(arguments, "get", 3) == 0 && (arguments[3] == ' ' || arguments[3] == '\0')) {
        const char *file = arguments + 3;
        while (*file == ' ') {
            file++;
        }
        std::string json;
        std::string problem = stateCollect(&json);
        if (!problem.empty()) {
            return "error: state get: " + problem;
        }
        if (*file) {
            FILE *out = fopen(file, "wb");
            if (!out || fwrite(json.data(), 1, json.size(), out) != json.size()) {
                if (out) {
                    fclose(out);
                }
                return std::string("error: state get: cannot write ") + file;
            }
            fclose(out);
            return std::string("ok ") + file + " " + std::to_string(json.size());
        }
        if (json.size() > maxReply) {
            return "error: state get: the state is " + std::to_string(json.size())
                   + " bytes, more than a datagram holds: use state get FILE";
        }
        return json;
    }
    if (strncmp(arguments, "set", 3) == 0 && arguments[3] == ' ') {
        if (stateReplyPending) {
            return "error: state set: one is under way";
        }
        const char *what = arguments + 4;
        while (*what == ' ') {
            what++;
        }
        std::string file = what;
        if (*what == '{') {
            /* the state itself, in the datagram */
            std::string dir = std::string(hostCardRoot()) + "/ctrlv2";
            mkdir(dir.c_str(), 0755);
            dir += "/host";
            mkdir(dir.c_str(), 0755);
            file = dir + "/state-in.json";
            FILE *out = fopen(file.c_str(), "wb");
            size_t length = strlen(what);
            if (!out || fwrite(what, 1, length, out) != length) {
                if (out) {
                    fclose(out);
                }
                return "error: state set: cannot write " + file;
            }
            fclose(out);
        }
        if (file.empty()) {
            return "error: state set FILE | state set {JSON}";
        }
        std::string problem = stateRestoreBegin(file);
        if (!problem.empty()) {
            return "error: state set: " + problem;
        }
        stateReplyPending = true;
        stateReplyTo = sender;
        return ""; /* answered when done (controlPoll) */
    }
    return "error: state get [FILE] | state set FILE | state set {JSON}";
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
                 "uptime %s loops %llu timers %llu preempted %llu longest-pass-us %u heap %zu "
                 "heap-peak %zu",
                 hostFixed(uptimeSeconds(), 3).c_str(),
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
        char layout[16] = "auto";
        int slot = 1;
        if (sscanf(command, "%*s %1023s %d %15s", file, &slot, layout) < 1 || slot < 1
            || slot > 72
            || (strcmp(layout, "auto") != 0 && strcmp(layout, "mk2") != 0
                && strcmp(layout, "mini") != 0)) {
            return "error: load FILE [SLOT 1-72 [auto|mk2|mini]]";
        }
        std::string problem = loadPreset(file, slot, "", hostCardRoot(), "", layout);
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
    if (strcmp(word, "potSwitch") == 0 || strcmp(word, "rawpotSwitch") == 0) {
        int n, on;
        if (sscanf(command, "%*s %d %d", &n, &on) != 2 || n < 1 || n > 12) {
            return "error: potSwitch N 0|1 (N 1-12)";
        }
        int knob = n - 1;
        if (strcmp(word, "potSwitch") == 0 && panelMuxEnabled() && n <= 6) {
            knob = panelMuxPot(n - 1);
        }
        if (!hostKnobSwitch(knob, on != 0)) {
            return "error: potSwitch: no preset, or knob " + std::to_string(n) + " is no pot";
        }
        return "ok";
    }
    if (strcmp(word, "switchControl") == 0) {
        int slot, control, pot, on;
        if (sscanf(command, "%*s %d %d %d %d", &slot, &control, &pot, &on) != 4 || slot < 1
            || slot > 72 || control < 1 || control > 16383 || pot < 1 || pot > 12) {
            return "error: switchControl SLOT CONTROL POT 0|1 (SLOT 1-72, POT 1-12)";
        }
        switch (hostWidgetSwitch(slot, control, pot - 1, on != 0)) {
            case 0:
                return "ok";
            case -1:
                return "error: switchControl: no control " + std::to_string(control)
                       + " in slot " + std::to_string(slot);
            case -3:
                return "error: switchControl: pot " + std::to_string(pot)
                       + " is not one of control " + std::to_string(control) + "'s inputs";
            default:
                return "error: switchControl: control " + std::to_string(control)
                       + " has no switch callback";
        }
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
    /* the window (the Qt front end), when it is open */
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
    if (strcmp(word, "wscreenshot") == 0 || strcmp(word, "wpixel") == 0
        || strcmp(word, "winput") == 0 || strcmp(word, "wstats") == 0) {
        return std::string("error: ") + word + ": no window (headless, or a build without "
               "Qt 6 Quick)";
    }
    if (strcmp(word, "vmidi") == 0) {
        return vmidiCommand(command + strlen("vmidi"), sender);
    }
    if (strcmp(word, "pipe") == 0) {
        return pipeCommand(command + strlen("pipe"), sender);
    }
    if (strcmp(word, "lanes") == 0) {
        return lanesCommand(command + strlen("lanes"), sender);
    }
    if (strcmp(word, "state") == 0) {
        return stateCommand(command + strlen("state"), sender);
    }
    if (strcmp(word, "jack") == 0) {
#ifdef HOST_WITH_JACK
        return jackMidiDescribe();
#else
        return "error: jack: built without JACK";
#endif
    }
    if (strcmp(word, "purity") == 0) {
        return hostPaintPurityJson();
    }
    if (strcmp(word, "hosttransport") == 0) {
        return simTransportCommand(command + strlen("hosttransport"));
    }
    if (strcmp(word, "pin") == 0 || strcmp(word, "unpin") == 0) {
        int slot = 0;
        if (sscanf(command, "%*s %d", &slot) != 1 || slot < 1 || slot > 72) {
            return std::string("error: ") + word + " SLOT (1-72)";
        }
        bool pin = strcmp(word, "pin") == 0;
        if (!(pin ? hostPin(slot) : hostUnpin(slot))) {
            return std::string("error: ") + word + " " + std::to_string(slot)
                   + (pin ? ": an empty slot, or too many presets in memory" : ": not pinned");
        }
        return "ok";
    }
    if (strcmp(word, "contexts") == 0) {
        return hostDescribeContexts();
    }
    if (strcmp(word, "performance") == 0) {
        return hostTogglePerformance() ? "ok" : "error: performance: the preset has none";
    }
    if (strcmp(word, "lua") == 0) {
        int slot = 0, consumed = 0;
        if (sscanf(command, "%*s %d %n", &slot, &consumed) < 1 || consumed == 0) {
            return "error: lua SLOT TEXT";
        }
        if (!hostRunLua(slot, command + consumed)) {
            return "error: lua: no preset of slot " + std::to_string(slot) + " in memory";
        }
        return "ok";
    }
    if (strcmp(word, "ports") == 0) {
        /* the port map of the preset context of SLOT (1-72) as the
         * library's anton_source_ports takes it (portmap.h): its labels in
         * the overlays in the unit's port vocabulary, the firmware's
         * windows and Lua's midi.portName/portRoute. The standalone's own
         * JACK client keeps --jack-out. Without JSON: the default. Given
         * again after a load of the slot */
        int slot = 0, consumed = 0;
        if (sscanf(command, "%*s %d %n", &slot, &consumed) < 1 || slot < 1 || slot > 72) {
            return "error: ports SLOT [JSON]";
        }
        PortMap map;
        std::string why;
        if (parsePortMap(consumed ? command + consumed : "", &map, &why) != PortMapOk) {
            return "error: ports: " + why;
        }
        int route[hostPortCount];
        if (map.given) {
            memcpy(route, map.route, sizeof route);
        } else {
            defaultPortRoutes(0, hostPresetDevicePorts(slot), route);
        }
        const HostPortMap given = hostPortMapOf(map, route);
        hostSetPortMap(slot, &given);
        return "ok " + describePortRoutes(route);
    }
    if (strcmp(word, "quit") == 0) {
        quitRequested = true;
        simTransportEnd();
        return "bye";
    }
    return std::string("error: unknown command: ") + command;
}

void controlPoll(void)
{
    if (controlSocket < 0) {
        return;
    }
    lanesFlush();
    if (stateReplyPending) {
        std::string reply;
        if (stateRestorePoll(&reply) != 0) {
            stateReplyPending = false;
            sendto(controlSocket, reply.data(), reply.size(), 0, (sockaddr *)&stateReplyTo,
                   sizeof stateReplyTo);
        }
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
            continue; /* a one-way datagram (pipe sample), or answered later (state set) */
        }
        sendto(controlSocket, reply.data(), reply.size(), 0, (sockaddr *)&sender, senderLength);
    }
}
