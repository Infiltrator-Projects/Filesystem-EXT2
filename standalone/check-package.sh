#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Qualify the installed EXT2 SO and PDF without Python.
set -euo pipefail
usage() { echo 'usage: check-package.sh PACKAGE --profile portable|aggressive' >&2; exit 2; }
(($# >= 3)) || usage
package=$(realpath -- "$1"); shift
profile=
while (($#)); do
  case "$1" in
    --profile) (($# >= 2)) || usage; profile=$2; shift 2 ;;
    *) usage ;;
  esac
done
[[ "$profile" == portable || "$profile" == aggressive ]] || usage
root=$(CDPATH='' cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
# Resolve the checkout root explicitly if the CI runner executes via a wrapper.
if [[ ! -f "$root/standalone/config.json" ]]; then
  checkout=$(git rev-parse --show-toplevel 2>/dev/null || :)
  if [[ -f "$checkout/standalone/config.json" ]]; then root=$checkout; fi
fi
[[ -f "$root/standalone/config.json" ]] || {
  echo "Filesystem source configuration missing: script=${BASH_SOURCE[0]} root=$root cwd=$PWD" >&2
  exit 1
}
for cmd in cmp dpkg-deb readelf nm sha256sum; do
  command -v "$cmd" >/dev/null || { echo "Missing build prerequisite: $cmd" >&2; exit 1; }
done
. "$root/standalone/identity.sh"
repo=$repository
# Independent metadata must still agree with the packaged identity.
cmp -s "$root/standalone/config.json" - <<EOF || { echo 'Filesystem metadata mismatch' >&2; exit 1; }
{
  "repository": "$repository",
  "module": "$module",
  "pdf": "$pdf",
  "abi": "$abi",
  "build_system": "cmake",
  "required_abis": []
}
EOF
[[ "$repo" =~ ^Filesystem-[A-Za-z0-9]+$ && "$module" =~ ^[A-Z0-9]+\.so$ &&
   "$abi" =~ ^infiltrator_filesystem_[a-z0-9_]+$ ]] || {
  echo 'Invalid filesystem identity' >&2; exit 1;
}
if [[ -f "$root/SOURCE-REVISION" ]]; then
  revision=$(tr -d '\r\n' < "$root/SOURCE-REVISION")
else
  revision=$(git -C "$root" rev-parse HEAD)
fi
[[ "$revision" =~ ^[0-9a-f]{40}$ ]] || { echo 'Invalid source revision' >&2; exit 1; }
[[ "$(dpkg-deb -f "$package" Package)" == "${repo,,}" &&
   "$(dpkg-deb -f "$package" Architecture)" == amd64 &&
   "$(dpkg-deb -f "$package" X-Infiltrator-PGO)" == disabled &&
   "$(dpkg-deb -f "$package" X-Infiltrator-Native-Profile)" == "$profile" &&
   "$(dpkg-deb -f "$package" X-Infiltrator-Source-Revision)" == "$revision" ]] || {
  echo 'Debian package identity, profile or source revision mismatch' >&2; exit 1;
}
# The publishing runner owns its own isolated scratch directory.
scratch=${TMPDIR:-/tmp}
if [[ -d /Temporary && ! -L /Temporary && -w /Temporary ]]; then scratch=/Temporary; fi
[[ $scratch == /* && -d $scratch && ! -L $scratch && -w $scratch ]] || { echo "Invalid package workspace" >&2; exit 1; }
work=$(mktemp -d "$scratch/ext2.XXXXXXXX")
export TMPDIR="$work" TMP="$work" TEMP="$work"
trap 'rm -rf -- "$work"' EXIT
dpkg-deb -x "$package" "$work"
so="$work/System/Libraries/Filesystems/ext2.so"
pdf="$work/System/Resources/Manuals/Filesystems/ext2.pdf"
[[ -f "$so" && ! -L "$so" && -f "$pdf" && ! -L "$pdf" &&
   "$(head -c 5 "$pdf")" == '%PDF-' ]] || {
  echo 'Missing valid regular filesystem SO or PDF' >&2; exit 1;
}
readelf -h "$so" | grep -Fq 'DYN (Shared object file)' || {
  echo 'Filesystem SO must be ELF DYN' >&2; exit 1;
}
readelf -h "$so" | grep -Fq 'Advanced Micro Devices X86-64' || {
  echo 'Filesystem SO must be ELF x86-64' >&2; exit 1;
}
nm -D --defined-only "$so" | awk -v symbol="$abi" '$NF == symbol { found=1 } END { exit !found }' || {
  echo "Required native Common ABI missing: $abi" >&2; exit 1;
}
bash "$root/standalone/audit-elf.sh" "$so"
[[ -z "$(dpkg-deb -f "$package" Depends Pre-Depends)" ]] || {
  echo "Unexpected Debian runtime dependency" >&2; exit 1;
}
[[ "$(dpkg-deb -f "$package" X-Infiltrator-Resource-SHA256)" == "$(sha256sum "$so" | cut -d' ' -f1)" &&
   "$(dpkg-deb -f "$package" X-Infiltrator-PDF-SHA256)" == "$(sha256sum "$pdf" | cut -d' ' -f1)" ]] || {
  echo 'Package SO or manual checksum mismatch' >&2; exit 1;
}
expected=("System/Libraries/Filesystems/ext2.so" "System/Resources/Manuals/Filesystems/ext2.pdf")
mapfile -t actual < <(find "$work" \( -type f -o -type l \) -printf '%P\n' | LC_ALL=C sort)
mapfile -t known < <(printf '%s\n' "${expected[@]}" | LC_ALL=C sort)
[[ "${actual[*]}" == "${known[*]}" ]] || {
  echo 'Unexpected or missing filesystem package payload' >&2; exit 1;
}
echo "FILESYSTEM-PACKAGE-CONTENTS-PASS $repo $profile"
