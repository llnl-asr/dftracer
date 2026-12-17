#!/usr/bin/env python3
"""Verify a trace from test_hip_counters (HIP counter mode).

Checks that:

1. There is a GPU_COUNTER event of a fill kernel for each memset of the test.
2. Each GPU_COUNTER event has type 4 (HIP), its dispatch id, positive grid and
   workgroup sizes and a positive value for every counter on the command line.
   It is on the launching thread (see --no-tids below).
3. The dispatch ids start at 1 and have no gap: every launch got its record.
4. Counter mode traced no other HIP event.

Only the newest trace that matches the glob is read, so a trace of an older
run cannot pass the check. A line that is not JSON fails the check.

Usage: check_hip_counters.py <min-launches> <counter>[,<counter>...] <trace-glob>
                             [<status-file>] [--no-tids]

With --no-tids (a run with DFTRACER_DISABLE_TIDS=1), each event must have
"tid" 0 and "args.tid" equal to its pid. Without it, "tid" must equal the pid
and args must have no "tid".

The workload writes "ran <pid>" or "skipped" to <status-file> before it
starts. With it, the check skips when the workload skipped and reads only the
trace of that pid, so a trace of an older run cannot pass. A missing status
file fails the check. Without the argument, the check skips when no trace
exists and the node has no AMD GPU driver it can use (/dev/kfd).
"""

import glob
import gzip
import json
import math
import os
import sys
import zlib

SKIP_EXIT_CODE = 77
CATEGORY = "GPU_COUNTER"
HIP_TYPE = 4
FILL_KERNEL = "fillBuffer"
REQUIRED_ARGS = ("dispatch_id", "kernel_id", "node_id", "grid_x", "workgroup_x")
POSITIVE_ARGS = ("grid_x", "workgroup_x")
INTEGER_ARGS = ("dispatch_id", "kernel_id", "node_id", "grid_x", "workgroup_x")
# The AMD GPU driver device: with it, a missing trace is a failure, not a skip.
KFD_DEVICE = "/dev/kfd"


def gpu_usable():
    # The same test as the workload's skip: the driver is open to this user
    # and ROCR_VISIBLE_DEVICES does not hide every GPU.
    if os.environ.get("ROCR_VISIBLE_DEVICES") == "":
        return False
    return os.access(KFD_DEVICE, os.R_OK | os.W_OK)


class BadTrace(Exception):
    pass


def is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def is_positive_number(value):
    return (
        isinstance(value, (int, float))
        and not isinstance(value, bool)
        and math.isfinite(value)
        and value > 0
    )


def read_events(path):
    events = []
    opener = gzip.open if path.endswith(".gz") else open
    with opener(path, "rt", errors="replace") as handle:
        for line in handle:
            line = line.strip()
            if not line or line in ("[", "]"):
                continue
            if line.endswith(","):
                line = line[:-1]
            try:
                event = json.loads(line)
            except json.JSONDecodeError as error:
                raise BadTrace(f"line that is not JSON: {line[:200]}") from error
            if not isinstance(event, dict):
                raise BadTrace(f"line that is not an event: {line[:200]}")
            events.append(event)
    return events


def load_events(path):
    # A cut-off or broken gzip file is a bad trace, not a crash of the check.
    try:
        return read_events(path)
    except (OSError, EOFError, zlib.error) as error:
        raise BadTrace(f"cannot read the file: {error}") from error


def check_trace(path, min_launches, counters, events=None, no_tids=False):
    if events is None:
        try:
            events = load_events(path)
        except BadTrace as error:
            print(f"ERROR: {path}: {error}", file=sys.stderr)
            return False
    counted = [e for e in events if e.get("cat") == CATEGORY]
    print(f"  {path}: {len(events)} events, {len(counted)} {CATEGORY} events")

    stray = [
        e for e in events if e.get("cat") != CATEGORY and e.get("type") == HIP_TYPE
    ]
    if stray:
        print(f"ERROR: counter mode traced {stray[0]}", file=sys.stderr)
        return False
    fills = [e for e in counted if FILL_KERNEL in str(e.get("name", ""))]
    if len(fills) < min_launches:
        print(
            f"ERROR: {len(fills)} {CATEGORY} events of a {FILL_KERNEL} kernel, "
            f"expected at least {min_launches}",
            file=sys.stderr,
        )
        return False

    ids = []
    for event in counted:
        if event.get("type") != HIP_TYPE:
            print(
                f"ERROR: {CATEGORY} event of type {event.get('type')}", file=sys.stderr
            )
            return False
        args = event.get("args", {})
        for key in REQUIRED_ARGS + tuple(counters):
            if key not in args:
                print(
                    f"ERROR: {CATEGORY} event without {key}: {event}", file=sys.stderr
                )
                return False
        for key in INTEGER_ARGS:
            if not is_int(args[key]):
                print(f"ERROR: {key} is not an integer: {event}", file=sys.stderr)
                return False
        for key in POSITIVE_ARGS:
            if args[key] <= 0:
                print(f"ERROR: {key} is not positive: {event}", file=sys.stderr)
                return False
        # The workload launches from its main thread, whose tid is the pid.
        # With thread ids off the event tid is 0 and args.tid holds it.
        pid = event.get("pid")
        if no_tids:
            on_launcher = event.get("tid") == 0 and args.get("tid") == pid
        else:
            on_launcher = event.get("tid") == pid and "tid" not in args
        if pid is None or not on_launcher:
            print(
                f"ERROR: {CATEGORY} event not on the launching thread: {event}",
                file=sys.stderr,
            )
            return False
        for counter in counters:
            if not is_positive_number(args[counter]):
                print(
                    f"ERROR: {counter} is not a positive number: {event}",
                    file=sys.stderr,
                )
                return False
        ids.append(args["dispatch_id"])

    if len(set(ids)) != len(ids):
        print("ERROR: a dispatch id appears twice", file=sys.stderr)
        return False
    if min(ids) != 1:
        print(f"ERROR: the first dispatch id is {min(ids)}, not 1", file=sys.stderr)
        return False
    missing = max(ids) - len(ids)
    if missing:
        print(
            f"ERROR: {missing} dispatch ids have no {CATEGORY} event", file=sys.stderr
        )
        return False
    return True


def run_trace(status_path, paths):
    """Return (exit code, path, events) of the run that wrote status_path.

    The exit code is None when the run's trace was found.
    """
    if not os.path.exists(status_path):
        print(f"ERROR: no status file {status_path}", file=sys.stderr)
        return 1, None, None
    with open(status_path) as handle:
        status = handle.read().split()
    if status == ["skipped"]:
        print("The HIP workload found no usable GPU and was skipped.")
        return SKIP_EXIT_CODE, None, None
    if len(status) != 2 or status[0] != "ran" or not status[1].isdigit():
        print(f"ERROR: bad status file: {status}", file=sys.stderr)
        return 1, None, None
    pid = int(status[1])
    for path in paths:
        try:
            events = load_events(path)
        except BadTrace as error:
            print(f"ERROR: {path}: {error}", file=sys.stderr)
            return 1, None, None
        if any(e.get("pid") == pid for e in events):
            if any(e.get("pid") not in (pid, None) for e in events):
                print(f"ERROR: {path} mixes pids", file=sys.stderr)
                return 1, None, None
            return None, path, events
    print(f"ERROR: the workload ran as pid {pid} but wrote no trace", file=sys.stderr)
    return 1, None, None


def check_run(status_path, paths, min_launches, counters, no_tids=False):
    code, path, events = run_trace(status_path, paths)
    if code is not None:
        return code
    return 0 if check_trace(path, min_launches, counters, events, no_tids) else 1


def main():
    argv = [a for a in sys.argv if a != "--no-tids"]
    no_tids = len(argv) != len(sys.argv)
    if len(argv) not in (4, 5):
        print(__doc__, file=sys.stderr)
        return 2
    min_launches = int(argv[1])
    counters = [c for c in argv[2].split(",") if c]
    paths = glob.glob(argv[3])
    if len(argv) == 5:
        return check_run(argv[4], paths, min_launches, counters, no_tids)
    if not paths:
        if gpu_usable():
            print(f"ERROR: no trace, but {KFD_DEVICE} is usable", file=sys.stderr)
            return 1
        print("No trace found; the HIP workload was skipped.")
        return SKIP_EXIT_CODE
    newest = max(paths, key=os.path.getmtime)
    return 0 if check_trace(newest, min_launches, counters, no_tids=no_tids) else 1


if __name__ == "__main__":
    sys.exit(main())
