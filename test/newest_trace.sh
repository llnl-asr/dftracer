# Sourced by the trace checks: newest_trace <trace-glob> sets newest to the
# newest file that matches, or to "" when none does. Earlier runs in the same
# build folder leave their own traces. The folder part of the glob may hold
# spaces; only the file name is a pattern.
newest_trace() {
  local pattern matches file restore i
  local IFS=  # glob the pattern, but split it at no space
  pattern=$(basename -- "$1")
  restore=$(shopt -p nullglob || true)  # exits 1 when nullglob is off
  shopt -s nullglob
  matches=("$(dirname -- "$1")"/$pattern)
  eval "$restore"
  newest=""
  # By index: bash 3.2 with set -u fails on "${matches[@]}" when empty.
  for ((i = 0; i < ${#matches[@]}; i++)); do
    file=${matches[i]}
    [[ -z "$newest" || "$file" -nt "$newest" ]] && newest=$file
  done
  return 0
}
