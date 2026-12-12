#!/bin/bash
# Usage: check_events_present.sh <trace-glob> <name-regex>[=<count>]...
# Each regex must match at least one event "name" in the newest trace, or
# exactly <count> events when =<count> is given. Earlier runs in the same build
# directory leave their own trace files, so only the newest one is read.
# The folder part of the glob may hold spaces; only the file name is a pattern.
shopt -s nullglob
pattern=$(basename -- "$1")
IFS=  # glob the pattern, but split it at no space
matches=("$(dirname -- "$1")"/$pattern)
unset IFS
shopt -u nullglob
files=()
if [[ ${#matches[@]} -gt 0 ]]; then
  newest=${matches[0]}
  for file in "${matches[@]}"; do
    [[ "$file" -nt "$newest" ]] && newest=$file
  done
  files=("$newest")
fi
shift

content=""
for file in "${files[@]}"; do
  if [[ "$file" == *.gz ]]; then
    content+=$(zgrep -h '"name"' "$file")$'\n'
  else
    content+=$(grep -h '"name"' "$file")$'\n'
  fi
done

missing=0
for spec in "$@"; do
  name=${spec%%=*}
  count=$(grep -Ec "\"name\":\"($name)\"" <<< "$content")
  if [[ "$spec" == *=* ]]; then
    if [[ "$count" -ne "${spec##*=}" ]]; then
      echo "event $name: found $count expected ${spec##*=}"
      missing=1
    fi
  elif [[ "$count" -eq 0 ]]; then
    echo "missing event: $name"
    missing=1
  fi
done
exit $missing
