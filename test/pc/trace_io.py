"""Read the JSON lines of dftracer traces, gzip or plain."""
import glob
import gzip
import json
import os


def newest(pattern):
    """The newest file that matches pattern, or None. Earlier runs in a build
    folder leave their own traces."""
    files = glob.glob(pattern)
    return max(files, key=os.path.getmtime) if files else None


def iter_lines(paths, objects_only=True):
    for path in paths:
        opener = gzip.open if path.endswith(".gz") else open
        with opener(path, "rt") as f:
            for line in f:
                line = line.strip().rstrip(",")
                if line.startswith("{") or (
                    not objects_only and line and line not in ("[", "]")
                ):
                    yield line


def iter_events(paths):
    for line in iter_lines(paths):
        yield json.loads(line)
