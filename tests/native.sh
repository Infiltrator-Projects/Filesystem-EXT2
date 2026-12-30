#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
export LC_ALL=C
bin=$(realpath "$1")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
"$bin" time.img repair.img backup.img
if command -v e2fsck >/dev/null; then
    e2fsck -fn time.img
    e2fsck -fn repair.img
    e2fsck -fn backup.img
    test "$(debugfs -R 'cat /saved' backup.img 2>/dev/null)" = survivor
    test "$(debugfs -R 'cat /lost+found/#13/nested/file' repair.img 2>/dev/null)" = intact
    test "$(debugfs -R 'cat /lost+found/#11' repair.img 2>/dev/null)" = one
    test "$(debugfs -R 'cat /beta' repair.img 2>/dev/null)" = two
fi
