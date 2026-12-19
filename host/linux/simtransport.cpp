/*
 * simtransport.cpp - a simulated host transport for the tests (see
 * simtransport.h): a second backend of the abstract transport input
 * (host/bsp/hosttransport.h) next to the JACK clients, with no server.
 */
#include "simtransport.h"
#include "hosttransport.h"
#include "hostlocale.h"
#include "hostnumber.h"

#include <atomic>
#include <math.h>
#include <mutex>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <time.h>

namespace
{

const uint32_t rate = 48000;

uint64_t monotonicMicros(void)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* the BBT of a position in beats (4/4, 1920 ticks a beat) */
void bbtOf(double beats, double bpm, bool wholeTicks, HostTransportInput &in)
{
    const double tpb = 1920;
    const double ticks = beats * tpb;
    const long absBeat = (long)floor(beats + 1e-12);
    in.bbt = true;
    in.bpm = bpm;
    in.ticksPerBeat = tpb;
    in.beatsPerBar = 4;
    in.beatType = 4;
    in.bar = (int32_t)(absBeat / 4) + 1;
    in.beat = (int32_t)(absBeat % 4) + 1;
    in.tick = ticks - absBeat * tpb;
    if (wholeTicks) {
        in.tick = floor(in.tick);
    } else {
        /* exact: as a frame offset of 0 says */
        in.bbtOffsetValid = true;
        in.bbtOffset = 0;
    }
}

HostTransportInput given;
HostTransportInput queryGiven(void *)
{
    return given;
}

/* the cycles of the commands and of the running one, one at a time */
std::mutex lock;
uint32_t frameTime = 0;

HostTransportPosition cycle(const HostTransportInput &in, uint32_t nframes, uint64_t usAt0)
{
    HostCycle c;
    c.frameTime = frameTime;
    c.nframes = nframes;
    c.rate = rate;
    c.usAt0 = usAt0;
    c.clockPort = 3;
    frameTime += nframes;
    given = in;
    HostTransportPosition out;
    hostTransportCycle(c, true, queryGiven, nullptr, out);
    return out;
}

std::string describe(const HostTransportPosition &p)
{
    char text[256];
    snprintf(text, sizeof text,
             "position %s change %u start %s beats %s origin %s gen %u genBeats %s "
             "prevGen %u prevEnd %s",
             p.rolling ? "rolling" : p.starting ? "starting" : "stopped", (unsigned)p.change,
             hostFixed(p.start, 4).c_str(), hostFixed(p.beats, 4).c_str(),
             hostFixed(p.origin, 4).c_str(), (unsigned)p.gen, hostFixed(p.genBeats, 4).c_str(),
             (unsigned)p.prevGen, hostFixed(p.prevEnd, 4).c_str());
    return text;
}

/* --- the running transport: cycles at real time --- */

struct Running {
    std::thread thread;
    std::atomic<bool> stop{ false };
    /* asked for by the commands, taken by the thread at its next cycle */
    std::atomic<double> bpm{ 120 };
    std::atomic<int64_t> locate{ -1 };
    std::atomic<int> state{ 0 }; /* 0 no change, 1 start, 2 stop */
    uint32_t nframes = 256;
};
Running *running = nullptr;

void run(Running *r, double bpm)
{
    uint64_t frame = 0;
    double beats = 0;
    bool rolling = false, starting = true;
    const uint64_t periodNs = (uint64_t)r->nframes * 1000000000ull / rate;
    timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    while (!r->stop) {
        const uint64_t usAt0 = (uint64_t)next.tv_sec * 1000000 + next.tv_nsec / 1000;
        bpm = r->bpm;
        const int64_t to = r->locate.exchange(-1);
        if (to >= 0) {
            /* a relocation: a cycle starting there first (as jackd2) */
            frame = (uint64_t)to;
            beats = to / (double)rate * bpm / 60.0;
            if (rolling) {
                rolling = false;
                starting = true;
            }
        }
        const int asked = r->state.exchange(0);
        if (asked == 1 && !rolling) {
            starting = true;
        } else if (asked == 2) {
            rolling = starting = false;
        }
        HostTransportInput in;
        in.rolling = rolling;
        in.starting = starting;
        in.frame = frame;
        bbtOf(beats, bpm, false, in);
        {
            std::lock_guard<std::mutex> guard(lock);
            cycle(in, r->nframes, usAt0);
        }
        if (rolling) {
            frame += r->nframes;
            beats += r->nframes / (double)rate * bpm / 60.0;
        }
        if (starting) {
            starting = false;
            rolling = true;
        }
        next.tv_nsec += (long)periodNs;
        while (next.tv_nsec >= 1000000000) {
            next.tv_nsec -= 1000000000;
            next.tv_sec++;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr);
    }
}

void end(void)
{
    if (running) {
        running->stop = true;
        running->thread.join();
        delete running;
        running = nullptr;
    }
}

} // namespace

std::string simTransportCommand(const char *args)
{
    char what[16] = "", a[32] = "", b[32] = "", c[32] = "", d[32] = "", e[32] = "";
    const int n = sscanf(args, "%15s %31s %31s %31s %31s %31s", what, a, b, c, d, e);
    if (n < 1) {
        HostTransportPosition p;
        return hostTransportLatest(p) ? describe(p) : "position none";
    }
    if (strcmp(what, "reset") == 0) {
        end();
        std::lock_guard<std::mutex> guard(lock);
        hostTransportReset();
        return "ok";
    }
    if (strcmp(what, "cycle") == 0 && n >= 4) {
        if (running) {
            return "error: hosttransport: running (hosttransport reset)";
        }
        HostTransportInput in;
        in.rolling = strcmp(a, "roll") == 0;
        in.starting = strcmp(a, "start") == 0;
        in.frame = (uint64_t)atoll(b);
        const double bpm = hostParseDouble(c);
        const uint32_t nframes = n >= 5 ? (uint32_t)atoi(d) : 256;
        bbtOf(in.frame / (double)rate * bpm / 60.0, bpm, n >= 6 && strcmp(e, "int") == 0, in);
        std::lock_guard<std::mutex> guard(lock);
        return describe(cycle(in, nframes, monotonicMicros()));
    }
    if (strcmp(what, "place") == 0 && n >= 4) {
        HostTransportPosition p;
        if (!hostTransportLatest(p)) {
            return "error: hosttransport: no position";
        }
        const uint32_t gen = strcmp(b, "cur") == 0    ? p.gen
                             : strcmp(b, "prev") == 0 ? p.prevGen
                                                      : (uint32_t)strtoul(b, nullptr, 10);
        bool late = false;
        const int64_t at = hostTransportPlace(p, hostParseDouble(a), gen, strcmp(c, "on") == 0, &late);
        if (at == HostPlaceLater) {
            return "later";
        }
        if (at == HostPlaceDrop) {
            return "drop";
        }
        return "frame " + std::to_string(at) + (late ? " late" : "");
    }
    if (strcmp(what, "run") == 0 && n >= 2) {
        end();
        running = new Running;
        running->bpm = hostParseDouble(a);
        running->nframes = n >= 3 ? (uint32_t)atoi(b) : 256;
        Running *r = running;
        const double bpm = hostParseDouble(a);
        running->thread = hostThread([r, bpm] { run(r, bpm); });
        return "ok";
    }
    if (!running) {
        return "error: hosttransport: not running (hosttransport run BPM)";
    }
    if (strcmp(what, "tempo") == 0 && n >= 2) {
        running->bpm = hostParseDouble(a);
    } else if (strcmp(what, "locate") == 0 && n >= 2) {
        running->locate = atoll(a);
    } else if (strcmp(what, "start") == 0) {
        running->state = 1;
    } else if (strcmp(what, "stop") == 0) {
        running->state = 2;
    } else {
        return "error: hosttransport [reset | cycle roll|start|stop FRAME BPM [NFRAMES [int]] | "
               "place BEATS cur|prev|GEN on|off | run BPM [NFRAMES] | tempo BPM | locate FRAME | "
               "start | stop]";
    }
    return "ok";
}

void simTransportEnd(void)
{
    end();
}
