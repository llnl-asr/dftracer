#!/usr/bin/env python3
"""Verify that POSIX exec* interceptors record every argv entry.

usage: check_exec_args_trace.py "<trace glob>"
"""
import glob
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "pc"))
from trace_io import iter_events

EXPECTED = {
    "execv": [f"v_arg{i}" for i in range(12)],
    "execvp": [f"vp_arg{i}" for i in range(12)],
    "execvpe": [f"vpe_arg{i}" for i in range(12)],
    "execve": [f"ve_arg{i}" for i in range(12)],
    "execl": ["l_arg0", "l_arg1"],
    "execlp": ["lp_arg0", "lp_arg1"],
}


def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def main():
    pattern = sys.argv[1]
    files = sorted(glob.glob(pattern))
    if not files:
        fail(f"no trace files match {pattern}")
    hashes = {}
    events = {}
    for ev in iter_events(files):
        name = ev.get("name")
        args = ev.get("args") or {}
        if name == "FH" and "value" in args and "name" in args:
            hashes[args["value"]] = args["name"]
        elif name in EXPECTED:
            events[name] = args

    for call, want_args in EXPECTED.items():
        if call not in events:
            fail(f"missing {call} event in {', '.join(files)}")
        args = events[call]
        for idx, want in enumerate(want_args):
            key = f"arg{idx}_hash"
            if key not in args:
                fail(f"{call}: missing {key} (present keys: {sorted(args)})")
            got = hashes.get(args[key])
            if got != want:
                fail(f"{call}: {key} resolved to {got!r}, expected {want!r}")

    print(f"OK: all 6 exec* calls recorded all 12 argv entries in {len(files)} file(s)")


if __name__ == "__main__":
    main()
