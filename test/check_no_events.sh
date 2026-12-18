#!/bin/bash
# Usage: [DFTRACER_PYTHON_EXE=<python>] check_no_events.sh <trace-glob>
# Fails unless the newest trace reads whole and holds at least one record, all
# of type 1 (dftracer's metadata and its start and end lines), so no traced
# event.
source "$(dirname -- "${BASH_SOURCE[0]}")/newest_trace.sh"
newest_trace "$1"
if [[ -z "$newest" ]]; then
  echo "no trace matches $1"
  exit 1
fi

exec "${DFTRACER_PYTHON_EXE:-python3}" - "$newest" << 'EOF'
import gzip, json, sys

path = sys.argv[1]
opener = gzip.open if path.endswith(".gz") else open
records = 0
with opener(path, "rt") as trace:  # a damaged gzip member raises here
    for number, line in enumerate(trace, 1):
        line = line.strip().rstrip(",")
        if line in ("", "[", "]"):
            continue
        record = json.loads(line)
        records += 1
        kind = record.get("type")
        if type(kind) is not int or kind != 1:  # True == 1 in Python
            sys.exit(f"{path}:{number} holds a traced event: {line[:200]}")
if records == 0:
    sys.exit(f"{path} holds no record")
EOF
