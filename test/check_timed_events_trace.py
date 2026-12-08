#!/usr/bin/env python3
"""Validate the trace of test/c/test_timed_events.c: regions given explicit
start and end times keep those times, also when opened and closed out of time
order, carry the R layer (15) and its category, and the end event lists R as
used, with the doubles set by set_app_metadata_double in its app object.

With --aggregated, the run had aggregation on: the R type is not
aggregatable, so its events keep their times, and the C_APP region may be
folded into a row.

usage: check_timed_events_trace.py "<trace glob>" [--aggregated]
"""
import glob
import gzip
import json
import os
import sys

R_LAYER = 15
C_APP_LAYER = 2


def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def check_file(f, aggregated):
    events, end = {}, None
    for line in gzip.open(f, "rt"):
        line = line.strip().rstrip(",")
        if not line.startswith("{"):
            continue
        ev = json.loads(line)
        if ev.get("name") == "end" and ev.get("cat") == "dftracer":
            end = ev
        elif ev.get("ph") == 1:
            events[ev.get("name")] = ev
    names = ["probe", "outer", "inner", "backwards"]
    if not aggregated:
        names.append("untyped")
    for name in names:
        if name not in events:
            fail(f"{f}: no {name} event")
    for name in ("probe", "outer", "inner", "backwards"):
        ev = events[name]
        if ev.get("type") != R_LAYER or ev.get("cat") != "R":
            fail(f"{f}: {name} not on the R layer: {ev}")
    if not aggregated and events["untyped"].get("type") != C_APP_LAYER:
        fail(f"{f}: untyped not on C_APP: {events['untyped']}")

    args = events["outer"]["args"]
    t0, before, after = args["t0"], args["before"], args["after"]
    probe_ts = events["probe"]["ts"]
    if not before <= probe_ts <= after:
        fail(f"{f}: probe ts {probe_ts} not in "
             f"dftracer_get_time range [{before}, {after}]")
    want = {
        "outer": (t0, 100),
        "inner": (t0 + 10, 40),
        "backwards": (t0 + 30, 0),
    }
    if not aggregated:
        want["untyped"] = (t0 + 5, 2)
    for name, (ts, dur) in want.items():
        ev = events[name]
        if (ev["ts"], ev["dur"]) != (ts, dur):
            fail(f"{f}: {name} ts {ev['ts']} dur {ev['dur']}, "
                 f"expected ts {ts} dur {dur}")
    if args.get("stack") != ["main"]:
        fail(f"{f}: outer stack {args.get('stack')}")
    if events["inner"]["args"].get("fn") != "f":
        fail(f"{f}: inner args {events['inner']['args']}")
    if end is None or end["args"].get("used", {}).get("R") != 1:
        fail(f"{f}: end event does not list R as used: {end}")
    if "early_layer" in end["args"].get("used", {}):
        fail(f"{f}: mark_used before init reached the trace: {end}")
    app = end["args"].get("app")
    want_app = {"rate": 0.1, "neg": -2.5, "not_a_number": None, "inf": None,
                "scale": 1e-300, "big": 1234567.890625}
    if app != want_app:
        fail(f"{f}: end app {app}, expected {want_app}")
    print(f"OK: {f}: timed regions keep their times")


def main():
    # The build folder keeps the traces of earlier runs: check the newest.
    files = sorted(glob.glob(sys.argv[1]), key=os.path.getmtime)
    if not files:
        fail(f"no trace files match {sys.argv[1]}")
    check_file(files[-1], "--aggregated" in sys.argv[2:])


if __name__ == "__main__":
    main()
