#!/usr/bin/env bash
# Collects the LSP modules of a WASI Release build, as built, and their notices.
#
#   tools/wasm-dist.sh [build-dir] [dist-dir]   # default: build-wasi dist
set -euo pipefail

build=${1:-build-wasi}
dist=${2:-dist}

mkdir -p "$dist"
# This build's modules only: one an earlier run left would ship beside them.
rm -f "$dist"/*_lsp.wasm
# Only a WASI build gathers this notice.
[ -f "$build/cursiv-licenses/wasi-libc.LICENSE" ] || {
  echo "$build is not an up-to-date WASI build: configure and build it again" >&2
  exit 1
}
cp "$build"/cursiv-licenses/*.LICENSE "$dist/"
found=0
for bin in "$build"/examples/*/src/*_lsp; do
  [ -f "$bin" ] || continue
  found=1
  name=$(basename "$bin").wasm
  cp "$bin" "$dist/$name"
  printf '%-24s %8d KiB\n' "$name" "$(($(stat -c%s "$dist/$name") / 1024))"
done
[ "$found" = 1 ] || { echo "no *_lsp modules under $build/examples" >&2; exit 1; }
