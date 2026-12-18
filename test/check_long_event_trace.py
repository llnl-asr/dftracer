#!/usr/bin/env python3
"""Validate the trace of test/c/test_long_event.c: every line is JSON, and the
long arg and the long metadata value are whole. With "aggregated", validate
the trace of test/c/test_long_aggregated.c: every line is JSON, and the long
aggregated row has its whole key string and all of its events.

usage: check_long_event_trace.py "<trace glob>" [aggregated]
"""
import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "pc"))
from trace_io import iter_lines, newest

LONG_ARG = 64 * 1024
LONG_META = 40 * 1000
VALUE = "z" * (LONG_ARG // 2) + '"\t' + "z" * (LONG_ARG // 2 - 2)
META = "y" * LONG_META
TABS = "\t" * 8000


def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def strings(v):
    if isinstance(v, str):
        yield v
    elif isinstance(v, dict):
        for x in v.values():
            yield from strings(x)
    elif isinstance(v, list):
        for x in v:
            yield from strings(x)


def main():
    trace = newest(sys.argv[1])
    if trace is None:
        fail(f"no trace files match {sys.argv[1]}")
    aggregated = len(sys.argv) > 2 and sys.argv[2] == "aggregated"
    value = meta = False
    rows = 0
    for n, line in enumerate(iter_lines([trace]), 1):
        try:
            ev = json.loads(line)
        except json.JSONDecodeError as e:
            fail(f"record {n} ({len(line)} bytes) is not JSON: {e}")
        found = set(strings(ev))
        if aggregated:
            if ev.get("name") == "LONG_AGG":
                if TABS not in found:
                    fail(f"record {n}: LONG_AGG has no whole tabs key")
                rows += ev.get("args", {}).get("dft_cnt", 0)
            continue
        if ev.get("name") == "LONG_EVENT" and VALUE in found:
            value = True
        meta = meta or META in found
    if aggregated:
        if rows != 3:
            fail(f"LONG_AGG rows count {rows} events, want 3")
        print("OK")
        return
    if not value:
        fail("LONG_EVENT has no whole value arg")
    if not meta:
        fail("no whole long_meta value")
    print("OK")


if __name__ == "__main__":
    main()
