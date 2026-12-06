#!/usr/bin/env python3
"""anton_remote.py - sends one command to the control port of build/anton
and prints the reply (the pattern of cynthian/port tools/mdtctl.py).

    tools/anton_remote.py [--port N] [--timeout S] COMMAND [ARG...]
    e.g. tools/anton_remote.py uptime; tools/anton_remote.py quit
"""
import argparse
import socket
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, default=5000)
    parser.add_argument("--timeout", type=float, default=2.0)
    parser.add_argument("command", nargs="+")
    args = parser.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(args.timeout)
    sock.sendto(" ".join(args.command).encode(), ("127.0.0.1", args.port))
    try:
        reply, _ = sock.recvfrom(65536)
    except socket.timeout:
        print("no reply on 127.0.0.1:%d" % args.port, file=sys.stderr)
        return 1
    text = reply.decode(errors="replace")
    print(text, end="" if text.endswith("\n") else "\n")
    return 1 if text.startswith("error") else 0


if __name__ == "__main__":
    sys.exit(main())
