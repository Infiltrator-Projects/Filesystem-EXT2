#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
export LC_ALL=C
testbin=$(realpath "$1")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
for block in 1024 2048 4096; do
    for opts in "0 128 0" "1 128 0" "1 256 1"; do
        read -r revision inode sparse <<< "$opts"
        "$testbin" branch.img "$revision" "$block" "$inode" "$sparse"
        e2fsck -fn branch.img
        test "$(debugfs -R 'cat /target' branch.img 2>/dev/null)" = data
        rm branch.img
    done
    for opts in "0 128 none" "1 128 sparse_super,filetype,^resize_inode" \
                "1 256 sparse_super,resize_inode,dir_index" "1 256 meta_bg,^resize_inode"; do
        read -r revision inode features <<< "$opts"
        echo "Native revision=$revision block=$block inode=$inode features=$features"
        truncate -s 36M native.img
        mke2fs -q -F -t ext2 -b "$block" -r "$revision" -I "$inode" -O "$features" native.img
        printf native > payload
        debugfs -w -R 'write payload /seed' native.img
        e2fsck -fn native.img
        "$testbin" native native.img
        e2fsck -fn native.img
        test "$(debugfs -R 'cat /seed' native.img 2>/dev/null)" = driver
        test "$(debugfs -R 'cat /second' native.img 2>/dev/null)" = branch
        rm native.img
    done
done
echo VARIANTS_AND_NATIVE_EXCHANGE_PASS

