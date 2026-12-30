#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Disposable disks only. No passthrough, guest networking or host mounts.
set -euo pipefail
export LC_ALL=C
src=$(realpath "$(dirname "$0")")
testbin=$(realpath "$1")
module=$(realpath "$2")
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
cd "$scratch"
mkdir -p initramfs/{sys,proc,dev,drivers,sbin,tmp,mnt}
while read -r name path sha; do
    if [[ -n ${SQUEEZE_CACHE:-} ]]; then
        cp "$SQUEEZE_CACHE/${path##*/}" "$name.deb"
    else
        curl --retry 4 -fsSL "https://archive.debian.org/debian/$path" -o "$name.deb"
    fi
    echo "$sha  $name.deb" | sha256sum -c -
    dpkg-deb -x "$name.deb" old
done < "$src/squeeze.lock"
cp -L old/bin/busybox initramfs/
cp -L old/sbin/{insmod,mke2fs,e2fsck} initramfs/sbin/
cp -a old/lib initramfs/
if [[ -d old/lib64 ]]; then cp -a old/lib64 initramfs/; fi
for name in virtio virtio_ring virtio_pci virtio_blk mbcache ext2; do
    find initramfs/lib/modules -name "$name.ko" -exec cp {} initramfs/drivers/ \;
done
test -s initramfs/drivers/ext2.ko
rm -rf initramfs/lib/modules
gcc -Os -Wall -Wextra -Werror -nostdlib -static -ffreestanding -fno-pie -no-pie \
    -fno-stack-protector "$src/observe.c" -o initramfs/observe
install -m 0755 "$src/init" initramfs/init
(cd initramfs && find . -print0 | cpio --quiet --null -H newc -o --owner=0:0 | gzip -1) > ram.gz
image(){ "$testbin" "$module" image "$@"; }
image create a 0 1024 128 0
image create c 1 2048 128 1
image create e 1 4096 256 1
image create g 1 1024 128 1 reserve
image create h 1 1024 128 1 meta
truncate -s 32M b d f
truncate -s 36M g h i j
drives=()
for x in {a..j}; do drives+=(-drive "file=$x,if=virtio,format=raw"); done
boot(){
    timeout 145 qemu-system-x86_64 -nodefaults -no-reboot -nic none -monitor none \
        -machine pc,accel=tcg -cpu qemu64 -m 384 -display none -serial "file:$1.log" \
        -kernel old/boot/vmlinuz-* -initrd ram.gz -append "console=ttyS0 rdinit=/init panic=1 $1" \
        "${drives[@]}" || { tail -90 "$1.log"; exit 1; }
    grep -q "^$2" "$1.log" || { tail -100 "$1.log"; exit 1; }
    grep -E '^(LINUX|ORIGIN|ACCEPT|CREATED|RETURNED|2[.]6)' "$1.log"
}
boot round1 CREATED
grep -q '^LINUX A02 oldalloc and S06 bsddf' round1.log
grep -q '^LINUX A02 Orlov and S06 minixdf' round1.log
for id in S01 S02 S03 S04 M03 M05; do grep -q "^LINUX $id" round1.log; done
for x in {a..j}; do
    task=guest
    if [[ $x == [ghij] ]]; then task=grow; fi
    e2fsck -fn "$x"
    image update "$x" "$x.back" "$task"
    e2fsck -fn "$x.back"
    mv "$x.back" "$x"
done
# A wrong global free-block total is repairable without choosing an owner.
printf '\0\0\0\0' | dd of=e bs=1 seek=1036 conv=notrunc status=none
boot round2 RETURNED
grep -q '^LINUX M03 returned NODUMP and NOATIME' round2.log
grep -q '^LINUX S03 returned generation=0x2468ace0' round2.log
grep -q '^LINUX S02 listed both xattrs' round2.log
grep -q '^LINUX counter repaired' round2.log
test "$(grep -c '^ACCEPT ' round2.log)" = 10
for x in {a..j}; do e2fsck -fn "$x"; done
