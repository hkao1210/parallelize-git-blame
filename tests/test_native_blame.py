import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from src.history import git, git_environment
from src.oracle import blame, parse as parse_porcelain
from .fixtures import CASES, create, random_versions

BIN = Path(__file__).resolve().parent.parent / 'native' / 'pb_blame'


def run_native_blame(repo, revision, path, mode='sequential', workers=1, window=8, backend='native'):
    cmd = [
        str(BIN), str(repo), revision, path,
        '--mode', mode, '--workers', str(workers),
        '--window', str(window), '--backend', backend,
    ]
    proc = subprocess.run(cmd, env=git_environment(), capture_output=True)
    if proc.returncode != 0:
        raise RuntimeError(proc.returncode, proc.stderr.decode(errors='replace'))
    payload = json.loads(proc.stdout)
    return [tuple(x) for x in payload['attribution']], payload['stats']


class NativeBlameCorrectness(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not BIN.exists():
            raise RuntimeError(f'Missing {BIN}; run make -C native first')

    def check_history(self, versions):
        with tempfile.TemporaryDirectory() as directory:
            repo = Path(directory)
            commits = create(repo, versions)
            for commit, content in zip(commits, versions):
                if content is not None:
                    actual, stats = run_native_blame(repo, commit, 'file.txt', 'sequential', 1)
                    self.assertEqual(stats['io_backend'], 'native')
                    expected = blame(repo, commit, 'file.txt')
                    self.assertEqual(actual, expected)

    def test_deterministic(self):
        for name, versions in CASES.items():
            with self.subTest(case=name):
                self.check_history(versions)

    def test_randomized(self):
        for seed in range(100):
            with self.subTest(seed=seed):
                self.check_history(random_versions(seed))

    def test_parallel_and_windows(self):
        cases = list(CASES.items()) + [(f'random_{seed}', random_versions(seed)) for seed in range(100)]
        for name, versions in cases:
            with self.subTest(case=name), tempfile.TemporaryDirectory() as directory:
                repo = Path(directory)
                create(repo, versions)
                expected = blame(repo, 'HEAD', 'file.txt')
                for mode in ('full', 'windowed'):
                    for workers in (1, 2, 4):
                        actual, stats = run_native_blame(repo, 'HEAD', 'file.txt', mode, workers, 2)
                        self.assertEqual(actual, expected)
                        self.assertEqual(stats['duplicate_diffs'], 0)

    def test_early_stop_and_full_work(self):
        with tempfile.TemporaryDirectory() as directory:
            repo = Path(directory)
            create(repo, [b'old\n'] * 10 + [b'new\n'])
            expected = blame(repo, 'HEAD', 'file.txt')
            for workers in (1, 2, 4, 8):
                actual, stats = run_native_blame(repo, 'HEAD', 'file.txt', 'windowed', workers, 2)
                self.assertEqual(actual, expected)
                self.assertEqual(stats['unprocessed_edges'], 8)
                self.assertEqual(stats['commits'], 11)
            actual, stats = run_native_blame(repo, 'HEAD', 'file.txt', 'full', 4, 8)
            self.assertEqual(actual, expected)
            self.assertEqual(stats['unprocessed_edges'], 0)

    def assert_unsupported(self, repo, revision, path, mode='sequential', workers=1):
        with self.assertRaises(RuntimeError) as ctx:
            run_native_blame(repo, revision, path, mode=mode, workers=workers)
        code, stderr = ctx.exception.args
        self.assertEqual(code, 2, msg=f'expected exit code 2, got {code}: {stderr}')

    def test_scope_rejections(self):
        # Merge
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            commits = create(repo, [b'a\n', b'a\nb\n'])
            tree = git(repo, 'rev-parse', 'HEAD^{tree}').decode().strip()
            merge = git(repo, 'commit-tree', tree, '-p', commits[0], '-p', commits[1], '-m', 'merge').decode().strip()
            self.assert_unsupported(repo, merge, 'file.txt')

        # Binary NUL at HEAD and in history
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            create(repo, [b'a\0b', b'clean\n'])
            self.assert_unsupported(repo, 'HEAD', 'file.txt', mode='full', workers=2)
            (repo / 'file.txt').write_bytes(b'x\0y')
            git(repo, 'add', 'file.txt')
            git(repo, 'commit', '-qm', 'bin')
            self.assert_unsupported(repo, 'HEAD', 'file.txt', mode='sequential')

        # Deletion and recreation
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            create(repo, [b'a\n'])
            git(repo, 'rm', '-q', 'file.txt')
            git(repo, 'commit', '-qm', 'delete')
            self.assert_unsupported(repo, 'HEAD', 'file.txt')

        # Working tree .gitattributes (root and nested dir)
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            create(repo, [b'a\n'])
            (repo / 'sub').mkdir()
            (repo / 'sub' / 'file.txt').write_bytes(b'a\n')
            git(repo, 'add', 'sub/file.txt')
            git(repo, 'commit', '-qm', 'sub')
            (repo / 'sub' / '.gitattributes').write_text('* diff=custom\n')
            self.assert_unsupported(repo, 'HEAD', 'sub/file.txt')
            (repo / 'sub' / '.gitattributes').unlink()
            (repo / '.gitattributes').write_text('* diff=custom\n')
            self.assert_unsupported(repo, 'HEAD', 'sub/file.txt')

        # Historical .gitattributes
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            create(repo, [b'a\n'])
            (repo / '.gitattributes').write_text('* diff=custom\n')
            git(repo, 'add', '.gitattributes')
            git(repo, 'commit', '-qm', 'hist attr')
            git(repo, 'rm', '-q', '.gitattributes')
            git(repo, 'commit', '-qm', 'rm attr')
            self.assert_unsupported(repo, 'HEAD', 'file.txt')

        # info/grafts and info/attributes
        for rel in ('info/grafts', 'info/attributes'):
            with tempfile.TemporaryDirectory() as d:
                repo = Path(d)
                create(repo, [b'a\n'])
                p = repo / '.git' / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text('dummy\n')
                self.assert_unsupported(repo, 'HEAD', 'file.txt')

        # Shallow repository
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'src'
            dst = Path(d) / 'dst'
            create(src, [b'a\n', b'a\nb\n'])
            git(Path(d), 'clone', '--depth', '1', f'file://{src}', str(dst))
            self.assert_unsupported(dst, 'HEAD', 'file.txt')

        # Replace refs
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            commits = create(repo, [b'a\n', b'b\n'])
            git(repo, 'replace', commits[1], commits[0])
            self.assert_unsupported(repo, 'HEAD', 'file.txt')

        # Local config entries
        for key, val in (
            ('diff.algorithm', 'histogram'),
            ('blame.ignoreRevsFile', 'ignored'),
            ('core.attributesFile', 'attrs'),
            ('include.path', 'extra'),
            ('includeIf.gitdir:x.path', 'extra'),
        ):
            with tempfile.TemporaryDirectory() as d:
                repo = Path(d)
                create(repo, [b'a\n'])
                git(repo, 'config', key, val)
                self.assert_unsupported(repo, 'HEAD', 'file.txt')

        # Rename ancestry / target absent from nonempty tree
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            create(repo, [b'a\n'])
            git(repo, 'mv', 'file.txt', 'renamed.txt')
            git(repo, 'commit', '-qm', 'rename')
            self.assert_unsupported(repo, 'HEAD', 'renamed.txt')

        # Symlink (non-regular file)
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            create(repo, [b'a\n'])
            (repo / 'link.txt').symlink_to('file.txt')
            git(repo, 'add', 'link.txt')
            git(repo, 'commit', '-qm', 'symlink')
            self.assert_unsupported(repo, 'HEAD', 'link.txt')

        # Bad revision / path args
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            create(repo, [b'a\n'])
            self.assert_unsupported(repo, '-HEAD', 'file.txt')
            self.assert_unsupported(repo, 'HEAD', '-file.txt')
            self.assert_unsupported(repo, 'HEAD', '/etc/passwd')
            self.assert_unsupported(repo, 'HEAD', 'a:b')
            self.assert_unsupported(repo, 'HEAD', '../file.txt')

    def test_allowed_edge_cases(self):
        # Empty commits before creation, other files present, empty-and-refill
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            create(repo, [None, None, b'a\n', b'', b'x\ny\n'])
            (repo / 'other.txt').write_text('other\n')
            git(repo, 'add', 'other.txt')
            git(repo, 'commit', '-qm', 'other')
            expected = blame(repo, 'HEAD', 'file.txt')
            for mode in ('sequential', 'full', 'windowed'):
                actual, stats = run_native_blame(repo, 'HEAD', 'file.txt', mode=mode, workers=1)
                self.assertEqual(stats['io_backend'], 'native')
                self.assertEqual(actual, expected)

    def test_packed_repo_tags_nested_and_fallback(self):
        # Packed repo with OFS_DELTA chains, annotated tags, packed-refs, nested dirs
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            git(repo, 'init', '-q', '--object-format=sha1')
            git(repo, 'config', 'user.name', 'Fixture')
            git(repo, 'config', 'user.email', 'fixture@example.invalid')
            git(repo, 'config', 'core.autocrlf', 'false')
            git(repo, 'config', 'commit.gpgsign', 'false')

            (repo / 'a' / 'b').mkdir(parents=True)
            (repo / 'other').mkdir()
            lines = [f'line {i:04d} initial\n'.encode() for i in range(400)]
            for rev in range(25):
                for j in range(10):
                    idx = (rev * 17 + j * 3) % len(lines)
                    lines[idx] = f'line {idx:04d} rev {rev}\n'.encode()
                (repo / 'a' / 'b' / 'c.txt').write_bytes(b''.join(lines))
                (repo / 'other' / f'f{rev % 3}.txt').write_text(f'rev {rev}\n')
                git(repo, 'add', 'a/b/c.txt', f'other/f{rev % 3}.txt')
                stamp = f'{1700001000 + rev} +0000'
                git(repo, 'commit', '-qm', f'r{rev}',
                    env={'GIT_AUTHOR_DATE': stamp, 'GIT_COMMITTER_DATE': stamp})
                if rev == 12:
                    git(repo, 'tag', '-a', 'v1', '-m', 'annotated tag',
                        env={'GIT_AUTHOR_DATE': stamp, 'GIT_COMMITTER_DATE': stamp})

            git(repo, 'repack', '-adq')
            git(repo, 'pack-refs', '--all')

            for rev in ('HEAD', 'v1'):
                expected = blame(repo, rev, 'a/b/c.txt')
                for mode in ('sequential', 'full', 'windowed'):
                    workers_list = (1,) if mode == 'sequential' else (1, 2, 4, 8)
                    for w in workers_list:
                        actual, stats = run_native_blame(repo, rev, 'a/b/c.txt', mode=mode, workers=w, backend='native')
                        self.assertEqual(stats['io_backend'], 'native')
                        self.assertEqual(actual, expected)

            # Fallback on complex revspec HEAD~1
            expected_prev = blame(repo, 'HEAD~1', 'a/b/c.txt')
            actual_prev, stats_prev = run_native_blame(repo, 'HEAD~1', 'a/b/c.txt', mode='full', workers=4, backend='native')
            self.assertEqual(stats_prev['io_backend'], 'subproc')
            self.assertEqual(actual_prev, expected_prev)

            # Explicit subproc backend regression check
            actual_sub, stats_sub = run_native_blame(repo, 'HEAD', 'a/b/c.txt', mode='windowed', workers=4, backend='subproc')
            self.assertEqual(stats_sub['io_backend'], 'subproc')
            self.assertEqual(actual_sub, blame(repo, 'HEAD', 'a/b/c.txt'))

            # Historical .gitattributes in an unrelated subtree must be rejected
            (repo / 'other' / '.gitattributes').write_text('* diff=custom\n')
            git(repo, 'add', 'other/.gitattributes')
            git(repo, 'commit', '-qm', 'add unrelated attr')
            git(repo, 'rm', '-q', 'other/.gitattributes')
            git(repo, 'commit', '-qm', 'rm unrelated attr')
            self.assert_unsupported(repo, 'HEAD', 'a/b/c.txt')

    def test_porcelain_formats(self):
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            create(repo, [b'keep\r\nold\n', b'keep\r\nnew line\nlast'])
            git(repo, 'repack', '-adq')
            expected = blame(repo, 'HEAD', 'file.txt')
            for backend in ('native', 'subproc'):
                for fmt in ('porcelain', 'line-porcelain'):
                    proc = subprocess.run(
                        [str(BIN), str(repo), 'HEAD', 'file.txt',
                         '--mode', 'full', '--workers', '2',
                         '--backend', backend, '--format', fmt],
                        env=git_environment(), capture_output=True, check=True,
                    )
                    self.assertEqual(parse_porcelain(proc.stdout), expected)
                    text = proc.stdout.decode()
                    self.assertIn('\nauthor Fixture\n', text)
                    self.assertIn('\ncommitter Fixture\n', text)
                    self.assertIn('\nsummary revision ', text)
                    self.assertIn('\nfilename file.txt\n', text)
                    self.assertIn('\tkeep\r\n', text)
                    self.assertIn('\tlast\n', text)

    def test_porcelain_bytes_match_git(self):
        # Byte-for-byte, including group line counts on group headers and
        # metadata placement; parse_porcelain alone ignores both.
        cases = list(CASES.items()) + [(f'random_{seed}', random_versions(seed)) for seed in range(30)]
        for name, versions in cases:
            with self.subTest(case=name), tempfile.TemporaryDirectory() as d:
                repo = Path(d)
                create(repo, versions)
                for fmt in ('porcelain', 'line-porcelain'):
                    expected = git(repo, 'blame', '--' + fmt, 'HEAD', '--', 'file.txt')
                    for backend, mode, workers in (('native', 'full', 2), ('subproc', 'windowed', 2),
                                                   ('native', 'sequential', 1)):
                        proc = subprocess.run(
                            [str(BIN), str(repo), 'HEAD', 'file.txt', '--mode', mode,
                             '--workers', str(workers), '--window', '2',
                             '--backend', backend, '--format', fmt],
                            env=git_environment(), capture_output=True, check=True)
                        self.assertEqual(proc.stdout, expected, f'{fmt} {backend} {mode}')

    def test_ambiguous_tag_and_branch_prefers_tag(self):
        # Git's ref_rev_parse_rules try refs/tags/<name> before refs/heads/<name>.
        with tempfile.TemporaryDirectory() as d:
            repo = Path(d)
            commits = create(repo, [b'a\n', b'a\nb\n', b'a\nb\nc\n'])
            git(repo, 'tag', '-a', 'same', '-m', 'tag', commits[0])
            git(repo, 'branch', 'same', commits[1])
            git(repo, 'pack-refs', '--all')
            git(repo, 'tag', 'loose', commits[0])
            git(repo, 'branch', 'loose', commits[1])
            for name in ('same', 'loose'):
                with self.subTest(ref=name):
                    actual, stats = run_native_blame(repo, name, 'file.txt')
                    self.assertEqual(stats['io_backend'], 'native')
                    self.assertEqual(actual, blame(repo, name, 'file.txt'))
                    self.assertEqual(len(actual), 1)


if __name__ == '__main__':
    unittest.main()
