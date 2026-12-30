#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The consumer owns its own loaders and native Linux smoke tests.
set -euo pipefail
export LC_ALL=C
root=$PWD
module=$(realpath "$1")
out=$(mktemp -d)
finish(){ if ! mountpoint -q "$out/media/mnt"; then rm -rf -- "$out"; fi; }
trap finish EXIT
mkdir "$out/ext2"
cp "$module" "$out/ext2/EXT2.so"
headers="$root/include"
if [[ -d .exchange-common/include ]]; then headers="$root/.exchange-common/include"; fi
(
    cd .boot
    cc -std=c11 -O2 -I"$headers" tests/released_media.c -ldl -o "$out/create"
    cc -std=c11 -O2 -fno-tree-loop-distribute-patterns -I"$headers" \
        tests/common_v2_media_test.c src/core/common_v2_{elf,module,memory}.c -o "$out/check"
)
if [[ ${2:-native} == efi ]]; then
    cd "$out"
    fetch(){
        curl --retry 4 -fsSL "$1" -o "$3.deb"
        echo "$2  $3.deb" | sha256sum -c -
        dpkg-deb -x "$3.deb" "$3"
    }
    fetch https://github.com/Infiltrator-Projects/Boot/releases/download/v0.1.729/infiltrator-boot_0.1.729_amd64.deb \
        f198f2624aba270dc3450c468e88ec648be3940757a152a65447ddb17deba522 boot
    fetch https://deb.debian.org/debian/pool/main/e/edk2/ovmf_2025.02-8+deb13u1_all.deb \
        78e0d54df11fc77406cb7a0bc9a39e5bca6d1cbe06556b91d9a73491c52decdf firmware
    cp "$(find boot -type f -name boot_x64.efi -print -quit)" "$root/.boot/src/core/"
    export BOOT_V2_OVMF_DIR="$out/firmware/usr/share/OVMF"
    version=$(apt-cache depends linux-image-generic | awk '/Depends: linux-image-[0-9].*-generic$/{print $2}')
    apt-get download "linux-image-unsigned-${version#linux-image-}"
    dpkg-deb -x linux-image-unsigned-*.deb os
    export BOOT_V2_TEST_KERNEL=$(realpath os/boot/vmlinuz-*)
    cd "$root/.boot"
    for n in 512 4096; do BOOT_V2_SECTOR=$n bash tests/released-handoff.sh "$out" ext2; done
    exit 0
fi
bash .boot/tests/native/prepare.sh "$out" ext2
for source in native provider; do
    bash .boot/tests/native/linux.sh "$out" ext2 "$source"
    rmdir "$out/media/mnt"
done
cd "$out/media"
# Check groups where a mistaken backup write would overwrite the bitmaps.
for ratio in 16384 32768; do
    truncate -s 512M input
    mke2fs -q -F -t ext2 -b 4096 -I 256 -i "$ratio" -O sparse_super,resize_inode,dir_index input
    debugfs -w -R 'write replacement.bin /PROOF.BIN' input
    debugfs -w -R 'write keep.bin /KEEP.BIN' input
    dd if=/dev/urandom of=content bs=4096 count=21 status=none
    transfer(){ "$out/create" --exchange input "$module" ext2 512 "$1" /PROOF.BIN driver.bin /NEW.BIN content; }
    transfer changed
    e2fsck -fn changed
    for size in 512 4096; do
        "$out/check" "$module" ext2 changed content /NEW.BIN "$size"
        "$out/check" "$module" ext2 changed keep.bin /KEEP.BIN "$size"
    done
    for g in 1 2 3; do
        pos=$((g*128*1024*1024))
        cmp -n 8192 input changed "$pos" "$pos"
    done
    first=$(od -An -j4096 -N4 -tu4 input)
    offset=$((first*4096))
    value=$(od -An -j"$offset" -N1 -tu1 input)
    test "$((value&1))" = 1
    printf '%b' "\\$(printf '%03o' "$((value-1))")" | dd of=input bs=1 seek="$offset" conv=notrunc status=none
    if transfer rejected; then exit 1; fi
    cmp input rejected
    rm input rejected changed
done
