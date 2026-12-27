#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
export LC_ALL=C
module=$1
readelf -hW "$module" | grep -F "DYN (Shared object file)" >/dev/null
imports=$(nm -Du "$module")
dynamic=$(readelf -dW "$module")
sections=$(readelf -SW "$module")
relocations=$(readelf -rW "$module")
if [[ -n $imports || $dynamic == *'(NEEDED)'* || $dynamic == *"(SONAME)"* || $sections == *'.infiltrator_boot'* ]]; then
    echo "The filesystem must be one standalone ELF: $module" >&2
    exit 1
fi
if grep 'R_X86_64_' <<<"$relocations" | grep -v 'R_X86_64_RELATIVE'; then exit 1; fi
test "$(nm -D --defined-only "$module" | awk '{print $NF}')" = infiltrator_filesystem_api_v2
