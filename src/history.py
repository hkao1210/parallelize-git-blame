"""Conservative scope validation and reproducible Git invocation."""
import os
import shutil
import subprocess
import sys
from contextlib import ExitStack
from time import perf_counter
from pathlib import Path

class Unsupported(ValueError):
    pass

def _resolve_git():
    """Real git executable. On macOS /usr/bin/git is an xcrun shim that adds
    roughly 15 ms per launch; exec the developer-directory binary directly."""
    override = os.environ.get('PARALLEL_BLAME_GIT')
    if override:
        return override
    found = shutil.which('git') or 'git'
    if sys.platform == 'darwin' and os.path.realpath(found) == '/usr/bin/git':
        developer = os.environ.get('DEVELOPER_DIR')
        if not developer:
            link = '/var/db/xcode_select_link'
            developer = os.path.realpath(link) if os.path.exists(link) else '/Library/Developer/CommandLineTools'
        real = os.path.join(developer, 'usr', 'bin', 'git')
        if os.access(real, os.X_OK):
            return real
    return found

GIT = _resolve_git()

def git_environment(env=None):
    clean = {k: v for k, v in os.environ.items() if not k.startswith('GIT_')}
    clean.update(GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull,
                 LC_ALL='C', GIT_NO_REPLACE_OBJECTS='1')
    clean.update(env or {})
    return clean

def git_command(repo, *args):
    return [GIT, '-c', 'core.attributesFile=' + os.devnull, '-C', str(repo), *args]

def spawn(repo, *args, stdin=False, env=None):
    return subprocess.Popen(git_command(repo, *args), env=git_environment(env),
                            stdin=subprocess.PIPE if stdin else subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)

def finish(process, data=None):
    out, err = process.communicate(data)
    if process.returncode:
        raise subprocess.CalledProcessError(process.returncode, process.args, out, err)
    return out

def git(repo, *args, env=None):
    with spawn(repo, *args, env=env) as process:
        return finish(process)

def lines(blob):
    # Git splits on LF only, not Python's broader splitlines delimiters.
    return blob.split(b'\n')[:-1] if blob.endswith(b'\n') else (blob.split(b'\n') if blob else [])

def line_count(blob):
    return blob.count(b'\n') + (1 if blob and not blob.endswith(b'\n') else 0)

def _parse_raw_log(raw):
    """Yield (commit, parents, changes) from `log --raw -z --format=%x01%H %P`;
    changes are (status, new_mode, new_oid, path) byte tuples."""
    tokens = raw.split(b'\0')
    i = 0
    current = None
    while i < len(tokens):
        token = tokens[i].lstrip(b'\n')
        i += 1
        if token.startswith(b'\x01'):
            if current:
                yield current
            fields = token[1:].decode().split()
            current = (fields[0], fields[1:], [])
        elif token.startswith(b':'):
            _, new_mode, _, new_oid, status = token[1:].split(b' ')
            current[2].append((status[:1], new_mode, new_oid, tokens[i]))
            i += 1
        elif token:
            raise ValueError(f'unexpected raw log token {token[:40]!r}')
    if current:
        yield current

def _read_blobs(process, oids):
    out = finish(process, b''.join(oid.encode() + b'\n' for oid in oids))
    blobs = {}
    pos = 0
    for oid in oids:
        end = out.index(b'\n', pos)
        header = out[pos:end].split()
        if len(header) != 3 or header[0].decode() != oid or header[1] != b'blob':
            raise ValueError(f'cat-file --batch: unexpected header {out[pos:end]!r}')
        size = int(header[2])
        blobs[oid] = out[end + 1:end + 1 + size]
        pos = end + 2 + size
    return blobs

def discover(repo, revision, path, stats=None):
    started = perf_counter()
    stats = stats if stats is not None else {}
    if not revision or revision.startswith('-'):
        raise Unsupported('revision must not be an option')
    if not path or path.startswith('-') or any(c in path for c in ':\n\r\0') or Path(path).is_absolute() or '..' in Path(path).parts:
        raise Unsupported('requires a simple repository-relative path')
    target = path.encode()
    with ExitStack() as stack:
        # Independent queries start together so their process startups overlap;
        # results are still checked in the original order. Popen.__exit__ reaps
        # any process left unread when an early check raises.
        def start(*args, stdin=False):
            return stack.enter_context(spawn(repo, *args, stdin=stdin))
        info = start('rev-parse', '--show-toplevel', '--is-shallow-repository',
                     '--path-format=absolute', '--git-path', 'info/grafts',
                     '--git-path', 'info/attributes', '--verify', '--end-of-options',
                     revision + '^{commit}')
        config = start('config', '--local', '--list')
        replace = start('for-each-ref', 'refs/replace')
        log = start('log', '--reverse', '--root', '-r', '--raw', '-z', '--no-renames',
                    '--no-abbrev', '--no-color', '--no-show-signature', '--ignore-submodules=none',
                    '--format=%x01%H %P', '--end-of-options', revision + '^{commit}')
        objects = start('cat-file', '--batch', stdin=True)

        root, shallow, grafts, attrs, head = finish(info).decode().splitlines()
        root = Path(root)
        for parent in [Path('.'), *Path(path).parents]:
            if (root / parent / '.gitattributes').exists():
                raise Unsupported('working-tree attributes')
        if any(x.startswith(('diff.', 'blame.', 'core.attributesfile', 'include.', 'includeif.'))
               for x in finish(config).decode().lower().splitlines()):
            raise Unsupported('custom diff/blame/attribute/include configuration')
        if shallow != 'false':
            raise Unsupported('shallow history')
        if finish(replace).strip():
            raise Unsupported('replacement objects')
        if Path(grafts).exists() or Path(attrs).exists():
            raise Unsupported('grafts or repository attributes')

        # Tree state is tracked incrementally from per-commit raw diffs instead
        # of listing every tree: entry count, and the target's mode and blob.
        commits, found_per_commit = [], []
        entries, found, seen = 0, None, False
        for commit, parents, changes in _parse_raw_log(finish(log)):
            if len(parents) > 1:
                raise Unsupported('merge commits')
            for status, mode, oid, name in changes:
                if status == b'A':
                    entries += 1
                elif status == b'D':
                    entries -= 1
                if status != b'D' and name.split(b'/')[-1] == b'.gitattributes':
                    raise Unsupported('historical attributes')
                if name == target:
                    if status == b'D':
                        found = None
                    else:
                        if mode not in (b'100644', b'100755'):
                            raise Unsupported('non-regular file')
                        found = oid.decode()
            if found is None and entries:
                raise Unsupported('target absent from a nonempty tree; possible rename ancestry')
            if found is None and seen:
                raise Unsupported('whole-file deletion/recreation')
            seen |= found is not None
            commits.append(commit)
            found_per_commit.append(found)
        if commits[-1] != head:
            raise ValueError('log and rev-parse disagree on the revision')
        if not seen:
            raise Unsupported('target file does not exist')
        history_seconds = perf_counter() - started

        before = perf_counter()
        cache = _read_blobs(objects, list(dict.fromkeys(x for x in found_per_commit if x)))
        for blob in cache.values():
            if b'\0' in blob:
                raise Unsupported('binary NUL content')
        blobs = [(found, cache[found] if found else b'') for found in found_per_commit]
        object_seconds = perf_counter() - before
    stats.update(history_seconds=history_seconds, object_seconds=object_seconds,
                 commits=len(commits), unique_blobs=len(cache),
                 blob_bytes=sum(map(len, cache.values())))
    return commits, blobs
