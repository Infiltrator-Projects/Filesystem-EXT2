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
cp "$boot" "$root/.boot/src/core/boot_x64.efi"
curl -fsSL --retry 3 https://deb.debian.org/debian/pool/main/e/edk2/ovmf_2025.02-8+deb13u1_all.deb -o ovmf.deb
echo '78e0d54df11fc77406cb7a0bc9a39e5bca6d1cbe06556b91d9a73491c52decdf  ovmf.deb' | sha256sum -c -
dpkg-deb -x ovmf.deb firmware
export BOOT_V2_OVMF_DIR="$job/firmware/usr/share/OVMF"
apt-cache depends linux-image-generic > packages
image=$(awk '/Depends: linux-image-[0-9].*-generic$/ {print $2; exit}' packages)
test -n "$image" || { cat packages; exit 1; }
apt-get download "linux-image-unsigned-${image#linux-image-}"
dpkg-deb -x linux-image-unsigned-*.deb kernel
linux=$(find "$job/kernel/boot" -name 'vmlinuz-*' -type f -print -quit)
test -s "$linux"
echo "BOOT v0.1.729 and $image"
mkdir -p "$job/drivers/ext2"
cp "$module" "$job/drivers/ext2/EXT2.so"
cd "$root/.boot"
cc -std=c11 -O2 -Wall -Wextra -Werror -I"$root/include" tests/released_media.c -ldl -o "$job/drivers/create"
cc -std=c11 -O2 -Wall -Wextra -Werror -fno-tree-loop-distribute-patterns -I"$root/include" \
   tests/common_v2_media_test.c src/core/common_v2_{elf,module,memory}.c -o "$job/drivers/check"
# Use the consumer's stock disposable key enrolment, module checks, signed
# kernel handoff and full before/after comparison of the test partition.
for sector in 512 4096; do
    BOOT_V2_SECTOR="$sector" BOOT_V2_TEST_KERNEL="$linux" \
        bash tests/released-handoff.sh "$job/drivers" ext2
done
