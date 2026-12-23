/*
 * jackrec.c - a JACK audio recorder for tests/mpe_jack_test.py: connects its
 * input to a port (a synth's audio output; a client's name without ":":
 * its first audio output) and writes what it hears, mono 32-bit floats, to
 * a file; prints "rate RATE start ABSFRAME" once it records (the absolute
 * frame of the file's first sample). --midi-from SRC: SRC (a MIDI output)
 * connected to that client's first MIDI input as well.
 *
 *   jackrec PORT FILE SECONDS [--wait S] [--midi-from SRC]
 *
 * Exit 2 when the port cannot be found or connected, 3 without a server.
 */
#include <jack/jack.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static jack_client_t *client;
static jack_port_t *in;
static float *buffer;
static size_t capacity = 0;
static atomic_size_t written = 0;
static atomic_uint startFrame = 0;
static atomic_int started = 0;
static atomic_int resetAsk = 0; /* main: record from the next cycle on */

static int process(jack_nframes_t nframes, void *arg)
{
    (void)arg;
    const float *s = jack_port_get_buffer(in, nframes);
    if (atomic_exchange(&resetAsk, 0)) {
        atomic_store(&written, 0);
        atomic_store(&startFrame, jack_last_frame_time(client));
        atomic_store(&started, 1);
    }
    if (!atomic_load(&started)) {
        return 0;
    }
    size_t at = atomic_load(&written);
    size_t n = nframes;
    if (at + n > capacity) {
        n = capacity - at;
    }
    memcpy(buffer + at, s, n * sizeof(float));
    atomic_store(&written, at + n);
    return 0;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: jackrec PORT FILE SECONDS [--wait S]\n");
        return 1;
    }
    const char *port = argv[1];
    const char *file = argv[2];
    const double seconds = atof(argv[3]);
    double waitFor = 0;
    const char *midiFrom = NULL;
    for (int i = 4; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--wait") == 0) {
            waitFor = atof(argv[++i]);
        } else if (strcmp(argv[i], "--midi-from") == 0) {
            midiFrom = argv[++i];
        }
    }
    char name[64];
    snprintf(name, sizeof name, "jackrec-%d", (int)getpid());
    jack_status_t status;
    client = jack_client_open(name, JackNoStartServer, &status);
    if (!client) {
        fprintf(stderr, "jackrec: no JACK server\n");
        return 3;
    }
    const jack_nframes_t rate = jack_get_sample_rate(client);
    capacity = (size_t)(seconds * rate) + 8192;
    buffer = calloc(capacity, sizeof(float));
    in = jack_port_register(client, "in", JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0);
    jack_set_process_callback(client, process, NULL);
    if (!buffer || jack_activate(client) != 0) {
        fprintf(stderr, "jackrec: cannot activate\n");
        return 3;
    }
    const double t0 = now();
    char source[320];
    snprintf(source, sizeof source, "%s", port);
    char midiTo[320] = "";
    for (;;) {
        if (!strchr(port, ':')) {
            /* the client's first audio output, its first MIDI input */
            char pattern[256];
            snprintf(pattern, sizeof pattern, "^%s:", port);
            const char **outs =
                jack_get_ports(client, pattern, JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput);
            const char **ins = jack_get_ports(client, pattern, JACK_DEFAULT_MIDI_TYPE, JackPortIsInput);
            if (outs && outs[0]) {
                snprintf(source, sizeof source, "%s", outs[0]);
            }
            if (ins && ins[0]) {
                snprintf(midiTo, sizeof midiTo, "%s", ins[0]);
            }
            jack_free(outs);
            jack_free(ins);
        }
        if (strchr(source, ':') && (!midiFrom || midiTo[0])
            && jack_connect(client, source, jack_port_name(in)) == 0) {
            break;
        }
        if (now() - t0 >= waitFor) {
            fprintf(stderr, "jackrec: cannot connect %s\n", port);
            return 2;
        }
        usleep(10000);
    }
    while (midiFrom && jack_connect(client, midiFrom, midiTo) != 0) {
        if (now() - t0 >= waitFor) {
            fprintf(stderr, "jackrec: cannot connect %s\n", port);
            return 2;
        }
        usleep(10000);
    }
    /* from the next cycle after the connection */
    atomic_store(&resetAsk, 1);
    while (!atomic_load(&started)) {
        usleep(1000);
    }
    printf("rate %u start %u\n", rate, atomic_load(&startFrame));
    fflush(stdout);
    const double t1 = now();
    while (now() - t1 < seconds && atomic_load(&written) < capacity) {
        usleep(10000);
    }
    jack_deactivate(client);
    FILE *f = fopen(file, "wb");
    if (!f) {
        perror(file);
        return 1;
    }
    fwrite(buffer, sizeof(float), atomic_load(&written), f);
    fclose(f);
    jack_client_close(client);
    return 0;
}
