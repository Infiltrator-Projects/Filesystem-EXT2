#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
export LC_ALL=C
testbin=$(realpath "$1")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
"$testbin" groups multigroup.img
e2fsck -fn multigroup.img
rm multigroup.img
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
        if [[ $inode == 256 ]]; then
            debugfs -w -R 'ea_set /seed user.inline before' native.img
            "$testbin" inline native.img
            debugfs -R 'ea_get /seed user.second' native.img 2>/dev/null | grep -q after
            debugfs -R 'ea_get /seed user.inline' native.img 2>/dev/null | grep -q before
        else
            "$testbin" native native.img
        fi
        e2fsck -fn native.img
        test "$(debugfs -R 'cat /seed' native.img 2>/dev/null)" = driver
        test "$(debugfs -R 'cat /second' native.img 2>/dev/null)" = branch
        rm native.img
    done
done
# Inode 1 owns all of these blocks, plus the single- and double-indirect
# pages used to name them. e2fsprogs excludes the index pages from i_blocks.
seq 4096 4380 > defects
truncate -s 36M bad.img
mke2fs -q -F -t ext2 -b 1024 -I 128 -l defects bad.img
debugfs -w -R 'write payload /seed' bad.img
"$testbin" native bad.img
e2fsck -fn bad.img
dumpe2fs -b bad.img > recorded
cmp defects recorded
test "$(debugfs -R 'cat /seed' bad.img 2>/dev/null)" = driver
echo BAD_BLOCKS_INDIRECT_PASS
rm bad.img
# A reserved boot inode has no directory name. Its data belongs to the
# loader and must survive an unrelated provider write and a complete scrub.
truncate -s 36M boot.img
mke2fs -q -F -t ext2 -b 1024 -I 128 boot.img
debugfs -w -R 'write payload /seed' boot.img
debugfs -w -R 'set_inode_field <5> mode 0100600' boot.img
debugfs -w -R 'set_inode_field <5> links_count 1' boot.img
debugfs -w -R 'set_inode_field <5> size 1024' boot.img
debugfs -w -R 'fallocate <5> 0 0' boot.img
location=$(debugfs -R 'blocks <5>' boot.img 2>/dev/null | awk 'NF==1 {print $1}')
test "$location" -gt 0
printf 'loader-test' | dd of=boot.img bs=1024 seek="$location" conv=notrunc status=none
e2fsck -fn boot.img
"$testbin" native boot.img
e2fsck -fn boot.img
debugfs -R 'dump <5> loader.data' boot.img
test "$(head -c11 loader.data)" = loader-test
echo BOOT_LOADER_INODE_PASS
rm boot.img
for block in 8192 16384 32768 65536; do
    "$testbin" wide wide.img "$block"
    e2fsck -fn wide.img
    debugfs -R 'dump /large payload.wide' wide.img
    test "$(stat -c%s payload.wide)" -eq "$((12*block+2))"
    test "$(tail -c5 payload.wide)" = split
    rm wide.img payload.wide
done
# Cross the 32-group descriptor boundary in both directions. Check the
# resulting media before returning it to the provider for another resize.
for layout in classic reserve meta; do
    case "$layout" in
        classic) features=sparse_super,^resize_inode ;;
        reserve) features=sparse_super,resize_inode ;;
        meta) features=sparse_super,^resize_inode,meta_bg ;;
    esac
    for origin in create linux; do
        op=$origin
        if [[ $origin == linux ]]; then
            truncate -s 24M shape.img
            mke2fs -q -F -t ext2 -b 1024 -I 128 -g 1024 -N 3072 -O "$features" shape.img
            debugfs -w -R 'write payload /seed' shape.img
            truncate -s 36M shape.img
            op=grow
        fi
        for step in "$op" shrink grow; do
            "$testbin" reshape shape.img "$layout" "$step"
            e2fsck -fn shape.img
            test "$(debugfs -R 'cat /seed' shape.img 2>/dev/null)" = native
        done
        rm shape.img
    done
done
# Rebuild a native directory index with each legacy hash. At 1 KiB,
# long names force an interior node once enough leaves have been created.
mkdir tree
printf native > tree/seed
python3 - <<'INDEX'
from pathlib import Path
for i in range(1300):
    Path("tree", f"{i:04}"+"a"*119).touch()
INDEX
version=0
for algo in legacy half_md4 tea; do
    truncate -s 36M indexed.img
    mke2fs -q -F -t ext2 -b 1024 -I 128 -O dir_index -d tree indexed.img
    debugfs -w -R "set_super_value def_hash_version $algo" indexed.img
    e2fsck -fyD indexed.img || test "$?" = 1
    debugfs -R 'htree_dump /' indexed.img > index
    grep -E 'Hash Version|Indirect levels' index | head -2
    grep -q 'Indirect levels: 1' index
    grep -q "Hash Version: $version" index
    version=$((version+1))
    "$testbin" native indexed.img
    e2fsck -fn indexed.img
    test "$(debugfs -R 'cat /seed' indexed.img 2>/dev/null)" = driver
    rm indexed.img
done
echo VARIANTS_AND_NATIVE_EXCHANGE_PASS

