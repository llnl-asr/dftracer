#!/usr/bin/env python3
"""Check that a timing run of test_hip_counters joins with its counter run.

The timing run has DFTRACER_GPU_COUNTERS empty, so it writes KERNEL_DISPATCH
events. Checks that:

1. The timing run has a KERNEL_DISPATCH event of a fill kernel for each memset.
2. Each KERNEL_DISPATCH event has an integer dispatch id and positive integer
   grid and workgroup sizes.
3. The dispatch ids start at 1 and have no gap or duplicate.
4. At each dispatch id, the kernel name and the launch size are the same as
   in the GPU_COUNTER event of the counter run.

Usage: check_hip_dispatch_join.py <min-launches> <timing-trace-glob>
           <timing-status-file> <counter-trace-glob> <counter-status-file>

The status files are the ones the two runs of test_hip_counters write (see
check_hip_counters.py). The check skips when either run skipped.
"""

import glob
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from check_hip_counters import FILL_KERNEL, is_int, run_trace  # noqa: E402

SIZE_ARGS = (
    "grid_x",
    "grid_y",
    "grid_z",
    "workgroup_x",
    "workgroup_y",
    "workgroup_z",
)


def launches(events, category):
    """Map dispatch id to (name, sizes) for the events of one category."""
    by_id = {}
    for event in events:
        if event.get("cat") != category:
            continue
        args = event.get("args", {})
        did = args.get("dispatch_id")
        if not is_int(did):
            raise ValueError(f"{category} event without an integer dispatch_id: {event}")
        for key in SIZE_ARGS:
            if not is_int(args.get(key)) or args[key] <= 0:
                raise ValueError(f"{category} event without a positive {key}: {event}")
        if did in by_id:
            raise ValueError(f"{category} dispatch id {did} appears twice")
        by_id[did] = (event.get("name"), tuple(args[key] for key in SIZE_ARGS))
    return by_id


def main():
    if len(sys.argv) != 6:
        print(__doc__, file=sys.stderr)
        return 2
    min_launches = int(sys.argv[1])
    runs = []
    for paths, status in ((sys.argv[2], sys.argv[3]), (sys.argv[4], sys.argv[5])):
        code, path, events = run_trace(status, glob.glob(paths))
        if code is not None:
            return code
        runs.append((path, events))
    try:
        timing = launches(runs[0][1], "KERNEL_DISPATCH")
        counted = launches(runs[1][1], "GPU_COUNTER")
    except ValueError as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1
    print(f"  {runs[0][0]}: {len(timing)} KERNEL_DISPATCH events")
    print(f"  {runs[1][0]}: {len(counted)} GPU_COUNTER events")

    fills = sum(1 for name, _ in timing.values() if FILL_KERNEL in str(name))
    if fills < min_launches:
        print(
            f"ERROR: {fills} KERNEL_DISPATCH events of a {FILL_KERNEL} kernel, "
            f"expected at least {min_launches}",
            file=sys.stderr,
        )
        return 1
    if min(timing) != 1 or max(timing) != len(timing):
        print(
            f"ERROR: dispatch ids {min(timing)}..{max(timing)} for "
            f"{len(timing)} KERNEL_DISPATCH events",
            file=sys.stderr,
        )
        return 1
    if set(timing) != set(counted):
        print(
            f"ERROR: {len(set(timing) ^ set(counted))} dispatch ids are in one "
            "run only",
            file=sys.stderr,
        )
        return 1
    for did in sorted(timing):
        if timing[did] != counted[did]:
            print(
                f"ERROR: dispatch id {did}: timing run {timing[did]}, "
                f"counter run {counted[did]}",
                file=sys.stderr,
            )
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
