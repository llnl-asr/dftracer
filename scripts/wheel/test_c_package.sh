#!/usr/bin/env bash
#
# Check a C/C++ package from package_c.sh the way a consumer uses it: unpack it
# into a new folder, build a C and a C++ program against it with only an rpath
# to its lib folder, and run the C program to write a trace with explicit-time
# regions on the R layer.
#
#   test_c_package.sh <tarball>

set -euo pipefail

tarball="$(cd "$(dirname "${1:?usage: test_c_package.sh <tarball>}")" && pwd)/$(basename "$1")"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
fail() {
  echo "[test] FAIL: $*" >&2
  exit 1
}

mkdir -p "$work/dftracer"
tar -xzf "$tarball" -C "$work/dftracer"
pkg="$work/dftracer"

for f in "$pkg"/lib/*.so*; do
  [ -L "$f" ] && continue
  rpath="$(readelf -d "$f" | sed -n 's/.*(RUNPATH).*\[\(.*\)\]/\1/p')"
  [ "$rpath" = '$ORIGIN' ] || fail "$(basename "$f") has RUNPATH '$rpath'"
done
# The symbol versions auditwheel's manylinux_2_28 policy allows.
newest() { objdump -T "$1" | { grep -o "$2[0-9.]*" || true; } | sort -uV | tail -1; }
for f in "$pkg"/lib/*.so*; do
  [ -L "$f" ] && continue
  for limit in GLIBC_2.28 GLIBCXX_3.4.24 CXXABI_1.3.11 GCC_7.0.0; do
    need="$(newest "$f" "${limit%%_*}_")"
    [ -z "$need" ] && continue
    [ "$(printf '%s\n%s\n' "$need" "$limit" | sort -V | tail -1)" = "$limit" ] ||
      fail "$(basename "$f") needs $need"
  done
done
for dep in gotcha yaml-cpp libuv brahma isa-l; do
  [ -s "$pkg/share/licenses/$dep/SOURCE" ] || fail "no license folder for $dep"
  ls "$pkg/share/licenses/$dep" | grep -qv '^SOURCE$' || fail "no license file for $dep"
done
env -u LD_LIBRARY_PATH ldd "$pkg/lib/libdftracer_core.so" | grep -q "not found" &&
  fail "libdftracer_core.so has unresolved libraries"

cat >"$work/app.c" <<'EOF'
#include <dftracer/dftracer.h>
#include <stdio.h>

static const struct DFTracerEventType R_CALL = {"R", 15, DF_DATA_EVENT, 0};

int main(void) {
  int i;
  TimeResolution t0;
  initialize_no_bind(NULL, NULL, NULL);
  t0 = dftracer_get_time();
  if (t0 == 0) return 2;
  for (i = 0; i < 6; ++i) {
    struct DFTracerData* d =
        initialize_typed_region_at("sample", &R_CALL, t0 - 100 + i * 10);
    update_metadata_append_string(d, "stack", NULL, "main");
    finalize_region_at(d, t0 - 95 + i * 10);
  }
  finalize();
  return 0;
}
EOF
cat >"$work/app.cpp" <<'EOF'
#include <dftracer/dftracer.h>
int main() {
  DFTracer region("cpp", CPP_LOG_CATEGORY);
  region.update("n", 1);
  return 0;
}
EOF

cc=${CC:-cc}
cxx=${CXX:-c++}
"$cc" -o "$work/app" "$work/app.c" -I"$pkg/include" -L"$pkg/lib" \
  -ldftracer_core -Wl,-rpath,"$pkg/lib" || fail "C build"
"$cxx" -std=c++17 -o "$work/app_cpp" "$work/app.cpp" -I"$pkg/include" \
  -L"$pkg/lib" -ldftracer_core -Wl,-rpath,"$pkg/lib" || fail "C++ build"

mkdir "$work/trace"
(cd / && env -u LD_LIBRARY_PATH -u LD_PRELOAD DFTRACER_ENABLE=1 \
  DFTRACER_ENABLE_AGGREGATION=0 DFTRACER_LOG_FILE="$work/trace/app" \
  "$work/app") || fail "the C program exited with $?"
(cd / && env -u LD_LIBRARY_PATH -u LD_PRELOAD DFTRACER_ENABLE=0 \
  "$work/app_cpp") || fail "the C++ program exited with $?"
trace="$(find "$work/trace" -name 'app*.pfw*' | head -1)"
[ -n "$trace" ] || fail "no trace written"
events="$(gzip -dc "$trace" | grep -c '"name":"sample","cat":"R","type":15' || true)"
[ "$events" = 6 ] || fail "$events sample events in $trace, expected 6"
echo "[test] PASS: $(basename "$tarball"), $events R events in $(basename "$trace")"
