#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
if [ "$#" -gt 0 ] && { [ "$1" = '--help' ] || [ "$1" = '-h' ]; }; then
  echo 'EXT2 [--source DIRECTORY] [--profile aggressive|portable] [--build-only --output DIRECTORY] [--system-package-mode]'
  exit 0
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/ext2.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT HUP INT TERM
source_dir=
if [ "${1:-}" = --source ]; then
  source_dir=${2:?Missing source directory}
  shift 2
elif [ -f docs/RELEASE.sha256 ] && [ -f standalone/run-header.sh ]; then
  source_dir=.
fi
if [ -n "$source_dir" ]; then
  # A checked-out or unpacked release can build without Git or network.
  # Copy only the signed-off inputs so unrelated local files cannot affect it.
  mkdir -p "$work/source/docs"
  cp "$source_dir/docs/RELEASE.sha256" "$work/source/docs/"
  echo '@RELEASE_HASH@  docs/RELEASE.sha256' | (cd "$work/source" && sha256sum -c -)
  cp "$source_dir/docs/PROVIDER.sha256" "$work/source/docs/"
  echo '@PROVIDER_HASH@  docs/PROVIDER.sha256' | (cd "$work/source" && sha256sum -c -)
  cut -c67- "$work"/source/docs/*.sha256 | while IFS= read -r file; do
    install -D -m 0644 "$source_dir/$file" "$work/source/$file"
  done
  printf '%s\n' '@SOURCE_REVISION@' > "$work/source/SOURCE-REVISION"
else
  git init -q "$work/source"
  git -C "$work/source" fetch --quiet --depth=1 https://github.com/Infiltrator-Projects/Filesystem-EXT2.git @SOURCE_REVISION@
  git -C "$work/source" checkout --quiet --detach FETCH_HEAD
  test "$(git -C "$work/source" rev-parse HEAD)" = '@SOURCE_REVISION@'
fi
(
  cd "$work/source"
  sha256sum --strict --quiet -c docs/RELEASE.sha256
  sha256sum --strict --quiet -c docs/PROVIDER.sha256
)
bash "$work/source/standalone/release.sh" install "$@"
