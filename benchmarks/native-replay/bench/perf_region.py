#!/usr/bin/env python3
"""Usage: perf_region.py perf stat [options] -- ./native_replay INPUT striped 8 4096

Build native_replay with -DREPLAY_PERF=ON.
Accepts perf stat or perf record. The target signals the beginning and end of
the parse/replay loop. perf acknowledges each request before the target proceeds.
"""
import os
import subprocess
import sys


def main():
    args = sys.argv[1:]
    if len(args) < 4 or args[1] not in ("stat", "record") or "--" not in args[2:]:
        raise SystemExit(__doc__)
    command_read, command_write = os.pipe()
    ack_read, ack_write = os.pipe()
    fds = (command_read, command_write, ack_read, ack_write)
    command = [*args[:2], "-D", "-1", "--control", f"fd:{command_read},{ack_write}", *args[2:]]
    env = dict(os.environ, LLCPP_PERF_COMMAND_FD=str(command_write), LLCPP_PERF_ACK_FD=str(ack_read))
    try:
        return subprocess.run(command, env=env, pass_fds=fds, timeout=180).returncode
    finally:
        for fd in fds:
            os.close(fd)


if __name__ == "__main__":
    sys.exit(main())
