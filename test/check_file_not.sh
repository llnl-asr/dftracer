#!/bin/bash
# Usage: check_file_not.sh <trace-glob>
# Fails when a file matches. The folder part of the glob may hold spaces; only
# the file name is a pattern.
shopt -s nullglob
pattern=$(basename -- "$1")
IFS=  # glob the pattern, but split it at no space
files=("$(dirname -- "$1")"/$pattern)
unset IFS
if [[ ${#files[@]} -gt 0 ]]; then
    ls -- "${files[@]}"
    rm -r -- "${files[@]}" 2> /dev/null
    exit 1
fi
