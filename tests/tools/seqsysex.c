/*
 * seqsysex.c - sends a SysEx message (a file of the bytes F0 ... F7) to an
 * ALSA sequencer port in fragments of a given size, the way a kernel MIDI
 * client (a USB MIDI device, snd-virmidi) delivers a long one, and prints
 * the SysEx replies that come back within a timeout. A test aid for the
 * host build's fragmented SysEx path (PLAN.md 3.5); RtMidi-based tools send
 * one event and stop at 16 KB (alsa-lib's output buffer).
 *
 *   seqsysex CLIENT:PORT FILE [FRAGMENT] [TIMEOUT_MS] [PAUSE_US]
 *     PAUSE_US: a pause after each fragment (default 0: as fast as the
 *     sequencer takes them). A user client's input pool holds about 46 KB
 *     of 256-byte fragments; when it overflows, the kernel refuses the
 *     event and, at the receiver's next read, empties the whole pool
 *     (snd_seq_read: snd_seq_fifo_clear): everything queued is lost. A
 *     long message to a user client has to be paced.
 *     FRAGMENT negative: as Chrome's ALSA Web MIDI backend sends
 *     (media/midi/midi_manager_alsa.cc): the bytes through a MIDI event
 *     encoder of -FRAGMENT bytes, each event with
 *     snd_seq_event_output_direct and its result ignored - no pacing, no
 *     retry. (A retry is wrong when another subscriber of the destination
 *     is full: the kernel delivers to the others and still reports the
 *     error, so the retry duplicates the event for them.)
 *   seqsysex CLIENT:PORT -HEX...           (e.g. -F0002145027FF7)
 *   seqsysex - ... [DELAY_MS]  no destination: to whoever subscribes to
 *     this client's port (a device plugged into build/electra --usb-host
 *     seqsysex), after DELAY_MS; the message need not be a SysEx
 */
#include <alsa/asoundlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s CLIENT:PORT FILE|-HEX [FRAGMENT] [TIMEOUT_MS]\n", argv[0]);
        return 2;
    }
    unsigned char *data = NULL;
    size_t length = 0;
    if (argv[2][0] == '-') {
        const char *hex = argv[2] + 1;
        data = malloc(strlen(hex) / 2 + 1);
        while (hex[0] && hex[1]) {
            unsigned v;
            sscanf(hex, "%2x", &v);
            data[length++] = v;
            hex += 2;
        }
    } else {
        FILE *f = fopen(argv[2], "rb");
        if (!f) {
            perror(argv[2]);
            return 1;
        }
        fseek(f, 0, SEEK_END);
        length = ftell(f);
        fseek(f, 0, SEEK_SET);
        data = malloc(length);
        if (fread(data, 1, length, f) != length) {
            return 1;
        }
        fclose(f);
    }
    int fragment = argc > 3 ? atoi(argv[3]) : 256;
    int timeout = argc > 4 ? atoi(argv[4]) : 3000;
    int pause = argc > 5 ? atoi(argv[5]) : 0;
    int delay = argc > 6 ? atoi(argv[6]) : 0;
    int retries = 0;

    snd_seq_t *seq;
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, 0) < 0) {
        fprintf(stderr, "no sequencer\n");
        return 1;
    }
    snd_seq_set_client_name(seq, "seqsysex");
    int port = snd_seq_create_simple_port(seq, "io",
                                          SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ
                                              | SND_SEQ_PORT_CAP_WRITE
                                              | SND_SEQ_PORT_CAP_SUBS_WRITE,
                                          SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (strcmp(argv[1], "-") != 0) {
        snd_seq_addr_t dest;
        if (snd_seq_parse_address(seq, &dest, argv[1]) < 0) {
            fprintf(stderr, "bad address %s\n", argv[1]);
            return 1;
        }
        snd_seq_connect_to(seq, port, dest.client, dest.port);
        snd_seq_connect_from(seq, port, dest.client, dest.port);
    }
    if (delay > 0) {
        usleep(delay * 1000);
    }
    if (data[0] != 0xF0) {
        /* not a SysEx: as one event, through the MIDI encoder */
        snd_midi_event_t *encoder;
        snd_midi_event_new(256, &encoder);
        for (size_t i = 0; i < length; i++) {
            snd_seq_event_t ev;
            snd_seq_ev_clear(&ev);
            if (snd_midi_event_encode_byte(encoder, data[i], &ev) == 1) {
                snd_seq_ev_set_source(&ev, port);
                snd_seq_ev_set_subs(&ev);
                snd_seq_ev_set_direct(&ev);
                snd_seq_event_output_direct(seq, &ev);
            }
        }
        fprintf(stderr, "sent %zu bytes\n", length);
        usleep(timeout * 1000);
        return 0;
    }

    if (fragment < 0) {
        snd_midi_event_t *encoder;
        snd_midi_event_new(-fragment, &encoder);
        int failures = 0;
        for (size_t i = 0; i < length; i++) {
            snd_seq_event_t ev;
            if (snd_midi_event_encode_byte(encoder, data[i], &ev) == 1) {
                snd_seq_ev_set_source(&ev, port);
                snd_seq_ev_set_subs(&ev);
                snd_seq_ev_set_direct(&ev);
                if (snd_seq_event_output_direct(seq, &ev) < 0) {
                    failures++;
                }
            }
        }
        fprintf(stderr, "sent %zu bytes as Chrome does (encoder of %d; %d events reported "
                        "an error)\n", length, -fragment, failures);
        fragment = 0;
    }
    for (size_t offset = 0; fragment > 0 && offset < length; offset += fragment) {
        size_t n = length - offset < (size_t)fragment ? length - offset : (size_t)fragment;
        snd_seq_event_t ev;
        snd_seq_ev_clear(&ev);
        snd_seq_ev_set_source(&ev, port);
        snd_seq_ev_set_subs(&ev);
        snd_seq_ev_set_direct(&ev);
        snd_seq_ev_set_sysex(&ev, n, data + offset);
        /* There is no flow control between sequencer clients: when the
         * receiver's input pool is full, the event is refused, and the
         * receiver loses what it had queued too (see above). Sending the
         * refused fragment again does not bring those back; the retry only
         * keeps the order of what follows. */
        int tries = 0;
        int result;
        while ((result = snd_seq_event_output_direct(seq, &ev)) < 0) {
            if (++tries > 10000) {
                fprintf(stderr, "send failed at %zu: %s\n", offset, snd_strerror(result));
                return 1;
            }
            retries++;
            usleep(1000);
        }
        if (pause > 0) {
            usleep(pause);
        }
    }
    if (fragment > 0) {
        fprintf(stderr, "sent %zu bytes in fragments of %d (%d retries)\n", length, fragment,
                retries);
    }

    /* the replies: SysEx, printed as hex, one message a line */
    int fds = snd_seq_poll_descriptors_count(seq, POLLIN);
    struct pollfd pfd[4];
    snd_seq_poll_descriptors(seq, pfd, fds, POLLIN);
    int in = 0;
    while (poll(pfd, fds, timeout) > 0) {
        snd_seq_event_t *ev;
        while (snd_seq_event_input_pending(seq, 1) > 0 && snd_seq_event_input(seq, &ev) >= 0) {
            if (ev->type != SND_SEQ_EVENT_SYSEX) {
                continue;
            }
            const unsigned char *p = ev->data.ext.ptr;
            for (unsigned i = 0; i < ev->data.ext.len; i++) {
                if (p[i] == 0xF0) {
                    in = 1;
                }
                if (in) {
                    printf("%02X%s", p[i], p[i] == 0xF7 ? "\n" : " ");
                }
                if (p[i] == 0xF7) {
                    in = 0;
                }
            }
            fflush(stdout);
        }
    }
    return 0;
}
