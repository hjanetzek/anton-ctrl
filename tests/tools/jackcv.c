/*
 * jackcv.c - records a JACK client's CV (audio) output ports, for
 * tests/lv2cv_test.py --jack (anton.lv2's lane_1 .. lane_4 in jalv): a JACK
 * client with an input port per recorded port, connected to TARGET:PORT,
 * writing each cycle to OUT; before that, each port's JACK metadata
 * signal-type (http://jackaudio.org/metadata/signal-type: "CV" where the host
 * sets it, as jalv built with metadata does).
 *
 *   jackcv TARGET OUT SECONDS PORT...
 *
 * Output, one line each:
 *   rate RATE period FRAMES
 *   type PORT VALUE         (the port's signal-type, "-" none)
 *   done CYCLES
 * OUT: per cycle a u32 frame count, a u32 frame time (jack_last_frame_time),
 * then the ports' samples (f32 each, port after port).
 * Exit 2 when a port cannot be found or connected, 3 without a server.
 */
#include <jack/jack.h>
#include <jack/metadata.h>
#include <jack/uuid.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAXPORTS 8
#define RING (1 << 24) /* floats */

static jack_client_t *client;
static jack_port_t *ins[MAXPORTS];
static int nports;
static float *ring;
static volatile uint64_t written; /* floats, by the process callback */
static volatile int stop;

static int process(jack_nframes_t n, void *arg)
{
    (void)arg;
    if (stop) {
        return 0;
    }
    uint64_t w = written;
    const uint32_t head[2] = { n, jack_last_frame_time(client) };
    if (w + 2 + (uint64_t)n * nports > RING) {
        stop = 1;
        return 0;
    }
    memcpy(&ring[w], head, sizeof head);
    w += 2;
    for (int p = 0; p < nports; p++) {
        const float *in = jack_port_get_buffer(ins[p], n);
        memcpy(&ring[w], in, n * sizeof(float));
        w += n;
    }
    __atomic_store_n(&written, w, __ATOMIC_RELEASE);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: %s TARGET OUT SECONDS PORT...\n", argv[0]);
        return 1;
    }
    const char *target = argv[1];
    const double seconds = atof(argv[3]);
    nports = argc - 4 > MAXPORTS ? MAXPORTS : argc - 4;
    jack_status_t status;
    client = jack_client_open("jackcv", JackNoStartServer, &status);
    if (!client) {
        return 3;
    }
    ring = calloc(RING, sizeof(float));
    for (int p = 0; p < nports; p++) {
        char name[64];
        snprintf(name, sizeof name, "in_%d", p);
        ins[p] = jack_port_register(client, name, JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0);
    }
    jack_set_process_callback(client, process, NULL);
    printf("rate %u period %u\n", jack_get_sample_rate(client), jack_get_buffer_size(client));
    for (int p = 0; p < nports; p++) {
        char source[320];
        snprintf(source, sizeof source, "%s:%s", target, argv[4 + p]);
        jack_port_t *port = jack_port_by_name(client, source);
        if (!port) {
            fprintf(stderr, "no port %s\n", source);
            return 2;
        }
        char *value = NULL, *type = NULL;
        if (jack_get_property(jack_port_uuid(port), JACK_METADATA_SIGNAL_TYPE, &value, &type) == 0
            && value) {
            printf("type %s %s\n", argv[4 + p], value);
            jack_free(value);
            if (type) {
                jack_free(type);
            }
        } else {
            printf("type %s -\n", argv[4 + p]);
        }
    }
    fflush(stdout);
    if (jack_activate(client)) {
        return 3;
    }
    for (int p = 0; p < nports; p++) {
        char source[320];
        snprintf(source, sizeof source, "%s:%s", target, argv[4 + p]);
        if (jack_connect(client, source, jack_port_name(ins[p]))) {
            fprintf(stderr, "cannot connect %s\n", source);
            return 2;
        }
    }
    usleep((useconds_t)(seconds * 1e6));
    stop = 1;
    usleep(100000);
    jack_deactivate(client);
    const uint64_t w = __atomic_load_n(&written, __ATOMIC_ACQUIRE);
    FILE *out = fopen(argv[2], "wb");
    if (!out) {
        perror(argv[2]);
        return 1;
    }
    fwrite(ring, sizeof(float), (size_t)w, out);
    fclose(out);
    uint64_t cycles = 0;
    for (uint64_t r = 0; r < w;) {
        uint32_t n;
        memcpy(&n, &ring[r], 4);
        r += 2 + (uint64_t)n * nports;
        cycles++;
    }
    printf("done %llu\n", (unsigned long long)cycles);
    jack_client_close(client);
    return 0;
}
