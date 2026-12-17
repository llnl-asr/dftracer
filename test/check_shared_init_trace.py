#!/usr/bin/env python3
"""Validate the traces of one case of test/c/test_shared_init.c or
test/py/test_shared_init.py: every event the libraries record while one of
them holds DFTracer is in the trace.

A, B, C, P, R and T write one trace; the newest one that matches the glob is checked.
Z traces no region: its finalize before any init stops DFTracer for good, so
its trace, if any, holds only dftracer's own start and end.
F (C fork) and S (Python spawn) write a parent and a child trace, and M
(Python and C) writes one trace for the two; the traces of one run are
paired by the run id (the parent's pid) in the app object of their end
records, and the newest run is checked.

usage: check_shared_init_trace.py "<trace glob>" A|B|C|F|M|P|R|S|T|Z
"""
import collections
import glob
import gzip
import json
import os
import sys

WANT = {
    "A": {"lib2": 5, "after": 5},
    "B": {"lib1": 5, "after": 5, "left_open": 1},
    "C": {"after": 5},
    "P": {"app": 5, "after": 5},
    "R": {"app": 5, "after": 5},
    "T": {"thread": 160, "after": 5},
}
# Per run: the parent's trace, then the child's.
RUN = [
    {"parent_before": 5, "parent_after": 5},
    {"child": 5, "child_after": 5},
]
WANT_RUN = {"F": RUN, "S": RUN,
            "M": [{"py": 5, "c": 5, "py_after": 5, "c_after": 5}]}
CATEGORIES = ("R", "PY_APP", "C_APP")


def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def read(f):
    count, run = collections.Counter(), None
    for line in gzip.open(f, "rt"):
        line = line.strip().rstrip(",")
        if not line.startswith("{"):
            continue
        ev = json.loads(line)
        if ev.get("name") == "end" and ev.get("cat") == "dftracer":
            run = ev["args"].get("app", {}).get("run")
        elif ev.get("cat") in CATEGORIES and ev.get("ph") != 4:
            count[ev["name"]] += 1
    return run, dict(count)


def main():
    pattern, case = sys.argv[1], sys.argv[2]
    files = sorted(glob.glob(pattern), key=os.path.getmtime)
    if case == "Z":
        for f in files:
            if read(f)[1]:
                fail(f"{f}: expected no region, got {read(f)[1]}")
        print("OK: no region traced")
        return
    if not files:
        fail(f"no trace files match {pattern}")
    if case in WANT:
        got = read(files[-1])[1]
        if got != WANT[case]:
            fail(f"{files[-1]}: {got}, expected {WANT[case]}")
        print(f"OK: {files[-1]} has {got}")
        return
    traces = {}
    for f in files:
        try:
            traces[f] = read(f)
        except Exception:
            if f == files[-1]:
                raise
    newest = traces[files[-1]][0]
    if newest is None:
        fail(f"{files[-1]}: no run id in the end record")
    # Every run of M sets its id in its one trace: a trace with none is a
    # second trace that C or Python wrote on its own.
    no_id = [f for f, (run, _) in traces.items() if run is None]
    if case == "M" and no_id:
        fail(f"{no_id}: no run id in the end record")
    def order(counts):
        return sorted(counts.items())

    got = sorted((c for run, c in traces.values() if run == newest), key=order)
    want = sorted(WANT_RUN[case], key=order)
    if got != want:
        fail(f"run {newest}: {got}, expected {want}")
    print(f"OK: run {newest} has {got}")


if __name__ == "__main__":
    main()
