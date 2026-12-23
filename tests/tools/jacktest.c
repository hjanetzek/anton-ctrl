/*
 * jacktest.c - the other end of build/anton's JACK MIDI client, for
 * tests/jack_test.py: a JACK client that
 *   - reads TARGET:midi_out and prints every event with its frame (absolute
 *     and on the transport) and whether the transport was rolling;
 *   - writes into TARGET:Port 1 in (note actions);
 *   - with --master BPM, is the timebase master (4/4, 1920 ticks a beat, BBT
 *     from the transport's frame at a constant tempo) - as zynseq is; with
 *     --stall as well, its tick does not advance within a beat (it stays 0
 *     while bar and beat move on), as stock zynseq's does; with
 *     --tempo-change FRAME:BPM the tempo is BPM from that frame on (the BBT
 *     and bar_start_tick from that tempo map); with --bbt-offset (and
 *     --stall) it sets JackBBTFrameOffset: bbt_offset the frames since the
 *     beat began, so the stalled BBT (tick 0) says where the beat began;
 *   - runs a script of actions at given times: start, stop, locate=FRAME,
 *     note=NUMBER (a note on and off into Port 1 in), on=NUMBER and
 *     off=NUMBER (a note on, a note off), sysex=HEXBYTES (one SysEx message
 *     into Port 1 in: sysex=F0002145027FF7), longsysex=LENGTH,PIECE (an
 *     F0 7D ... F7 message of LENGTH bytes, byte k = k % 128 for k = 2 ..
 *     LENGTH - 2, sent in events of PIECE bytes, one a cycle),
 *     cc=NUMBER,VALUE (a control change on channel 1 into Port 1 in),
 *     play (--play's stream from the next cycle on),
 *     clockstart and clockstop (with --clock BPM: a MIDI clock master into
 *     Port 1 in: Start and the first Clock at frame 0 of the next cycle,
 *     then a Clock every 1/24 beat at its frame, rounded to the nearest;
 *     Stop. The first Clock's frame is printed: "clk0 ABSFRAME
 *     FRAMESPERPULSE").
 *
 *   jacktest TARGET [--master BPM [--stall] [--bbt-offset] [--tempo-change FRAME:BPM]]
 *            [--seconds S] [--wait S] [--trace] [--times] [--from PORT] [--no-input] [--no-read]
 *            [--clock BPM] [--play FILE] [T:ACTION ...]
 *
 * --play FILE: a stream into TARGET:Port 1 in, each line "MS HEX" (a
 * message, 1-3 bytes, MS milliseconds after the play's start: the first
 * cycle after the 0:play action), each at its frame (the play's first
 * frame + MS * rate / 1000, rounded); printed as it is written: "pl
 * ABSFRAME HEX" (tests/mpe_jack_test.py).
 *
 * --from PORT: read TARGET:PORT instead of TARGET:midi_out (the port map's
 * tests: "usbhost1", "Port 2 out").
 *
 * --no-read: do not read TARGET:midi_out (a clock master into a target
 * another client reads).
 *
 * --no-input: do not connect into TARGET:Port 1 in (no actions into it):
 * the graph then has no loop, and the server runs TARGET before this
 * client in every cycle, so what TARGET writes in a cycle is read in the
 * same one (pipewire may order a loop either way).
 *
 * --wait S: the target's ports may come up to S seconds later (a client
 * being made); connected as soon as they are there.
 *   jacktest TARGET --list      the target's MIDI ports: "out NAME", "in NAME"
 *
 * Output, one line each:
 *   rate RATE period FRAMES
 *   act ABSFRAME ACTION
 *   ev ABSFRAME TRANSPORTFRAME ROLLING HEX...         (the first 8 bytes)
 *   sx ABSFRAME SIZE SUM      after an ev line of more than 8 bytes: its size and
 *                             the sum of its bytes
 *   tp ABSFRAME STATE FRAME BBTVALID BAR BEAT TICK BPM   (--trace: each cycle)
 *   et USECS     (--times: after each ev line) its frame's time by the server's
 *                clock (jack_frames_to_time: the delay-locked loop's, the
 *                time a client placing a message stamped with a time uses)
 * Exit 2 when the ports cannot be found or connected, 3 without a server.
 */
#include <jack/jack.h>
#include <jack/midiport.h>
#include <jack/transport.h>

#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static jack_client_t *client;
static jack_port_t *in, *out;
static double bpm = 120;

/* events from the process thread to main, through a simple ring */
#define MAXEV 65536
struct Event {
    jack_nframes_t frame;
    jack_nframes_t transportFrame;
    int rolling;
    int length;
    unsigned char bytes[8];
    uint32_t size; /* the whole event's */
    uint32_t sum;  /* its bytes' sum (an "sx" line for an event over 8 bytes) */
    jack_time_t usecs; /* --times: its frame's time */
};
static int printTimes = 0;
static struct Event events[MAXEV];
static atomic_uint evHead, evTail;

/* notes and control changes to send, from main to the process thread */
static atomic_int noteToSend = -1;
static atomic_int noteOnToSend = -1, noteOffToSend = -1;
/* longsysex: the message and how far it has gone (the process thread
 * sends a piece a cycle) */
static unsigned char longBytes[65536];
static int longLength = 0, longPiece = 1;
static atomic_int longAt = 0; /* < longLength: still to go */
/* --play: the stream (frames from the play's start), how far it has gone */
#define MAXPLAY 8192
static struct {
    double ms;
    unsigned char bytes[3];
    int size;
    jack_nframes_t frame;
} play[MAXPLAY];
static int playCount = 0;
static atomic_int playAsk = 0;  /* 1: start at the next cycle */
static int playing = 0, playNext = 0;
static jack_nframes_t playStart = 0;
static atomic_uint playHead = 0, playTail = 0; /* the written ones, for main */
static jack_nframes_t playWritten[MAXPLAY];
static int playWrittenIndex[MAXPLAY];
/* --tempo-change: bpm until changeFrame, changeBpm after */
static double changeFrame = -1, changeBpm = 120;
/* --bbt-offset */
static int bbtOffset = 0;
static atomic_int ccToSend = -1; /* number << 8 | value */
static unsigned char sysexBytes[256];
static atomic_int sysexToSend = 0; /* its length, when it is to go */
/* --stall: the tick stays at the beat's start */
static int stallTick = 0;
/* --clock BPM: the MIDI clock master's tempo, 0 none; asked to start (1)
 * or stop (2); the first Clock's frame once started */
static double clockBpm = 0;
static atomic_int clockAsk = 0;
static int clockRunning = 0;
static jack_nframes_t clockFrame0 = 0;
static long clockPulse = 0;
static atomic_uint clockFirst = 0; /* clockFrame0 + 1 for main, once */

/* --trace: the transport each cycle (main prints it) */
static int traceTransport = 0;
#define MAXTP 8192
struct Cycle {
    jack_nframes_t frame;
    int state;
    jack_position_t pos;
};
static struct Cycle cyclesSeen[MAXTP];
static atomic_uint tpHead, tpTail;

static void timebase(jack_transport_state_t state, jack_nframes_t nframes, jack_position_t *pos,
                     int newPosition, void *arg)
{
    (void)state;
    (void)nframes;
    (void)newPosition;
    (void)arg;
    const double rate = (double)pos->frame_rate;
    double tpb = 1920;
    /* beats at the frame, through the tempo map */
    double beats, tempo = bpm;
    if (changeFrame >= 0 && pos->frame >= changeFrame) {
        beats = changeFrame / (rate * 60.0) * bpm + (pos->frame - changeFrame) / (rate * 60.0) * changeBpm;
        tempo = changeBpm;
    } else {
        beats = pos->frame / (rate * 60.0) * bpm;
    }
    long absTick = (long)(beats * tpb);
    long absBeat = absTick / (long)tpb;
    pos->valid = JackPositionBBT;
    pos->beats_per_bar = 4;
    pos->beat_type = 4;
    pos->ticks_per_beat = tpb;
    pos->beats_per_minute = tempo;
    pos->bar = (int32_t)(absBeat / 4);
    pos->beat = (int32_t)(absBeat - pos->bar * 4 + 1);
    pos->tick = stallTick ? 0 : (int32_t)(absTick - absBeat * (long)tpb);
    pos->bar_start_tick = pos->bar * 4 * tpb;
    pos->bar++;
    if (bbtOffset && stallTick) {
        /* the BBT (the beat's start) was frames ago */
        pos->valid |= JackBBTFrameOffset;
        pos->bbt_offset = (jack_nframes_t)((beats - (double)absBeat) * 60.0 / tempo * rate + 0.5);
    }
}

static int process(jack_nframes_t nframes, void *arg)
{
    (void)arg;
    jack_position_t pos;
    jack_transport_state_t state = jack_transport_query(client, &pos);
    int rolling = state == JackTransportRolling;
    jack_nframes_t base = jack_last_frame_time(client);
    if (traceTransport) {
        unsigned head = atomic_load(&tpHead);
        if (head - atomic_load(&tpTail) < MAXTP) {
            cyclesSeen[head % MAXTP].frame = base;
            cyclesSeen[head % MAXTP].state = state;
            cyclesSeen[head % MAXTP].pos = pos;
            atomic_store(&tpHead, head + 1);
        }
    }

    void *ib = jack_port_get_buffer(in, nframes);
    uint32_t count = jack_midi_get_event_count(ib);
    for (uint32_t i = 0; i < count; i++) {
        jack_midi_event_t e;
        if (jack_midi_event_get(&e, ib, i) != 0) {
            continue;
        }
        unsigned head = atomic_load(&evHead);
        if (head - atomic_load(&evTail) >= MAXEV) {
            continue;
        }
        struct Event *ev = &events[head % MAXEV];
        ev->frame = base + e.time;
        ev->usecs = printTimes ? jack_frames_to_time(client, ev->frame) : 0;
        ev->transportFrame = pos.frame + (rolling ? e.time : 0);
        ev->rolling = rolling;
        ev->length = e.size < 8 ? (int)e.size : 8;
        memcpy(ev->bytes, e.buffer, ev->length);
        ev->size = (uint32_t)e.size;
        ev->sum = 0;
        for (size_t k = 0; k < e.size; k++) {
            ev->sum += e.buffer[k];
        }
        atomic_store(&evHead, head + 1);
    }

    void *ob = jack_port_get_buffer(out, nframes);
    jack_midi_clear_buffer(ob);
    int note = atomic_exchange(&noteToSend, -1);
    if (note >= 0) {
        unsigned char on[3] = { 0x90, (unsigned char)note, 100 };
        unsigned char off[3] = { 0x80, (unsigned char)note, 0 };
        jack_midi_event_write(ob, 0, on, 3);
        jack_midi_event_write(ob, nframes / 2, off, 3);
    }
    int on = atomic_exchange(&noteOnToSend, -1);
    if (on >= 0) {
        unsigned char m[3] = { 0x90, (unsigned char)on, 100 };
        jack_midi_event_write(ob, 0, m, 3);
    }
    int off = atomic_exchange(&noteOffToSend, -1);
    if (off >= 0) {
        unsigned char m[3] = { 0x80, (unsigned char)off, 0 };
        jack_midi_event_write(ob, 0, m, 3);
    }
    int at = atomic_load(&longAt);
    if (at < longLength) {
        int n = longLength - at < longPiece ? longLength - at : longPiece;
        if (jack_midi_event_write(ob, 0, longBytes + at, (size_t)n) == 0) {
            atomic_store(&longAt, at + n);
        }
    }
    int cc = atomic_exchange(&ccToSend, -1);
    if (cc >= 0) {
        unsigned char change[3] = { 0xB0, (unsigned char)((cc >> 8) & 0x7F),
                                    (unsigned char)(cc & 0x7F) };
        jack_midi_event_write(ob, nframes - 1, change, 3);
    }
    int sysex = atomic_exchange(&sysexToSend, 0);
    if (sysex > 0) {
        jack_midi_event_write(ob, 0, sysexBytes, (size_t)sysex);
    }
    if (atomic_exchange(&playAsk, 0) && !playing) {
        playing = 1;
        playNext = 0;
        playStart = base;
    }
    while (playing && playNext < playCount) {
        const jack_nframes_t at =
            playStart + (jack_nframes_t)floor(play[playNext].ms * jack_get_sample_rate(client) / 1000.0 + 0.5);
        if ((int32_t)(at - (base + nframes)) >= 0) {
            break;
        }
        const jack_nframes_t offset = (int32_t)(at - base) < 0 ? 0 : at - base;
        if (jack_midi_event_write(ob, offset, play[playNext].bytes, (size_t)play[playNext].size) != 0) {
            break; /* the rest next cycle */
        }
        unsigned head = atomic_load(&playHead);
        if (head - atomic_load(&playTail) < MAXPLAY) {
            playWritten[head % MAXPLAY] = base + offset;
            playWrittenIndex[head % MAXPLAY] = playNext;
            atomic_store(&playHead, head + 1);
        }
        playNext++;
    }
    if (clockBpm > 0) {
        const double perPulse = 60.0 * jack_get_sample_rate(client) / (24.0 * clockBpm);
        int ask = atomic_exchange(&clockAsk, 0);
        if (ask == 1 && !clockRunning) {
            unsigned char start = 0xFA;
            jack_midi_event_write(ob, 0, &start, 1);
            clockRunning = 1;
            clockFrame0 = base;
            clockPulse = 0;
            atomic_store(&clockFirst, base + 1);
        } else if (ask == 2 && clockRunning) {
            unsigned char stop = 0xFC;
            jack_midi_event_write(ob, 0, &stop, 1);
            clockRunning = 0;
        }
        while (clockRunning) {
            const jack_nframes_t at = clockFrame0 + (jack_nframes_t)floor(clockPulse * perPulse + 0.5);
            if ((int32_t)(at - (base + nframes)) >= 0) {
                break;
            }
            unsigned char tick = 0xF8;
            jack_midi_event_write(ob, (int32_t)(at - base) < 0 ? 0 : at - base, &tick, 1);
            clockPulse++;
        }
    }
    return 0;
}

static void drain(void)
{
    while (atomic_load(&evTail) != atomic_load(&evHead)) {
        struct Event *ev = &events[atomic_load(&evTail) % MAXEV];
        printf("ev %u %u %d", ev->frame, ev->transportFrame, ev->rolling);
        for (int i = 0; i < ev->length; i++) {
            printf(" %02X", ev->bytes[i]);
        }
        printf("\n");
        if (printTimes) {
            printf("et %llu\n", (unsigned long long)ev->usecs);
        }
        if (ev->size > 8) {
            printf("sx %u %u %u\n", ev->frame, ev->size, ev->sum);
        }
        atomic_fetch_add(&evTail, 1);
    }
    while (atomic_load(&playTail) != atomic_load(&playHead)) {
        const unsigned k = atomic_load(&playTail) % MAXPLAY;
        const int at = playWrittenIndex[k];
        printf("pl %u", playWritten[k]);
        for (int i = 0; i < play[at].size; i++) {
            printf(" %02X", play[at].bytes[i]);
        }
        printf("\n");
        atomic_fetch_add(&playTail, 1);
    }
    unsigned first = atomic_exchange(&clockFirst, 0);
    if (first) {
        printf("clk0 %u %.6f\n", first - 1, 60.0 * jack_get_sample_rate(client) / (24.0 * clockBpm));
    }
    while (atomic_load(&tpTail) != atomic_load(&tpHead)) {
        struct Cycle *c = &cyclesSeen[atomic_load(&tpTail) % MAXTP];
        printf("tp %u %d %u %d %d %d %d %.3f\n", c->frame, c->state, c->pos.frame,
               (c->pos.valid & JackPositionBBT) ? 1 : 0, c->pos.bar, c->pos.beat, c->pos.tick,
               c->pos.beats_per_minute);
        atomic_fetch_add(&tpTail, 1);
    }
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: jacktest TARGET [--master BPM [--stall]] [--seconds S] [--wait S] "
                        "[T:ACTION ...]\n");
        return 1;
    }
    const char *target = argv[1];
    double seconds = 5;
    double waitFor = 0;
    int master = 0;
    const char *fromPort = "midi_out";
    int noInput = 0;
    int noRead = 0;
    struct {
        double at;
        char action[64];
        int done;
    } script[64];
    int steps = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--master") == 0 && i + 1 < argc) {
            master = 1;
            bpm = atof(argv[++i]);
        } else if (strcmp(argv[i], "--bbt-offset") == 0) {
            bbtOffset = 1;
        } else if (strcmp(argv[i], "--tempo-change") == 0 && i + 1 < argc && strchr(argv[i + 1], ':')) {
            changeFrame = atof(argv[++i]);
            changeBpm = atof(strchr(argv[i], ':') + 1);
        } else if (strcmp(argv[i], "--stall") == 0) {
            stallTick = 1;
        } else if (strcmp(argv[i], "--no-input") == 0) {
            noInput = 1;
        } else if (strcmp(argv[i], "--no-read") == 0) {
            noRead = 1;
        } else if (strcmp(argv[i], "--clock") == 0 && i + 1 < argc) {
            clockBpm = atof(argv[++i]);
        } else if (strcmp(argv[i], "--trace") == 0) {
            traceTransport = 1;
        } else if (strcmp(argv[i], "--times") == 0) {
            printTimes = 1;
        } else if (strcmp(argv[i], "--wait") == 0 && i + 1 < argc) {
            waitFor = atof(argv[++i]);
        } else if (strcmp(argv[i], "--from") == 0 && i + 1 < argc) {
            fromPort = argv[++i];
        } else if (strcmp(argv[i], "--play") == 0 && i + 1 < argc) {
            FILE *f = fopen(argv[++i], "r");
            char line[256];
            while (f && playCount < MAXPLAY && fgets(line, sizeof line, f)) {
                char *hex = NULL;
                const double ms = strtod(line, &hex);
                int n = 0;
                for (char *h = hex; *h && n < 3;) {
                    while (*h == ' ' || *h == '\t') {
                        h++;
                    }
                    if (!h[0] || !h[1] || h[0] == '\n') {
                        break;
                    }
                    char pair[3] = { h[0], h[1], 0 };
                    play[playCount].bytes[n++] = (unsigned char)strtol(pair, NULL, 16);
                    h += 2;
                }
                if (n > 0) {
                    play[playCount].ms = ms;
                    play[playCount].size = n;
                    playCount++;
                }
            }
            if (f) {
                fclose(f);
            }
        } else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            seconds = atof(argv[++i]);
        } else if (steps < 64 && strchr(argv[i], ':')) {
            script[steps].at = atof(argv[i]);
            snprintf(script[steps].action, sizeof script[steps].action, "%s",
                     strchr(argv[i], ':') + 1);
            script[steps].done = 0;
            steps++;
        }
    }

    char name[64];
    snprintf(name, sizeof name, "jacktest-%d", (int)getpid());
    jack_status_t status;
    client = jack_client_open(name, JackNoStartServer, &status);
    if (!client) {
        fprintf(stderr, "jacktest: no JACK server\n");
        return 3;
    }
    if (argc > 2 && strcmp(argv[2], "--list") == 0) {
        /* the target's MIDI ports, outputs then inputs, in JACK's order */
        char pattern[256];
        snprintf(pattern, sizeof pattern, "^%s:", target);
        const char **outs = jack_get_ports(client, pattern, JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput);
        const char **ins = jack_get_ports(client, pattern, JACK_DEFAULT_MIDI_TYPE, JackPortIsInput);
        for (int i = 0; outs && outs[i]; i++) {
            printf("out %s\n", outs[i]);
        }
        for (int i = 0; ins && ins[i]; i++) {
            printf("in %s\n", ins[i]);
        }
        jack_free(outs);
        jack_free(ins);
        jack_client_close(client);
        return 0;
    }
    in = jack_port_register(client, "in", JACK_DEFAULT_MIDI_TYPE, JackPortIsInput, 0);
    out = jack_port_register(client, "out", JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput, 0);
    jack_set_process_callback(client, process, NULL);
    if (jack_activate(client) != 0) {
        fprintf(stderr, "jacktest: cannot activate\n");
        return 3;
    }
    if (master && jack_set_timebase_callback(client, 0, timebase, NULL) != 0) {
        fprintf(stderr, "jacktest: cannot be the timebase master\n");
        return 2;
    }
    char from[256], to[256];
    snprintf(from, sizeof from, "%s:%s", target, fromPort);
    snprintf(to, sizeof to, "%s:Port 1 in", target);
    double waitStart = now();
    while (!noRead && jack_connect(client, from, jack_port_name(in)) != 0) {
        if (now() - waitStart >= waitFor) {
            fprintf(stderr, "jacktest: cannot connect to %s's ports\n", target);
            return 2;
        }
        usleep(1000);
    }
    if (!noInput && jack_connect(client, jack_port_name(out), to) != 0) {
        fprintf(stderr, "jacktest: cannot connect to %s's ports\n", target);
        return 2;
    }
    printf("rate %u period %u\n", jack_get_sample_rate(client), jack_get_buffer_size(client));
    fflush(stdout);

    double start = now();
    while (now() - start < seconds) {
        double t = now() - start;
        for (int i = 0; i < steps; i++) {
            if (script[i].done || t < script[i].at) {
                continue;
            }
            script[i].done = 1;
            const char *a = script[i].action;
            if (strcmp(a, "start") == 0) {
                jack_transport_start(client);
            } else if (strcmp(a, "stop") == 0) {
                jack_transport_stop(client);
            } else if (strncmp(a, "locate=", 7) == 0) {
                jack_transport_locate(client, (jack_nframes_t)atol(a + 7));
            } else if (strncmp(a, "note=", 5) == 0) {
                atomic_store(&noteToSend, atoi(a + 5));
            } else if (strncmp(a, "sysex=", 6) == 0) {
                int n = 0;
                for (const char *h = a + 6; h[0] && h[1] && n < (int)sizeof sysexBytes; h += 2) {
                    char pair[3] = { h[0], h[1], 0 };
                    sysexBytes[n++] = (unsigned char)strtol(pair, NULL, 16);
                }
                atomic_store(&sysexToSend, n);
            } else if (strncmp(a, "on=", 3) == 0) {
                atomic_store(&noteOnToSend, atoi(a + 3));
            } else if (strncmp(a, "off=", 4) == 0) {
                atomic_store(&noteOffToSend, atoi(a + 4));
            } else if (strncmp(a, "longsysex=", 10) == 0 && strchr(a, ',')
                       && atomic_load(&longAt) >= longLength) {
                atomic_store(&longAt, 1 << 30); /* nothing goes while it is filled */
                int length = atoi(a + 10);
                if (length < 3) {
                    length = 3;
                }
                if (length > (int)sizeof longBytes) {
                    length = (int)sizeof longBytes;
                }
                longBytes[0] = 0xF0;
                longBytes[1] = 0x7D;
                for (int k = 2; k < length - 1; k++) {
                    longBytes[k] = (unsigned char)(k % 128);
                }
                longBytes[length - 1] = 0xF7;
                longPiece = atoi(strchr(a, ',') + 1);
                if (longPiece < 1) {
                    longPiece = 1;
                }
                longLength = length;
                atomic_store(&longAt, 0);
            } else if (strcmp(a, "clockstart") == 0) {
                atomic_store(&clockAsk, 1);
            } else if (strcmp(a, "play") == 0) {
                atomic_store(&playAsk, 1);
            } else if (strcmp(a, "clockstop") == 0) {
                atomic_store(&clockAsk, 2);
            } else if (strncmp(a, "cc=", 3) == 0 && strchr(a, ',')) {
                atomic_store(&ccToSend, (atoi(a + 3) << 8) | atoi(strchr(a, ',') + 1));
            }
            printf("act %u %s\n", jack_frame_time(client), a);
        }
        drain();
        fflush(stdout);
        usleep(2000);
    }
    drain();
    if (master) {
        jack_transport_stop(client);
        jack_release_timebase(client);
    }
    jack_deactivate(client);
    jack_client_close(client);
    return 0;
}
