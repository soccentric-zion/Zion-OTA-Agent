#!/usr/bin/env python3
"""Stand-in for `swupdate-client`: asks the fake swupdate daemon (test process) to run an install
and exits with the result. Usage: fake_swupdate_client.py -s CTRL -g PROG PACKAGE"""
import socket
import sys

args = sys.argv[1:]
ctrl = args[args.index("-s") + 1]
pkg = args[-1]
s = socket.socket(socket.AF_UNIX)
s.connect(ctrl)
s.sendall((pkg + "\n").encode())
res = s.makefile().readline().strip()
print("swupdate-client: " + res, flush=True)
sys.exit(0 if res == "OK" else 1)
