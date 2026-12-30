#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The DEBs are data here. Never configure a bootloader on the build machine.
set -euo pipefail
export LC_ALL=C
root=$PWD
module=$(realpath "$1")
job=$(mktemp -d)
trap 'rm -rf -- "$job"' EXIT
cd "$job"
curl -fsSL --retry 3 'https://github.com/Infiltrator-Projects/Boot/releases/download/v0.1.729/infiltrator-boot_0.1.729_amd64.deb' -o boot.deb
echo 'f198f2624aba270dc3450c468e88ec648be3940757a152a65447ddb17deba522  boot.deb' | sha256sum -c -
dpkg-deb -x boot.deb boot
boot=$(find "$job/boot" -name boot_x64.efi -type f -print -quit)
test -s "$boot"
apt-cache depends linux-image-virtual > packages
image=$(awk '/Depends: linux-image-[0-9].*-generic$/ {print $2; exit}' packages)
test -n "$image" || { cat packages; exit 1; }
apt-get download "$image"
dpkg-deb -x linux-image-*.deb kernel
linux=$(find "$job/kernel/boot" -name 'vmlinuz-*' -type f -print -quit)
test -s "$linux"
echo "BOOT v0.1.729 and $image"
for mode in clean bad-superblock; do
    bash "$root/tests/firmware-ext2.sh" "$boot" "$module" "$linux" "$job/$mode" "$mode" || {
        if test -f "$job/$mode/serial.log"; then tail -80 "$job/$mode/serial.log"; fi
        exit 1
    }
done
