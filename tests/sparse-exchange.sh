#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The BOOT checks mount only regular files created by this hosted job.
set -euo pipefail
export LC_ALL=C
out=$(mktemp -d)
cleanup() {
    if ! mountpoint -q "$out/media/mnt"; then rm -rf "$out"; fi
}
trap cleanup EXIT
mkdir "$out/ext2"
cp "$1" "$out/ext2/EXT2.so"
common=$PWD/.exchange-common/include
(
    cd .boot
    cc -std=c11 -O2 -Wall -Wextra -Werror -I"$common" tests/released_media.c -ldl -o "$out/create"
    cc -std=c11 -O2 -Wall -Wextra -Werror -fno-tree-loop-distribute-patterns -I"$common" \
        tests/common_v2_media_test.c src/core/common_v2_{elf,module,memory}.c -o "$out/check"
)
bash .boot/tests/native/prepare.sh "$out" ext2
for origin in provider native; do
    bash .boot/tests/native/linux.sh "$out" ext2 "$origin"
    rmdir "$out/media/mnt"
done
cd "$out/media"
# Use fresh mke2fs metadata at two different inode densities. A file
# exceeding 12 blocks exercises an indirect block on allocation.
dd if=/dev/urandom of=long.bin bs=4096 count=19 status=none
for density in 16384 32768; do
    truncate -s 512M seed.img
    mkfs.ext2 -q -F -b 4096 -I 256 -i "$density" -O sparse_super,resize_inode,dir_index seed.img
    debugfs -w -R 'write replacement.bin /PROOF.BIN' seed.img
    debugfs -w -R 'write keep.bin /KEEP.BIN' seed.img
    e2fsck -fn seed.img
    "$out/create" --exchange seed.img "$out/ext2/EXT2.so" ext2 512 back.img \
        /PROOF.BIN driver.bin /NEW.BIN long.bin
    for sector in 512 4096; do
        "$out/check" "$out/ext2/EXT2.so" ext2 back.img long.bin /NEW.BIN "$sector"
        "$out/check" "$out/ext2/EXT2.so" ext2 back.img keep.bin /KEEP.BIN "$sector"
    done
    e2fsck -fn back.img
    # Group 2 does not have a superblock. Its first two blocks are
    # allocation maps. Updating a fictitious backup would corrupt them.
    for group in 1 2 3; do
        at=$((group*32768*4096))
        cmp -n 8192 seed.img back.img "$at" "$at"
    done
    rm back.img
    python3 - <<'PY'
from pathlib import Path
from struct import unpack
with Path("seed.img").open("r+b") as f:
    f.seek(4096)
    bitmap, = unpack("<I", f.read(4))
    assert bitmap > 2
    f.seek(bitmap * 4096)
    old = f.read(1)[0]
    assert old & 1
    f.seek(-1, 1)
    f.write(bytes([old & ~1]))
PY
    if "$out/create" --exchange seed.img "$out/ext2/EXT2.so" ext2 512 refused.img \
        /PROOF.BIN driver.bin /NEW.BIN long.bin; then
        echo "Damaged reserved bit accepted" >&2
        exit 1
    fi
    cmp seed.img refused.img
    rm seed.img refused.img
    echo "SPARSE_GROUP_PASS density=$density"
done
