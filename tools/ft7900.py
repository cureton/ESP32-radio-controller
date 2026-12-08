#!/usr/bin/env python3
"""Send commands to the FT7900 radio controller over Wi-Fi.

    tools/ft7900.py [--host ft7900.local] show
    tools/ft7900.py "menu DIMMER" "tune 146.52"
    tools/ft7900.py --watch          # print display changes until Ctrl+C

The password comes from $FT7900_PASSWORD, or else ~/.config/ft7900-password.
Each argument is one command; output is printed as it arrives. Exit status
is 1 if any command ends with an error.
"""

import argparse
import os
import socket
import sys


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--host", default=os.environ.get("FT7900_HOST", "ft7900.local"))
    ap.add_argument("--port", type=int, default=7900)
    ap.add_argument("--watch", action="store_true")
    ap.add_argument("commands", nargs="*")
    args = ap.parse_args()
    password = os.environ.get("FT7900_PASSWORD")
    pw_file = os.path.expanduser("~/.config/ft7900-password")
    if not password and os.path.exists(pw_file):
        with open(pw_file) as f:
            password = f.read().strip()
    if not password:
        sys.exit(f"set FT7900_PASSWORD or put the password in {pw_file}")

    s = socket.create_connection((args.host, args.port), timeout=60)
    f = s.makefile("rw", newline="\r\n")
    f.readline()                                    # banner
    failed = False

    def run(cmd, echo=True):
        nonlocal failed
        f.write(cmd + "\n")
        f.flush()
        while True:
            line = f.readline()
            if not line:
                sys.exit("connection closed")
            line = line.rstrip("\r\n")
            if line == "ok":
                return
            if line.startswith("error:"):
                failed = True
                print(f"{cmd}: {line}", file=sys.stderr)
                return
            if echo:
                print(line)

    run("auth " + password, echo=False)
    if failed:
        sys.exit(1)
    for cmd in args.commands:
        run(cmd)
    if args.watch:
        s.settimeout(None)
        run("watch on")
        try:
            for line in f:
                print(line.rstrip("\r\n"))
        except KeyboardInterrupt:
            pass
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
