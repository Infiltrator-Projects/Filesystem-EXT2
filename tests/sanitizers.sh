#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Instrument the replacement with the hosted C runtime. Production builds
# use standalone.c and are checked for external imports separately.
set -euo pipefail
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1:abort_on_error=1}
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
flags=(-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined
       -fno-sanitize-recover=all -I"${1:?Common include directory}" -Iinclude)
g++ "${flags[@]}" -std=c++20 -fno-exceptions -fno-rtti -fPIC -shared \
    -fvisibility=hidden cpp20/provider.cpp -o "$out/EXT2.so"
for name in compare variants faults native test_ext2_format; do
    gcc "${flags[@]}" -std=gnu11 -no-pie "tests/$name.c" -L"$out" \
        -l:EXT2.so -Wl,-rpath,"$out" -o "$out/$name"
done
"$out/test_ext2_format"
"$out/faults"
"$out/compare"
bash tests/native.sh "$out/native"
bash tests/variants.sh "$out/variants"
echo SANITIZERS_PASS

