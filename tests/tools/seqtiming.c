/*
 * seqtiming.c - MIDI timing of build/electra over the ALSA sequencer, as an
 * outside client sees it (TODO.md R5): every event is stamped with
 * CLOCK_MONOTONIC as it is read. Optionally switches pages all the while
 * (SysEx 09 0A on CTRL), which is what holds the firmware's main loop.
 *
 *   seqtiming CLIENT [-t SECONDS] [-s MS] [-n PAGES] [-x HEX] MODE
 *     -t SECONDS  how long to measure (default 5)
 *     -s MS       a page switch every MS ms, through pages 0..PAGES-1
 *                 (-n, default 2); 0: none (default)
 *     -x HEX      a SysEx to CTRL first (e.g. Lua to start the clock),
 *                 then a second's wait
 *     -o PORT     the port the firmware's output is read from (default 3,
 *                 MIDI 1)
 *   MODE
 *     clock BPM   MIDI clock (F8) arriving on -o: the pulses' deviation
 *                 from the ideal grid at BPM (24 a quarter note), and the
 *                 intervals
 *     latency MS  a CC (channel 16, CC 3, a counter) to CLIENT:0 (Port 1)
 *                 every MS ms; the time until it comes back on -o (the
 *                 router forwards Port 1 to MIDI 1)
 *     notes CH STEP_US  note-ons on channel CH (1-16) arriving on -o, e.g.
 *                 a sequencer's: their deviation from a grid of STEP_US
 *                 (each note on some step of it)
 *
 * Prints one summary line of "key=value"s (microseconds) on stdout.
 */
#include <alsa/asoundlib.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static int compare(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

static snd_seq_t *seq;
static int port;
static int client;

static void send_sysex(const unsigned char *data, size_t length)
{
    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_source(&ev, port);
    snd_seq_ev_set_dest(&ev, client, 2);
    snd_seq_ev_set_direct(&ev);
    snd_seq_ev_set_sysex(&ev, length, (void *)data);
    snd_seq_event_output_direct(seq, &ev);
}

static void send_cc(int value)
{
    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    snd_seq_ev_set_source(&ev, port);
    snd_seq_ev_set_dest(&ev, client, 0);
    snd_seq_ev_set_direct(&ev);
    snd_seq_ev_set_controller(&ev, 15, 3, value);
    snd_seq_event_output_direct(seq, &ev);
}

int main(int argc, char **argv)
{
    double seconds = 5;
    int switchMs = 0;
    int pages = 2;
    int outPort = 3;
    unsigned char first[16384];
    size_t firstLength = 0;
    int opt;
    while ((opt = getopt(argc, argv, "t:s:n:x:o:")) != -1) {
        switch (opt) {
            case 't':
                seconds = atof(optarg);
                break;
            case 's':
                switchMs = atoi(optarg);
                break;
            case 'n':
                pages = atoi(optarg);
                break;
            case 'o':
                outPort = atoi(optarg);
                break;
            case 'x':
                for (const char *h = optarg; h[0] && h[1] && firstLength < sizeof first;) {
                    unsigned v;
                    if (h[0] == ' ') {
                        h++;
                        continue;
                    }
                    sscanf(h, "%2x", &v);
                    first[firstLength++] = v;
                    h += 2;
                }
                break;
            default:
                return 2;
        }
    }
    if (argc - optind < 3) {
        fprintf(stderr, "usage: %s [-t S] [-s MS] [-n N] [-x HEX] [-o PORT] CLIENT clock BPM|latency MS|"
                        "notes CH STEP_US\n",
                argv[0]);
        return 2;
    }
    client = atoi(argv[optind]);
    const char *mode = argv[optind + 1];
    double parameter = atof(argv[optind + 2]);
    int clockMode = strcmp(mode, "clock") == 0;
    int notesMode = strcmp(mode, "notes") == 0;
    double step = 0;
    if (notesMode) {
        if (argc - optind < 4) {
            fprintf(stderr, "notes CH STEP_US\n");
            return 2;
        }
        step = atof(argv[optind + 3]);
        /* listened for like the clock */
        clockMode = 1;
    }
    if (!clockMode && strcmp(mode, "latency") != 0) {
        fprintf(stderr, "mode: clock, latency or notes\n");
        return 2;
    }

    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, 0) < 0) {
        fprintf(stderr, "no sequencer\n");
        return 1;
    }
    snd_seq_set_client_name(seq, "seqtiming");
    port = snd_seq_create_simple_port(seq, "io",
                                      SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_WRITE
                                          | SND_SEQ_PORT_CAP_SUBS_WRITE,
                                      SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (snd_seq_connect_from(seq, port, client, outPort) < 0) {
        fprintf(stderr, "cannot connect from %d:%d\n", client, outPort);
        return 1;
    }
    int fds = snd_seq_poll_descriptors_count(seq, POLLIN);
    struct pollfd pfd[4];
    snd_seq_poll_descriptors(seq, pfd, fds, POLLIN);

    if (firstLength > 0) {
        send_sysex(first, firstLength);
        usleep(1000000);
    }
    /* what arrived before the measurement starts */
    snd_seq_drop_input(seq);

    size_t capacity = 1 << 20;
    int64_t *times = malloc(capacity * sizeof *times);
    int64_t *sent = calloc(128, sizeof *sent);
    size_t count = 0;
    size_t lost = 0, ccSent = 0;
    int counter = 0;
    int page = 0;
    int switches = 0;
    int64_t start = now_us();
    int64_t end = start + (int64_t)(seconds * 1e6);
    int64_t nextSwitch = switchMs > 0 ? start + switchMs * 1000 : INT64_MAX;
    int64_t nextCc = clockMode ? INT64_MAX : start + 20000;

    for (;;) {
        int64_t now = now_us();
        if (now >= end) {
            break;
        }
        if (now >= nextSwitch) {
            page = (page + 1) % pages;
            unsigned char sw[] = { 0xF0, 0x00, 0x21, 0x45, 0x09, 0x0A, (unsigned char)page, 0xF7 };
            send_sysex(sw, sizeof sw);
            switches++;
            nextSwitch += switchMs * 1000;
        }
        if (now >= nextCc) {
            /* a CC not answered by the time its value comes round again
             * (128 periods later) is lost */
            counter = (counter + 1) % 128;
            if (sent[counter] != 0) {
                lost++;
            }
            sent[counter] = now_us();
            send_cc(counter);
            ccSent++;
            /* not in step with the page switches: a little extra each time */
            nextCc += (int64_t)(parameter * 1000) + (ccSent % 7) * 300;
        }
        int64_t wait = end;
        if (nextSwitch < wait) {
            wait = nextSwitch;
        }
        if (nextCc < wait) {
            wait = nextCc;
        }
        int timeout = (int)((wait - now + 999) / 1000);
        if (poll(pfd, fds, timeout < 0 ? 0 : timeout) <= 0) {
            continue;
        }
        snd_seq_event_t *ev;
        while (snd_seq_event_input_pending(seq, 1) > 0 && snd_seq_event_input(seq, &ev) >= 0) {
            int64_t t = now_us();
            if (notesMode) {
                if (ev->type == SND_SEQ_EVENT_NOTEON && ev->data.note.velocity > 0
                    && ev->data.note.channel == (int)parameter - 1 && count < capacity) {
                    times[count++] = t;
                }
            } else if (clockMode && ev->type == SND_SEQ_EVENT_CLOCK && count < capacity) {
                times[count++] = t;
            } else if (!clockMode && ev->type == SND_SEQ_EVENT_CONTROLLER
                       && ev->data.control.channel == 15 && ev->data.control.param == 3) {
                int v = ev->data.control.value & 127;
                if (sent[v] != 0 && count < capacity) {
                    times[count++] = t - sent[v];
                    sent[v] = 0;
                }
            }
        }
    }

    if (notesMode) {
        if (count < 4) {
            printf("notes=%zu error=too-few\n", count);
            return 1;
        }
        /* each note's place on the grid, relative to the first, folded to
         * within half a step; then about their mean */
        double *d = malloc(count * sizeof *d);
        double mean = 0;
        for (size_t i = 0; i < count; i++) {
            double r = fmod((double)(times[i] - times[0]), step);
            if (r > step / 2) {
                r -= step;
            }
            d[i] = r;
            mean += r;
        }
        mean /= count;
        double worst = 0, sum2 = 0;
        for (size_t i = 0; i < count; i++) {
            double e = d[i] - mean;
            sum2 += e * e;
            if (fabs(e) > worst) {
                worst = fabs(e);
            }
        }
        printf("notes=%zu step=%.0f jitter_max=%.0f jitter_rms=%.0f switches=%d\n", count, step,
               worst, sqrt(sum2 / count), switches);
        return 0;
    }
    if (clockMode) {
        if (count < 10) {
            printf("pulses=%zu error=too-few\n", count);
            return 1;
        }
        double period = 60e6 / (24.0 * parameter);
        /* the grid: the ideal period, placed where the pulses are on
         * average (the firmware's clock and ours run from the same
         * CLOCK_MONOTONIC, so no drift to fit) */
        double offset = 0;
        for (size_t i = 0; i < count; i++) {
            offset += (double)(times[i] - times[0]) - i * period;
        }
        offset /= count;
        double worst = 0, sum2 = 0;
        for (size_t i = 0; i < count; i++) {
            double d = (double)(times[i] - times[0]) - i * period - offset;
            sum2 += d * d;
            if (fabs(d) > worst) {
                worst = fabs(d);
            }
        }
        int64_t minInterval = INT64_MAX, maxInterval = 0;
        for (size_t i = 1; i < count; i++) {
            int64_t d = times[i] - times[i - 1];
            if (d < minInterval) {
                minInterval = d;
            }
            if (d > maxInterval) {
                maxInterval = d;
            }
        }
        double expected = (double)(times[count - 1] - times[0]) / period + 1;
        printf("pulses=%zu expected=%.0f period=%.0f jitter_max=%.0f jitter_rms=%.0f "
               "interval_min=%lld interval_max=%lld switches=%d\n",
               count, expected, period, worst, sqrt(sum2 / count), (long long)minInterval,
               (long long)maxInterval, switches);
    } else {
        if (count == 0) {
            printf("answered=0 sent=%zu error=none-answered\n", ccSent);
            return 1;
        }
        qsort(times, count, sizeof *times, compare);
        double mean = 0;
        for (size_t i = 0; i < count; i++) {
            mean += times[i];
        }
        mean /= count;
        printf("answered=%zu sent=%zu lost=%zu min=%lld median=%lld mean=%.0f p99=%lld max=%lld "
               "switches=%d\n",
               count, ccSent, lost, (long long)times[0], (long long)times[count / 2], mean,
               (long long)times[(count * 99) / 100], (long long)times[count - 1], switches);
    }
    return 0;
}
