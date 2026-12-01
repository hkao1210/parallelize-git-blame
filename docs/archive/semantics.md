# Sequential semantics checkpoint

> **Archived (standalone-engine phase).** Not the paper's subject; see [../paper-focus.md](../paper-focus.md) and [README.md](README.md).

## Pinned implementation and evidence

Execution uses Git 2.54.0 (Apple Git-157). Source inspection used upstream
[v2.54.0 blame.c](https://github.com/git/git/blob/v2.54.0/blame.c)
(`diff_hunks`, `pass_blame_to_parent`) and
[builtin/blame.c](https://github.com/git/git/blob/v2.54.0/builtin/blame.c)
(`git_blame_config`, initialization of `sb.xdl_opts`). Download hashes and URLs
are recorded in `results/environment.json`. Upstream is not proof that Apple's
patched binary has identical internals; differential tests validate that binary.

`pass_blame_to_parent` loads the full parent/child blobs, calls xdiff, and passes
unchanged ranges to the parent. Remaining lines terminate at the child commit.
The default algorithm is Myers, with the configured indent heuristic inherited
by blame. Thus fixed, full-blob per-edge hunks appear suitable for composition
on this restricted single-parent history. This is a feasibility argument, not a
proof for all Git behavior or versions.

The [blame documentation](https://github.com/git/git/blob/v2.54.0/Documentation/git-blame.adoc)
notes automatic whole-file rename following. Consequently merely passing
`--no-renames` to diff would not establish scope correctness. We reject target absence in any nonempty historical tree and whole-file
disappearance after creation. Other paths are now permitted when the target
persists: `find_origin` resolves the same path before `find_rename` is attempted.
The [diff documentation](https://github.com/git/git/blob/v2.54.0/Documentation/diff-options.adoc)
describes the indent heuristic and hunk generation options.

## Boundary algebra

For boundaries A (older), B, C (newer), summary S[A,B] has one entry for each
line in B. An entry is either a zero-based surviving index into A, or a terminal
`Origin(commit, original_line)` inside (A,B]. Root lines terminate at the root;
creation from an absent file terminates at its creation commit. Original origin
line numbers are one-based. The final output preserves final line order.

`compose(older, newer)` implements S[A,B] composed with S[B,C]: replace each
surviving index in newer by older[index]; leave newer terminal origins untouched.
Identity is the index vector of a boundary. Associativity follows entrywise:
terminal entries remain terminal; surviving entries perform the same successive
lookups in either parenthesization. Composition requires compatible boundaries;
the plain tuple representation relies on the caller for this invariant.
Executable tests cover 1,000 random compatible triples, identities, and terminal
absorption. These tests verify the algebra, not Git matching correctness.

Changed child ranges receive terminal origins immediately. Reintroduced text
never searches for earlier equal text, so deletion followed by reinsertion does
not reconnect an old origin. Adjacent matching uses Git's xdiff with Myers,
indent heuristic enabled, zero context, zero inter-hunk context, and no external
diff/textconv/rename processing (in-process since 2026-11-29, including Git's
zero-context common-tail trimming; `PARALLEL_BLAME_DIFF=git` uses `git diff`). Unchanged ranges become index mappings. Hunk
coordinates with zero-length ranges have special insertion/deletion semantics.
Lines split on LF only; missing final newline is left to Git's diff semantics.

## Scope and unresolved questions

Only complete linear ancestry, committed regular file content, no NUL bytes,
and default attribution. All ancestors are inspected, including untouched
commits, before mapping. Empty trees before creation are supported. Target absence in nonempty trees, historical attributes,
merges, shallow repositories, replace refs, grafts, local
attributes, custom diff/blame/include configuration and whole-file disappearance
are rejected. Global/system configuration is excluded for reproducibility.
CLI accepts no -M/-C/-w/ignore-rev/reverse/range options. Ignored revisions cannot
enter through local blame config. Target content may become empty and refill.

Unresolved: broader real repository scope validation, Apple source differences,
large-file xdiff limits, unusual repository extensions/configuration, and whether
adversarial ambiguous hunks reveal a discrepancy. Full-blob matching is crucial;
computing diffs on unresolved slices instead could change alignment. No claim
about merges, rename tracking, copied/moved lines, or ignored commits is made.

Global attributes are disabled with `-c core.attributesFile=/dev/null` on every Git invocation; working-tree `.gitattributes` along the target path are rejected.

## Performance-phase extension (2026-11-18)

Sequential resolution now composes backward and can stop diffing once all
entries are terminal. Full mode intentionally processes every edge; windowed
mode checks only at disjoint geometric window boundaries. All modes still
validate the full history and eagerly cache unique blobs. Unchanged blob IDs
produce identity summaries without spawning diff. At most the requested number
of diff tasks run at once. See `docs/archive/benchmark-method.md` for details.
The early report describes the original forward eager implementation; its
checkpoint is preserved at commit eb8ff39.

## Standalone C engine (`v2` / `v3`)

`native/pb_blame` preserves the exact boundary algebra and conservative scope checks using run-length interval summaries (`pb_summary_t` in `native/pb_intervals.c`), associative interval composition (`pb_compose`), and parallel binary-tree reduction within each window (`pb_pool.h`).

In `v3` (`--backend native`), repository validation (`pb_git_native.c`) inspects `.git/config`, `.gitattributes`, `shallow`, `info/grafts`, `info/attributes`, `refs/replace`, and `packed-refs`, walks the commit chain in-process via `mmap` packfiles (v2) and loose objects, and validates trees in parallel across worker threads before lazily decompressing only the blobs needed by processed windows. In `sequential` and `windowed` modes, binary NUL detection runs lazily on blobs actually read by executed windows (matching eager vs lazy trade-offs documented above); `full` mode inspects every differing blob in history. Complex revisions, non-v2 packs, alternates, worktree `.git` files, or repository format extensions automatically fall back to `--backend subproc`.
