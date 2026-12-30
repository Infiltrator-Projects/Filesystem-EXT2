#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Compile from this checkout alone, with compiler-provided freestanding headers.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
profile=portable
output="$root/build/EXT2.so"
while (($#)); do
    case "$1" in
        --profile) profile=${2:?}; shift 2 ;;
        --output) output=${2:?}; shift 2 ;;
        *) echo "Unknown EXT2 build option: $1" >&2; exit 2 ;;
    esac
done
case "$profile" in
    portable) opts=(-O2 -march=x86-64 -mtune=generic) ;;
    aggressive) opts=(-O3 -march=native -mtune=native -flto) ;;
    *) echo 'Invalid EXT2 profile' >&2; exit 2 ;;
esac

out=$(realpath -m "$output")
mkdir -p "$(dirname "$out")"
work=$(mktemp -d "$(dirname "$out")/.ext2.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
cd "$root"
cc=${CC:-cc}
cxx=${CXX:-c++}
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH
flags=(-DNDEBUG -Wall -Wextra -Wpedantic -Werror -Iinclude -nostdinc -ffreestanding
       -fPIC -ffunction-sections -fdata-sections -fvisibility=hidden -fno-builtin
       -fno-stack-protector -fno-tree-loop-distribute-patterns -mno-red-zone
       -mgeneral-regs-only -fcf-protection=none)
"$cc" "${flags[@]}" -isystem "$("$cc" -print-file-name=include)" -std=c11 \
    "${opts[@]}" -fno-lto -c module/standalone.c -o "$work/bytes.o"
"$cxx" "${flags[@]}" -isystem "$("$cxx" -print-file-name=include)" -std=c++20 \
    "${opts[@]}" -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit \
    -nostdlib -shared -Wl,--version-script=module/v2-only.map -Wl,--gc-sections \
    -Wl,-Bsymbolic,-z,defs,-z,noexecstack,-z,relro,-z,now,-z,nopack-relative-relocs,-z,max-page-size=4096 \
    cpp20/provider.cpp "$work/bytes.o" -o "$work/EXT2.so"
bash tests/check-single-driver.sh "$work/EXT2.so"
bash tests/check_v2_exports.sh "$work/EXT2.so"
chmod 0644 "$work/EXT2.so"
mv -f "$work/EXT2.so" "$out"
printf 'BUILT EXT2.so %s %s\n' "$profile" "${opts[*]}"
