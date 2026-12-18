#!/bin/sh
# Build the paper's two binaries in a new directory.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-"$root/.bench-workloads/build"}
mkdir -p "$out"
cd "$out"
if [ -e git-src ] || [ -e git-par ]; then
    echo "Please choose a fresh output directory with no git-src or git-par." >&2
    exit 1
fi
git clone --quiet --depth 1 --branch v2.54.0 https://github.com/git/git.git git-src
cp -R git-src git-par
patch -d git-par -p1 < "$root/results/git-threads/git-blame-threads.patch"
for tree in git-src git-par; do
    make -C "$tree" -j"${JOBS:-4}" NO_GETTEXT=1 NO_OPENSSL=1 NO_CURL=1 \
        NO_EXPAT=1 NO_TCLTK=1 NO_PERL=1 NO_PYTHON=1 CFLAGS="-O2 -g" git
done
