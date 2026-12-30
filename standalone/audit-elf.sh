#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Release invariant. The normal build runs this without a test installation.
set -eu -o pipefail
export LC_ALL=C
so=${1:?missing shared object}
readelf -Wh "$so" | awk '/Class:/{c=$2=="ELF64"} /Type:/{d=$2=="DYN"}
 /Machine:/{m=/X86-64/} END{exit !(c&&d&&m)}'
test -z "$(nm --undefined-only --dynamic "$so")"
test "$(nm -D --defined-only --format=posix "$so" | cut -d' ' -f1)" = infiltrator_filesystem_api_v2
readelf -Wd "$so" | awk '/\((NEEDED|SONAME|TEXTREL)\)/{bad=1} END{exit bad}'
readelf -WS "$so" | awk '/\.infiltrator_boot/{bad=1} END{exit bad}'
readelf -Wr "$so" | awk '/R_X86_64_/ && $3!="R_X86_64_RELATIVE"{print; bad=1} END{exit bad}'
readelf -p .ifsmeta "$so" | grep -E ' IFS-MODULE:ext2:common2$' >/dev/null
