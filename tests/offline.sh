#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# No Git metadata, SDK, build cache, sibling repository or host headers.
set -euo pipefail
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work"/{standalone,tests}
cut -c67- docs/PROVIDER.sha256 | while read -r f; do
    install -Dm0644 "$f" "$work/$f"
done
cp standalone/build.sh "$work/standalone/"
cp tests/{check-single-driver,check_v2_exports}.sh "$work/tests/"
cp Makefile CMakeLists.txt "$work/"
cd "$work"
make
bash standalone/build.sh --profile aggressive --output build/native.so
for driver in build/{EXT2,native}.so; do
    test -z "$(nm -Du "$driver")"
    test "$(nm -D --defined-only "$driver" | awk '{print $NF}')" = infiltrator_filesystem_api_v2
    sha256sum "$driver"
done
echo OFFLINE_DRIVER_PASS
