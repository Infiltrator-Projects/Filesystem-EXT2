#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
export LC_ALL=C
testbin=$(realpath "$1")
module=$(realpath "$2")
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$work"
image(){ "$testbin" "$module" image "$@"; }
verify(){ e2fsck -fn "$1" > check.log 2>&1 || { cat check.log; exit 1; }; }
inspect(){ debugfs -R "$2" "$1" 2>/dev/null; }
change(){ debugfs -w -R "$1" foreign >/dev/null; }
blank(){
    rm -f foreign returned
    truncate -s 36M foreign
    mke2fs -q -F -t ext2 "$@" foreign
}
exchange(){
    verify foreign
    image update foreign returned "$1"
    verify returned
    test "$(inspect returned 'cat /seed')" = driver
    test "$(inspect returned 'cat /receipt')" = return
}
if [[ ${3:-} == wide-defaults ]]; then
    failures=0
    for b in 8192 16384 32768 65536; do
        for spec in '0 128 0' '1 128 0' '1 256 1'; do
            read -r rev size sparse <<< "$spec"
            image create fresh "$rev" "$b" "$size" "$sparse"
            echo "DEFAULT $b $spec blocks/group=$(od -An -tu4 -j1056 -N4 fresh)"
            if ! e2fsck -fn fresh > check.log 2>&1; then
                head -3 check.log
                failures=$((failures+1))
            fi
            rm fresh
        done
    done
    echo "FAILURES $failures / 12"
    test "$failures" = 0
    exit 0
fi
# No type filter. A forced ext2 probe masks a stale FAT32 boot record.
for sector in 512 4096; do
    image reformat previous fresh "$sector"
    test "$(blkid -p -s TYPE -o value previous)" = vfat
    blkid -p -o export fresh > identified
    grep -qx 'TYPE=ext2' identified
    grep -qx 'LABEL=TEST_EXT2' identified
    if grep -q '^PTTYPE=' identified; then cat identified; exit 1; fi
    verify fresh
    echo "PASS FAT32 to EXT2, automatic detection, label and e2fsck, sector $sector"
    rm previous fresh
done
printf native > input
# Recent mke2fs uses -E revision=0 and rejects even -O none with it.
# The older interface requires -r. Verify the actual revision on every image.
truncate -s 36M revision-probe
rev0=(-r 0 -O none)
if mke2fs -n -q -F -t ext2 -I 128 -E revision=0 revision-probe >/dev/null 2>&1; then
    rev0=(-E revision=0)
fi
rm revision-probe
for log in 0 1 2; do
    b=$((1024<<log))
    for rev in 0 1; do
        image hand handmade "$rev" "$log"
        verify handmade
        test "$(inspect handmade 'cat /hello')" = 'ext2!'
        rm handmade
    done
    for spec in '0 128 none' '1 128 sparse_super,filetype,^resize_inode' \
                '1 256 sparse_super,resize_inode,dir_index' '1 256 meta_bg,^resize_inode'; do
        read -r rev size options <<< "$spec"
        echo "READ $b $spec"
        if [[ $rev == 0 ]]; then
            blank -b "$b" -I "$size" "${rev0[@]}"
        else
            blank -b "$b" -I "$size" -O "$options"
        fi
        test "$(od -An -tu4 -j1100 -N4 foreign | tr -d ' ')" = "$rev"
        change 'write input /seed'
        if [[ $size = 256 ]]; then
            change 'ea_set /seed user.inline before'
            exchange inline
            inspect returned 'ea_get /seed user.inline' | grep before
            inspect returned 'ea_get /seed user.second' | grep after
        else
            exchange plain
        fi
    done
done
for b in 1024 2048 4096 8192 16384 32768 65536; do
    for spec in '0 128 0' '1 128 0' '1 256 1'; do
        read -r rev size sparse <<< "$spec"
        echo "WRITE $b $spec"
        extra=()
        if [[ $b -gt 4096 ]]; then extra=(bounded); fi
        image create fresh "$rev" "$b" "$size" "$sparse" "${extra[@]}"
        verify fresh
        test "$(inspect fresh 'cat /alias')" = native
        inspect fresh 'dump /gap copy'
        test "$(stat -c %s copy)" = "$((12*b+23))"
        test "$(tail -c 6 copy)" = beyond
        rm copy fresh
    done
done
seq 4096 4380 > defects
blank -b 1024 -I 128 -l defects
change 'write input /seed'
exchange plain
dumpe2fs -b returned > occupied
cmp defects occupied
blank -b 1024 -I 128
for cmd in 'write input /seed' 'set_inode_field <5> mode 0100600' \
    'set_inode_field <5> links_count 1' 'set_inode_field <5> size 1024' 'fallocate <5> 0 0'; do
    change "$cmd"
done
block=$(inspect foreign 'blocks <5>' | awk 'NF==1 {print $1}')
test "$block" -gt 0
printf startup | dd of=foreign bs=1024 seek="$block" conv=notrunc status=none
exchange plain
inspect returned 'dump <5> boot-area'
test "$(head -c7 boot-area)" = startup
mkdir catalogue
cp input catalogue/seed
awk 'BEGIN{for(i=0;i<1300;i++)printf "catalogue/%04d%119s\n",i," "}' | tr ' ' a | xargs touch
version=0
for hash in legacy half_md4 tea; do
    blank -b 1024 -I 128 -O dir_index -d catalogue
    change "set_super_value def_hash_version $hash"
    rc=0
    e2fsck -fyD foreign || rc=$?
    test "$rc" -le 1
    inspect foreign 'htree_dump /' > tree
    grep -m1 'Indirect levels: 1' tree
    grep -m1 "Hash Version: $version" tree
    exchange index
    version=$((version+1))
done
echo EXCHANGE_OK
