#!/bin/zsh
# Byte-for-byte equivalence sweep: stock git blame vs. the --threads patch on
# a git.git clone, over many files and option sets (stdout and stderr).
#
#   bench/git_blame_equivalence.sh STOCK_GIT PATCHED_GIT GIT_GIT_CLONE [THREADS]
set -u
STOCK=$1 PATCHED=$2 R=$3 T=${4:-8}
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
files=(diff.c sequencer.c read-cache.c builtin/blame.c blame.c refs.c revision.c
       builtin/pack-objects.c commit.c config.c apply.c builtin/log.c wt-status.c
       fetch-pack.c http.c builtin/commit.c Makefile Documentation/git-blame.adoc
       t/test-lib.sh git-compat-util.h object-file.c builtin/am.c remote.c)
# Each set is "<options> <revision>"; a revision range replaces HEAD.
sets=("HEAD" "--line-porcelain HEAD" "-w HEAD" "--diff-algorithm=histogram HEAD"
      "-L 1,80 HEAD" "--first-parent HEAD" "--root v2.30.0..HEAD")
n=0 bad=0 failed=0
for f in $files; do
	git -C "$R" cat-file -e "HEAD:$f" 2>/dev/null || { echo "skip missing $f"; continue; }
	for s in $sets; do
		a=$("$STOCK" -C "$R" blame ${=s} -- "$f" 2>&1); ra=$?
		b=$("$PATCHED" -C "$R" blame --threads=$T ${=s} -- "$f" 2>&1); rb=$?
		n=$((n + 1))
		[ $ra -ne 0 ] && { failed=$((failed + 1)); echo "stock failed: $f [$s]"; }
		if [ "$a" != "$b" ] || [ $ra -ne $rb ]; then
			bad=$((bad + 1)); echo "MISMATCH: $f [$s]"
		fi
	done
done
echo "compared $n blames: $bad mismatches, $failed where stock itself failed"
[ $bad -eq 0 ]
