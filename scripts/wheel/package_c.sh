#!/usr/bin/env bash
#
# Build the C/C++ release package: the public headers and a Release
# libdftracer_core.so with the dependency libraries it loads, each library with
# RUNPATH $ORIGIN so the folder works after a move. Runs inside a manylinux
# container, with the dependencies the wheels use (build_deps.sh).
#
#   package_c.sh <output tarball>
#
# Layout of the tarball:
#   include/dftracer/...   dftracer.h and the headers it includes
#   lib/libdftracer_core.so -> libdftracer_core.so.<VERSION>, and the
#                          dependency libraries under their sonames
#   share/doc/dftracer/    LICENSE, NOTICE, VERSION (the package version)
#   share/licenses/<dep>/  the license and source (repository and tag) of each
#                          dependency built into or shipped with the library
#
# Environment:
#   DFTRACER_PACKAGE_VERSION  version written to share/doc/dftracer/VERSION
#   DFTRACER_DEPS_PREFIX      dependency prefix (default /opt/dftracer-deps)
#   JOBS                      parallel build jobs (default nproc)

set -euo pipefail

out_arg="${1:?usage: package_c.sh <output tarball>}"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
mkdir -p "$(dirname "$out_arg")"
out="$(cd "$(dirname "$out_arg")" && pwd)/$(basename "$out_arg")"
deps="${DFTRACER_DEPS_PREFIX:-/opt/dftracer-deps}"
jobs="${JOBS:-$(nproc)}"
build="$root/build/c-package"
stage="$build/stage"
pkg="$build/pkg"

log() { echo "[package] $*"; }

DFTRACER_PROJECT_DIR="$root" DFTRACER_DEPS_PREFIX="$deps" \
  "$root/scripts/wheel/build_deps.sh"
command -v cmake >/dev/null 2>&1 ||
  export PATH="/opt/python/cp311-cp311/bin:$PATH"

read -r -a dep_args <"$deps/cmake-args.txt"
launcher=()
if command -v ccache >/dev/null 2>&1; then
  launcher=(-DCMAKE_C_COMPILER_LAUNCHER=ccache
    -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
fi

rm -rf "$stage" "$pkg"
log "configuring"
cmake -S "$root" -B "$build" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$stage" \
  -DDFTRACER_BUILD_PYTHON_BINDINGS=OFF \
  -DDFTRACER_ENABLE_TESTS=OFF \
  "${dep_args[@]}" ${launcher[@]+"${launcher[@]}"}
log "building"
cmake --build "$build" --parallel "$jobs"
cmake --install "$build" >/dev/null

mkdir -p "$pkg/include" "$pkg/lib" "$pkg/share/doc/dftracer"
cp -a "$stage/include/dftracer" "$pkg/include/"

core="$(find "$stage" -name 'libdftracer_core.so.*' -type f | head -1)"
[ -n "$core" ] || {
  echo "[package] no libdftracer_core.so.* in $stage" >&2
  exit 1
}
cp "$core" "$pkg/lib/"
ln -s "$(basename "$core")" "$pkg/lib/libdftracer_core.so"

# The dependency libraries the core loads, found the way the loader finds them
# at build time. System libraries (glibc, libstdc++, libgcc_s) stay out, as in
# a manylinux wheel.
stage_lib="$(dirname "$core")"
LD_LIBRARY_PATH="$stage_lib:$deps/lib64:$deps/lib" ldd "$core" |
  awk '$2 == "=>" && $3 ~ /^\// {print $1, $3}' |
  while read -r soname path; do
    case "$path" in
    "$deps"/* | "$stage"/*)
      log "bundling $soname"
      cp -L "$path" "$pkg/lib/$soname"
      ;;
    esac
  done
if LD_LIBRARY_PATH="$stage_lib:$deps/lib64:$deps/lib" ldd "$core" | grep -q "not found"; then
  echo "[package] libdftracer_core has unresolved libraries" >&2
  exit 1
fi

for f in "$pkg"/lib/*; do
  [ -L "$f" ] && continue
  chmod u+w "$f"
  strip --strip-unneeded "$f"
  patchelf --set-rpath '$ORIGIN' "$f"
done

cp "$root/LICENSE" "$root/NOTICE" "$pkg/share/doc/dftracer/"
cp -r "$deps/share/licenses" "$pkg/share/"
# ISA-L is built by dftracer's own CMake and linked into the core.
isal_src="$(find "$build/_deps" -maxdepth 4 -type d -name dftracer_isal | head -1)"
[ -f "$isal_src/LICENSE" ] || {
  echo "[package] no ISA-L LICENSE under $build/_deps" >&2
  exit 1
}
mkdir -p "$pkg/share/licenses/isa-l"
cp "$isal_src/LICENSE" "$pkg/share/licenses/isa-l/"
isal_url="$(grep -A1 '^set(DFTRACER_ISAL_URL' "$root/cmake/modules/DFTracerIsal.cmake" |
  tail -1 | tr -d ' "')"
echo "isa-l $isal_url" >"$pkg/share/licenses/isa-l/SOURCE"
echo "${DFTRACER_PACKAGE_VERSION:-$(cat "$root/VERSION")}" \
  >"$pkg/share/doc/dftracer/VERSION"

tar -czf "$out" -C "$pkg" .
log "packed $out ($(du -h "$out" | cut -f1))"
