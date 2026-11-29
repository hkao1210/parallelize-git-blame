"""In-process line diffs through Git's vendored xdiff, loaded with ctypes.

The shared library is compiled on first use into native/build/, keyed by a hash
of its sources and flags. ctypes releases the GIL during the foreign call, so
diffs issued from several threads run concurrently.
"""
import ctypes
import hashlib
import os
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

NATIVE = Path(__file__).resolve().parent.parent / 'native'
SOURCES = [NATIVE / 'pb_xdiff.c'] + [NATIVE / 'vendor' / 'xdiff' / name for name in (
    'xdiffi.c', 'xprepare.c', 'xutils.c', 'xemit.c', 'xpatience.c', 'xhistogram.c')]
HEADERS = sorted((NATIVE / 'vendor' / 'xdiff').glob('*.h')) + [NATIVE / 'shim' / 'git-compat-util.h']
FLAGS = ['-O2', '-fPIC', '-shared', '-I' + str(NATIVE / 'shim'), '-I' + str(NATIVE / 'vendor' / 'xdiff')]

class BuildError(RuntimeError):
    pass

def _compile(target):
    compiler = os.environ.get('CC', 'cc')
    command = [compiler, *FLAGS, '-o', str(target), *map(str, SOURCES)]
    attempts = [None]
    if sys.platform == 'darwin':
        # Some Command Line Tools installs ship a newest SDK whose .tbd stubs
        # their linker cannot read; the MacOSX.sdk symlink is the stable one.
        fallback = Path('/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk')
        if fallback.exists() and 'SDKROOT' not in os.environ:
            attempts.append(str(fallback))
    errors = []
    for sdk in attempts:
        env = dict(os.environ, SDKROOT=sdk) if sdk else None
        result = subprocess.run(command, env=env, capture_output=True, text=True)
        if result.returncode == 0:
            return
        errors.append(f'SDKROOT={sdk or "(default)"}: {result.stderr.strip()}')
    raise BuildError('could not compile native/pb_xdiff.c; set PARALLEL_BLAME_DIFF=git '
                     'to use git subprocess diffs instead.\n' + '\n'.join(errors))

def _library_path():
    digest = hashlib.sha256(' '.join(FLAGS).encode())
    for path in SOURCES + HEADERS:
        digest.update(path.read_bytes())
    suffix = '.dylib' if sys.platform == 'darwin' else '.so'
    build = NATIVE / 'build'
    target = build / f'libpbxdiff-{digest.hexdigest()[:16]}{suffix}'
    if not target.exists():
        build.mkdir(exist_ok=True)
        # Compile to a private name and rename, so concurrent first uses are safe.
        fd, partial = tempfile.mkstemp(dir=build, suffix=suffix)
        os.close(fd)
        try:
            _compile(partial)
            os.replace(partial, target)
        finally:
            if os.path.exists(partial):
                os.unlink(partial)
    return target

_lock = threading.Lock()
_lib = None

def _load():
    global _lib
    with _lock:
        if _lib is None:
            lib = ctypes.CDLL(str(_library_path()))
            lib.pb_diff.argtypes = [ctypes.c_char_p, ctypes.c_long, ctypes.c_char_p, ctypes.c_long,
                                    ctypes.c_ulong, ctypes.POINTER(ctypes.POINTER(ctypes.c_long)),
                                    ctypes.POINTER(ctypes.c_long)]
            lib.pb_diff.restype = ctypes.c_int
            lib.pb_free.argtypes = [ctypes.POINTER(ctypes.c_long)]
            lib.pb_free.restype = None
            lib.pb_flag_indent_heuristic.restype = ctypes.c_ulong
            lib.flags = lib.pb_flag_indent_heuristic()
            _lib = lib
    return _lib

def hunks(old, new):
    """Zero-based (old_start, old_count, new_start, new_count) hunks, matching
    `git diff --diff-algorithm=myers --indent-heuristic --unified=0`."""
    lib = _lib or _load()
    out = ctypes.POINTER(ctypes.c_long)()
    count = ctypes.c_long()
    if lib.pb_diff(old, len(old), new, len(new), lib.flags, ctypes.byref(out), ctypes.byref(count)) != 0:
        raise MemoryError('xdiff failed')
    try:
        flat = out[:4 * count.value] if count.value else []
    finally:
        lib.pb_free(out)
    return [tuple(flat[i:i + 4]) for i in range(0, len(flat), 4)]
