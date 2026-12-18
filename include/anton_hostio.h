/*
 * anton_hostio.h - libanton's host-I/O backend (API 18): a source's MIDI exchanged
 * with the caller once per cycle of the caller's audio thread, instead of a
 * JACK client. For a plugin (anton.lv2's run(), docs/lv2-plugin-plan.md P1)
 * or any host that runs its own audio cycle.
 *
 * A slot (0-71) gets a host-I/O port with anton_hostio_open, whether a
 * source is in it or not; a source loaded into it (anton_source_load with
 * jackname NULL, anton_state_set) or replaced keeps it, until
 * anton_hostio_close. Once a cycle the caller calls anton_hostio_cycle
 * with:
 *   - in: the MIDI that came in during the cycle, each message at its frame
 *     (0 .. nframes - 1) and on a port of the unit's (ANTON_PORT_*: Port 1
 *     where a host's MIDI comes in): handed to the slot's preset context at
 *     the time that frame stands for, one cycle later (as a JACK client's
 *     input), the spacing kept;
 *   - position: the host's transport at a frame of the cycle (LV2's
 *     time:Position: rolling, frame, bar, beat in the bar, meter, tempo), or
 *     NULL when the host gave none this cycle (jalv writes time:Position
 *     only when the transport changes): the last one carried on by the
 *     frames. With the runtime's transport ANTON_TRANSPORT_HOST (the same
 *     as ANTON_TRANSPORT_JACK) it is the process's transport, as JACK's is
 *     for the JACK clients: the presets' MIDI clock, Start, Stop, Continue
 *     and Song Position are made from it, and the modulation engine's
 *     pattern steps are made ahead and timed on it (docs/patterns.md
 *     "Timing (S2)"). Until a position is given the transport stands at
 *     frame 0 (as a JACK transport no one has moved; jalv gives a position
 *     only when the transport changes);
 *   - out: what the slot's preset sent that its port map routes to the
 *     chain (the JACK client's midi_out: jack_out of the load, or the map
 *     anton_source_ports gave), each message at its frame in this cycle and
 *     in frame order: a pattern's notes where the cycle's transport reaches
 *     their beat (on the host's grid: within a frame of it, however the
 *     host cuts its cycles), the rest one cycle after it was sent. What does
 *     not fit in out (out_max events, out_bytes_size bytes) stays for the
 *     next cycle.
 *
 * Time: run() is not told the time. The library takes CLOCK_MONOTONIC at
 * each cycle's call and smooths it with the frames (a delay-locked loop
 * per process): the cycle's start on the library's clock, the frames' rate,
 * and the "period" (the latency of what is not timed by the transport) the
 * mean of the cycles' lengths. Calls more than a period apart from what the
 * frames say (a host that stopped calling, freewheeled, deactivated) start
 * the loop afresh.
 *
 * No freewheel: the firmware (its Lua, the modulation engine, the steps
 * made ahead) runs on wall-clock time, so cycles faster than real time (an
 * offline export, a freewheeling host) do not play right; a plugin on this
 * backend is live only (anton.lv2 declares lv2:isLive). The transport's
 * speed is taken as rolling or not: time:speed other than 0 or 1
 * (varispeed, reverse) is rolling at the nominal rate. A port's rate is
 * fixed at anton_hostio_open: a sample-rate change needs anton_hostio_close
 * and a new port (LV2 makes a new instance anyway).
 *
 * Several host-I/O ports in one process (a host that runs several plugin
 * instances: Carla, Ardour) share the cycle: the first port called in a
 * cycle starts it (its frame counter, its time; a cycle begins when a port
 * that ran in the current one runs again, or more than half a period after
 * it began), the others join it; one of them (the first opened that
 * follows the transport) makes the presets' MIDI clock. One transport for
 * the process: a host-I/O port next to JACK clients that follow the JACK
 * transport is refused (ANTON_EBUSY), and the other way round.
 *
 * Threads: anton_hostio_open and anton_hostio_close as the other calls (any
 * thread; they wait for the firmware thread). anton_hostio_cycle is
 * real-time safe: no lock, no allocation (a semaphore post wakes the thread
 * that hands the input over). One port is cycled on one thread at a time,
 * but different ports may be cycled concurrently on different threads
 * within one cycle (Ardour, Carla's patchbay: plugins on parallel threads):
 * exactly one of them begins the shared cycle and computes its transport
 * position (compare-and-swap claims), the others take what it publishes
 * (sequence locks), waiting for it at most a moment (a bounded spin, at
 * most 0.3 ms, then the last position carried on). Otherwise a call
 * touches only its port's lock-free single-producer single-consumer rings.
 * None of the
 * other anton_* calls may be made from an audio thread: they queue to the
 * firmware thread and wait.
 */
#ifndef ANTON_HOSTIO_H
#define ANTON_HOSTIO_H

#include "anton.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* API 18: the runtime's transport from the host-I/O ports' positions (or
 * JACK's): the same value as ANTON_TRANSPORT_JACK */
#define ANTON_TRANSPORT_HOST ANTON_TRANSPORT_JACK

typedef struct anton_hostio anton_hostio;

typedef struct {
    int struct_size;   /* sizeof(anton_hostio_options): anton_hostio_options_init */
    double rate;       /* the host's sample rate (Hz) */
    int max_block;     /* the most frames a cycle may have (the first
                          period's guess; any length is taken) */
} anton_hostio_options;

void anton_hostio_options_init(anton_hostio_options *options);

/* a MIDI message at a frame of the cycle */
typedef struct {
    uint32_t frame;      /* 0 .. nframes - 1; in: in order */
    int32_t port;        /* in: the port it comes in on (ANTON_PORT_*); out:
                            the port the preset sent it on (ANTON_PORT_*:
                            PORT1 .. DIN2, USBHOST1, USBHOST2) */
    uint32_t size;       /* bytes */
    const uint8_t *data; /* in: the caller's (whole messages; SysEx whole or
                            in pieces, in order); out: in out_bytes */
} anton_hostio_event;

/* the host's transport at a frame of the cycle (LV2's time:Position) */
typedef struct {
    uint32_t at_frame;     /* the frame of the cycle it is the position of
                              (0: its start) */
    int rolling;           /* time:speed not 0 */
    double frame;          /* the transport's frame (time:frame) */
    int bbt;               /* 1: bar, bar_beat, beats_per_bar, beat_unit and
                              bpm are given; 0: only the frame (the last
                              tempo, else 120) */
    double bar;            /* 0-based (time:bar) */
    double bar_beat;       /* beats since the bar's start (time:barBeat) */
    double beats_per_bar;  /* time:beatsPerBar */
    double beat_unit;      /* time:beatUnit (4: a beat is a quarter note) */
    double bpm;            /* beats a minute (time:beatsPerMinute) */
} anton_hostio_position;

typedef struct {
    int struct_size;                       /* sizeof(anton_hostio_cycle_args) */
    uint32_t nframes;                      /* the cycle's frames (> 0) */
    const anton_hostio_event *in;          /* what came in */
    int in_count;
    const anton_hostio_position *position; /* NULL: none new */
    anton_hostio_event *out;               /* filled: out_count of them */
    int out_max;
    uint8_t *out_bytes;                    /* the out events' bytes */
    uint32_t out_bytes_size;
    int out_count;                         /* (result) */
    /* API next (results, for a struct_size that covers them): the cycle's
     * times on the library's clock (CLOCK_MONOTONIC, the delay-locked loop
     * of "Time" above, shared by the process's ports): frame 0's time and
     * the frames' rate, so the caller maps a time (a lane sample's time_us)
     * to a frame of this cycle, frame = (time_us - start_us) / us_per_frame,
     * on the same clock as the output's frames (anton.lv2's CV outputs) */
    double start_us;                       /* (result) us */
    double us_per_frame;                   /* (result) */
} anton_hostio_cycle_args;

/* (timeout_ms: both wait until the firmware thread has taken the port in
 * or out, at its next pass, whatever it says; kept for the calls' shape) */
/* A host-I/O port for slot (0-71), or NULL (anton_last_error): ANTON_EBUSY
 * the slot has one, or a JACK client (a source loaded with a jackname),
 * or JACK clients follow the JACK transport; ANTON_EINVAL a rate or
 * max_block out of range. The source in the slot (if any) sends to it from
 * now on. */
anton_hostio *anton_hostio_open(anton_runtime *rt, int slot, const anton_hostio_options *options,
                                int timeout_ms);
/* The port gone (the caller has made sure no anton_hostio_cycle runs or
 * will run on it); the source in the slot, if any, stays (unload it
 * separately). */
int anton_hostio_close(anton_hostio *io, int timeout_ms);
/* One cycle (the audio thread; real-time safe, see above): ANTON_OK and
 * args->out_count, or ANTON_EINVAL (no port, nframes 0, too small a
 * struct_size). */
int anton_hostio_cycle(anton_hostio *io, anton_hostio_cycle_args *args);

#ifdef __cplusplus
}
#endif

#endif
