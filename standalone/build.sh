#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Source-owned EXT2 native production build. No Python.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
profile=portable
output="$root/build/EXT2.so"
while (($#)); do
  case $1 in
    --profile) profile=$2; shift 2;;
    --output) output=$2; shift 2;;
    *) echo "Unknown EXT2 build argument: $1" >&2; exit 2;;
  esac
done
case "$profile" in portable|aggressive);;*) echo 'Unknown EXT2 profile' >&2; exit 2;; esac
for executable in cc c++ cmake make git readelf nm dpkg-deb sha256sum; do
  if ! command -v "$executable" >/dev/null 2>&1; then
    echo "Missing native build prerequisite: $executable" >&2
    exit 1
  fi
done
output=$(realpath -m "$output")
mkdir -p "$(dirname "$output")"
if [ ! -d /Temporary ]; then
  if [ "$(id -u)" -eq 0 ]; then install -d -m 1777 /Temporary; else sudo install -d -m 1777 /Temporary; fi
fi
[ -d /Temporary ] && [ ! -L /Temporary ] && [ -w /Temporary ] || { echo "Invalid /Temporary workspace" >&2; exit 1; }
work=$(mktemp -d /Temporary/ext2.XXXXXXXX)
export TMPDIR="$work" TMP="$work" TEMP="$work"
trap 'rm -rf -- "$work"' EXIT
dir="$work/build"
flags='-O2 -march=x86-64 -mtune=generic -DNDEBUG'
if [[ $profile == aggressive ]]; then
  flags='-O3 -march=native -mtune=native -flto -DNDEBUG'
fi
cmake -S "$root" -B "$dir" -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_C_FLAGS_RELEASE=$flags" "-DCMAKE_CXX_FLAGS_RELEASE=$flags"
cmake --build "$dir" --target ext-ext2-driver --parallel 2
module="$dir/EXT2.so"
test -s "$module" && test ! -L "$module"
readelf -h "$module" | grep -F 'DYN (Shared object file)' >/dev/null
readelf -h "$module" | grep -F 'Advanced Micro Devices X86-64' >/dev/null
nm -D --defined-only "$module" | awk '{print $NF}' | grep -Fx 'infiltrator_filesystem_api_v2' >/dev/null
install -m 0644 "$module" "$output"
test "$(sha256sum "$module" | cut -d' ' -f1)" = "$(sha256sum "$output" | cut -d' ' -f1)"
printf 'BUILT EXT2.so %s %s\n' "$profile" "$flags"
