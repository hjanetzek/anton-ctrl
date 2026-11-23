#!/usr/bin/env python3
"""switch_notes.py - a sequencer playing, then a preset switch mid-note:
every note sounding when the preset ends gets its note-off, and a running
clock its Stop (tests/realworld.sh; the clean preset switch, TODO.md).

    tests/tools/switch_notes.py --port N [--before "CMD;CMD"] [--play MS]

--before: control-port commands that start the sequencer (";" between them,
"wait MS" waits). The preset then plays for --play ms, is switched away
(09 08 00 01, bank 1 slot 2), and for a second after that what the firmware
sends is checked. Exit 0 when every sounding note was ended and, if clock
pulses went out, a Stop followed them on the same cable.
"""
import argparse
import socket
import sys
import time

sys.dont_write_bytecode = True


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--before", default="")
    parser.add_argument("--play", type=int, default=2500)
    args = parser.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(0.05)
    address = ("127.0.0.1", args.port)
    midi = []  # (time, cable, bytes)

    def collect(until):
        while time.time() < until:
            try:
                reply, _ = sock.recvfrom(65536)
            except socket.timeout:
                continue
            text = reply.decode(errors="replace")
            if text.startswith("vmidi "):
                words = text.split()
                midi.append((time.time(), words[1], [int(w, 16) for w in words[2:] if w != "..."]))

    def command(text):
        sock.sendto(text.encode(), address)
        collect(time.time() + 0.05)

    # up when the control port answers
    for _ in range(100):
        sock.sendto(b"ping", address)
        try:
            sock.recvfrom(65536)
            break
        except socket.timeout:
            pass
    command("vmidi log on")
    for step in filter(None, (s.strip() for s in args.before.split(";"))):
        if step.startswith("wait "):
            collect(time.time() + int(step.split()[1]) / 1000.0)
        else:
            command(step)
    collect(time.time() + args.play / 1000.0)

    def state():
        """what sounds now, per cable, channel and note; which cables get a clock"""
        sounding = {}
        clocked = set()
        for _, cable, data in midi:
            if not data:
                continue
            status = data[0]
            if status == 0xF8:
                clocked.add(cable)
            elif status & 0xF0 in (0x80, 0x90) and len(data) >= 3:
                key = (cable, status & 0x0F, data[1])
                # as a synth hears it: a note-on retriggers, one note-off ends
                sounding[key] = status & 0xF0 == 0x90 and data[2] > 0
        return {k for k, on in sounding.items() if on}, clocked

    # mid-note: switched as soon as a note sounds (within 3 s)
    deadline = time.time() + 3.0
    sounding, clocked = state()
    while not sounding and time.time() < deadline:
        collect(time.time() + 0.002)
        sounding, clocked = state()
    switched = time.time()
    played = sum(1 for _, _, d in midi if d and d[0] & 0xF0 == 0x90 and len(d) >= 3 and d[2] > 0)

    command("vmidi send ctrl F0 00 21 45 09 08 00 01 F7")
    collect(time.time() + 1.0)
    after = [(c, d) for t, c, d in midi if t >= switched]
    ended = set()
    stopped = set()
    for cable, data in after:
        if not data:
            continue
        status = data[0]
        if status == 0xFC:
            stopped.add(cable)
        elif len(data) >= 3 and (status & 0xF0 == 0x80 or (status & 0xF0 == 0x90 and data[2] == 0)):
            ended.add((cable, status & 0x0F, data[1]))
    hanging = sorted(k for k in sounding if k not in ended)
    unstopped = sorted(c for c in clocked if c not in stopped)
    print("played %d notes; %d sounding at the switch, %d hanging after it; clock on %s, "
          "Stop on %s" % (played, len(sounding), len(hanging), sorted(clocked) or "-",
                          sorted(stopped) or "-"))
    for cable, channel, note in hanging:
        history = " ".join(
            "%+.0fms:%s" % ((t - switched) * 1000, " ".join("%02X" % b for b in d))
            for t, c, d in midi
            if c == cable and len(d) >= 3 and d[0] & 0x0F == channel and d[1] == note
            and d[0] & 0xF0 in (0x80, 0x90))
        print("hanging: %s channel %d note %d (%s)" % (cable, channel + 1, note, history[-300:]))
    if played == 0 or not sounding:
        print("nothing played" if played == 0 else "no note sounding to switch in")
        return 1
    return 1 if hanging or unstopped else 0


if __name__ == "__main__":
    sys.exit(main())
