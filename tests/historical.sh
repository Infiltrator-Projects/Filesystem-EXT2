#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Boot the Debian Squeeze kernel and its ext2.ko in a disposable TCG guest.
# Only guest files enter the initramfs. No host devices or network are passed.
set -euo pipefail
export LC_ALL=C
build=$(realpath "${1:?CMake build directory required}")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
mkdir -p ram/{proc,sys,dev,mnt,tmp,mods}
base=https://archive.debian.org/debian
curl -fsSL --retry 3 "$base/dists/squeeze/main/binary-amd64/Packages.gz" -o index.gz
gzip -dc index.gz > Packages
for name in linux-image-2.6.32-5-amd64 busybox-static module-init-tools e2fsprogs e2fslibs libc6 libcomerr2 libblkid1 libuuid1 libss2; do
    entry=$(awk -v name="$name" 'BEGIN{RS=""; FS="\n"} $1=="Package: "name {print;exit}' Packages)
    file=$(awk '/^Filename:/{print $2}' <<<"$entry")
    digest=$(awk '/^SHA256:/{print $2}' <<<"$entry")
    [[ "$file" == pool/* && "$digest" =~ ^[a-f0-9]{64}$ ]] || { echo "Missing $name"; exit 1; }
    echo "$name $file $digest"
    curl -fsSL --retry 3 "$base/$file" -o pkg.deb
    echo "$digest  pkg.deb" | sha256sum -c -
    dpkg-deb -x pkg.deb guest
done
cp guest/bin/busybox ram/
cp -a guest/lib ram/
if [[ -d guest/lib64 ]]; then cp -a guest/lib64 ram/; fi
mkdir -p ram/sbin
cp -L guest/sbin/{mke2fs,e2fsck,insmod} ram/sbin/
for name in virtio virtio_ring virtio_pci virtio_blk mbcache ext2; do
    module=$(find guest/lib/modules -name "$name.ko" -print -quit)
    if [[ -n $module ]]; then cp "$module" ram/mods; fi
done
rm -r ram/lib/modules
cat > ram/init <<'GUEST'
#!/busybox sh
set -ex
b=/busybox
$b mount -t proc proc /proc
$b mount -t sysfs sysfs /sys
$b uname -a
for mod in virtio virtio_ring virtio_pci virtio_blk mbcache ext2; do
    if [ -f /mods/$mod.ko ]; then /sbin/insmod /mods/$mod.ko; fi
done
$b sleep 1
for disk in vda vdb; do
    id=$($b cat /sys/block/$disk/dev)
    $b mknod /dev/$disk b ${id%:*} ${id#*:}
done
if $b grep -q ext2return /proc/cmdline; then
    for disk in vda vdb; do
        /sbin/e2fsck -fn /dev/$disk
        $b mount -t ext2 /dev/$disk /mnt
        test "$($b cat /mnt/soft)" = CXX20-2.6.32
        test "$($b cat /mnt/guest/alias)" = CXX20-2.6.32
        test "$($b cat /mnt/shortcut)" = branch
        echo verified > /mnt/confirmation
        $b sync
        $b umount /mnt
        /sbin/e2fsck -fn /dev/$disk
    done
    echo HISTORICAL_RETURN_PASS
    echo b > /proc/sysrq-trigger
    exit
fi
/sbin/mke2fs -F -t ext2 -r 0 -O none -I 128 -b 1024 /dev/vdb
for disk in vda vdb; do
    $b mount -t ext2 /dev/$disk /mnt
    if [ "$disk" = vda ]; then
        # v2 format starts empty. This e2fsck expects a recovery directory.
        $b mkdir -p /mnt/lost+found
        test "$($b wc -c < /mnt/A.BIN)" -eq 4259840
        test "$($b head -c 3 /mnt/A.BIN)" = 555
    fi
    echo linux-2.6.32 > /mnt/original
    $b ln /mnt/original /mnt/alias
    $b ln -s original /mnt/soft
    $b mkdir /mnt/guest
    $b mv /mnt/alias /mnt/guest/alias
    $b sync
    $b umount /mnt
    /sbin/e2fsck -fn /dev/$disk
    $b mount -t ext2 /dev/$disk /mnt
    test "$($b cat /mnt/soft)" = linux-2.6.32
    test "$($b cat /mnt/guest/alias)" = linux-2.6.32
    $b umount /mnt
done
echo HISTORICAL_EXT2_PASS
echo b > /proc/sysrq-trigger
GUEST
chmod +x ram/init
(cd ram && find . -print0 | cpio --null --quiet -o -H newc --owner=0:0 | gzip -1) > initrd
"$build/ext2-native-format-test" provider.img 64 512
truncate -s 32M native.img
boot_guest() {
timeout 120 qemu-system-x86_64 -M pc,accel=tcg -m 384 -cpu qemu64 -display none \
    -nodefaults -nic none -no-reboot -serial "file:guest.log" -monitor none \
    -kernel guest/boot/vmlinuz-* -initrd initrd -append "console=ttyS0 rdinit=/init panic=1 $1" \
    -drive file=provider.img,format=raw,if=virtio -drive file=native.img,format=raw,if=virtio || { tail -100 guest.log; exit 1; }
tail -80 guest.log
}
boot_guest first
grep -q '^HISTORICAL_EXT2_PASS' guest.log
for image in provider.img native.img; do
    e2fsck -fn "$image"
    test "$(debugfs -R 'cat /guest/alias' "$image" 2>/dev/null)" = linux-2.6.32
done
for image in provider.img native.img; do
    "$build/ext2-variants" guest "$image"
    e2fsck -fn "$image"
done
boot_guest ext2return
grep -q '^HISTORICAL_RETURN_PASS' guest.log
for image in provider.img native.img; do
    e2fsck -fn "$image"
    test "$(debugfs -R 'cat /confirmation' "$image" 2>/dev/null)" = verified
done
