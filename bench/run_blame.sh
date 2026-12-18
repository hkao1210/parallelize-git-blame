#!/bin/sh
# Compare stock and patched porcelain output on one tracked file at HEAD.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-"$root/.bench-workloads/build"}
repo=${2:-"$root"}
file=${3:-README.md}
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
tmp=$(mktemp -d)
trap 'rm -f "$tmp/stock" "$tmp/patched"; rmdir "$tmp"' EXIT
"$out/git-src/git" -C "$repo" blame --porcelain HEAD -- "$file" > "$tmp/stock"
"$out/git-par/git" -C "$repo" blame --threads=4 --porcelain HEAD -- "$file" > "$tmp/patched"
cmp "$tmp/stock" "$tmp/patched"
echo "Stock and four-worker output match for $file."
