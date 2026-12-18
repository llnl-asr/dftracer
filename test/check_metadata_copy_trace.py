#!/usr/bin/env python3
"""Validate the trace of test/c/test_metadata_copy.c: the COPY_REGION event
and the COPY_RECORD record hold the text the buffer had at the copy call, not
the text written after.

usage: check_metadata_copy_trace.py "<trace glob>"
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "pc"))
from trace_io import iter_events, newest

FIRST = "first, a value longer than the small-string buffer"
WANT = {
    "COPY_REGION": {"text": FIRST, "typed": FIRST, "none": ""},
    "COPY_RECORD": {"text": FIRST},
}


def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def main():
    trace = newest(sys.argv[1])
    if trace is None:
        fail(f"no trace files match {sys.argv[1]}")
    events = {name: [] for name in WANT}
    for ev in iter_events([trace]):
        if ev.get("name") in events:
            events[ev["name"]].append(ev)
    for name, want_args in WANT.items():
        if len(events[name]) != 1:
            fail(f"found {len(events[name])} {name} events, want 1")
        args = events[name][0].get("args", {})
        for key, want in want_args.items():
            if args.get(key) != want:
                fail(f"{name} args.{key} is {args.get(key)!r}, want {want!r}")
    print("OK")


if __name__ == "__main__":
    main()
