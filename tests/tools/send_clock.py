#!/usr/bin/env python3
"""send_clock.py - MIDI clock pulses into a cable of a running build/electra
(the control port's "vmidi send"), each at its own time on one schedule
from the start, so a late pulse (a loaded machine) does not delay the ones
after it and the tempo the firmware measures stays the one asked for.

    tests/tools/send_clock.py --port N [--cable port1] [--bpm 125] [--pulses 96]
"""
import argparse
import socket
import sys
import time

sys.dont_write_bytecode = True


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--cable", default="port1")
    parser.add_argument("--bpm", type=float, default=125.0)
    parser.add_argument("--pulses", type=int, default=96)
    args = parser.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(2.0)
    address = ("127.0.0.1", args.port)
    interval = 60.0 / (24.0 * args.bpm)
    command = ("vmidi send %s F8" % args.cable).encode()
    start = time.monotonic()
    for i in range(args.pulses):
        delay = start + i * interval - time.monotonic()
        if delay > 0:
            time.sleep(delay)
        sock.sendto(command, address)
        # the reply ("ok"); "vmidi" datagrams of a subscriber are not ours
        while True:
            reply = sock.recv(65536).decode(errors="replace")
            if not reply.startswith("vmidi ") and not reply.startswith("pipe sample "):
                break
    return 0


if __name__ == "__main__":
    sys.exit(main())
