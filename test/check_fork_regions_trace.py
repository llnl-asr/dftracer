#!/usr/bin/env python3
"""Validate the traces of test/c/test_fork_regions.c: the regions the parent
had open at fork are written once, by the parent, and the child's trace has
only the child's own events. The build folder keeps the traces of earlier
runs, so the traces are paired by the run id (the parent's pid) in the app
object of their end records, and the newest run is checked.

usage: check_fork_regions_trace.py "<trace glob>"
"""
import collections
import glob
import gzip
import json
import os
import sys

def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def read(f):
    count, run = collections.Counter(), None
    for line in gzip.open(f, "rt"):
        line = line.strip().rstrip(",")
        if line.startswith("{"):
            ev = json.loads(line)
            if ev.get("name") == "end" and ev.get("cat") == "dftracer":
                run = ev["args"].get("app", {}).get("run")
            elif ev.get("ph") == 1 and ev.get("cat") == "R":
                count[ev["name"]] += 1
    return run, count


def main():
    files = sorted(glob.glob(sys.argv[1]), key=os.path.getmtime)
    if not files:
        fail(f"no trace files match {sys.argv[1]}")
    traces = {files[-1]: read(files[-1])}
    for f in files[:-1]:
        try:
            traces[f] = read(f)
        except Exception:
            pass  # a trace of an earlier, broken run
    newest = traces[files[-1]][0]
    if newest is None:
        fail(f"{files[-1]}: no run id in the end record")
    traces = {f: c for f, (run, c) in traces.items() if run == newest}
    parent = [f for f, c in traces.items() if c["child"] == 0]
    child = [f for f, c in traces.items() if c["child"] > 0]
    if len(parent) != 1 or len(child) != 1:
        fail(f"run {newest}: want one parent and one child trace, "
             f"got {traces}")
    p, c = traces[parent[0]], traces[child[0]]
    want = {"open_in_parent": 1, "closed_in_child": 1, "parent_before": 5}
    if dict(p) != want:
        fail(f"{parent[0]}: {dict(p)}, expected {want}")
    if dict(c) != {"child": 5}:
        fail(f"{child[0]}: {dict(c)}, expected only 5 child events")
    print(f"OK: {child[0]} has no event of the parent's regions")


if __name__ == "__main__":
    main()
