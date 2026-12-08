#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
if [ "$#" -gt 0 ] && { [ "$1" = '--help' ] || [ "$1" = '-h' ]; }; then
  echo 'EXT2 native source installer [--profile aggressive|portable] [--build-only --output DIRECTORY] [--system-package-mode]'
  exit 0
fi
command -v git >/dev/null 2>&1 || { echo 'git is required to fetch the pinned source' >&2; exit 1; }
if [ ! -d /Temporary ]; then
  if [ "$(id -u)" -eq 0 ]; then install -d -m 1777 /Temporary; else sudo install -d -m 1777 /Temporary; fi
fi
[ -d /Temporary ] && [ ! -L /Temporary ] && [ -w /Temporary ] || { echo "Invalid /Temporary workspace" >&2; exit 1; }
work=$(mktemp -d /Temporary/ext2.XXXXXXXX)
export TMPDIR="$work" TMP="$work" TEMP="$work"
trap 'rm -rf -- "$work"' EXIT HUP INT TERM
git init -q "$work/source"
git -C "$work/source" fetch --quiet --depth=1 https://github.com/Infiltrator-Projects/Filesystem-EXT2.git @SOURCE_REVISION@
git -C "$work/source" checkout --quiet --detach FETCH_HEAD
test "$(git -C "$work/source" rev-parse HEAD)" = '@SOURCE_REVISION@'
bash "$work/source/standalone/release.sh" install "$@"
