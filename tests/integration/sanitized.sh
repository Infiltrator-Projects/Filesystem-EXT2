#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
opts=(-std=c++20 -Iinclude -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all)
c++ "${opts[@]}" -fPIC -shared -fvisibility=hidden -fno-rtti -fno-exceptions cpp20/provider.cpp -o "$work/checked.so"
c++ "${opts[@]}" -no-pie tests/suite.cpp -ldl -o "$work/run"
export ASAN_OPTIONS=detect_leaks=1:quarantine_size_mb=64
for group in layout objects recovery integration lifecycle controls; do "$work/run" "$work/checked.so" "$group"; done
