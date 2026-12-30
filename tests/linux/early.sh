#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
dir=$(mktemp -d)
trap 'rm -rf -- "$dir"' EXIT
gcc -m32 -ffreestanding -nostdinc -std=gnu11 -Wall -Wextra -Werror \
    -Ireference/linux-0.99.7/include -c tests/linux/early.c -o "$dir/records.o"
objcopy -O binary -j .media "$dir/records.o" "$dir/disk"
test "$(stat -c %s "$dir/disk")" = 23552
objcopy -O binary -j .header "$dir/records.o" "$dir/head"
test "$(stat -c %s "$dir/head")" = 1032
dd if="$dir/head" of="$dir/disk" bs=1024 seek=1 count=1 conv=notrunc status=none
truncate -s 8388608 "$dir/disk"
"$1" "$2" image early "$dir/disk" "$dir/revised"
cmp -n 1024 "$dir/disk" "$dir/revised"
if command -v e2fsck >/dev/null; then e2fsck -fn "$dir/revised"; fi
echo "PASS E01 Linux 0.99.7 structures, 0.2c image and pre-0.2b boundary"
