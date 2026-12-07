#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Hold disposable root-owned GIF test generations until stdin closes."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def stage(root, name, bundle):
    managed = root / name
    generations = managed / 'generations'
    generations.mkdir(parents=True)
    manifest = (bundle / 'manifest.json').read_bytes()
    digest = hashlib.sha256(b'holonight-images-policy-1\n' + manifest).hexdigest()
    generation = generations / digest
    shutil.copytree(bundle, generation)
    (managed / 'current').write_text(digest + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('relocated_runtime', type=Path)
    parser.add_argument('pause_runtime', type=Path)
    parser.add_argument('legacy_runtime', type=Path)
    parser.add_argument('--consumer', type=Path)
    parser.add_argument('--fixtures', type=Path)
    args = parser.parse_args()
    if args.consumer:
        if not args.fixtures or os.geteuid() == 0:
            parser.error('run the consumer as the ordinary user with --fixtures')
        command = ['sudo', '-A', 'python3', str(Path(__file__).resolve()),
                   str(args.relocated_runtime), str(args.pause_runtime), str(args.legacy_runtime)]
        with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as staging:
            try:
                root = staging.stdout.readline().strip()
                if not root:
                    raise RuntimeError('protected fixture staging failed')
                env = dict(os.environ, HN_GIF_TEST_MANAGED=root)
                subprocess.run([args.consumer, args.relocated_runtime, args.fixtures], env=env, check=True)
            finally:
                staging.stdin.close()
            if staging.wait() != 0:
                raise RuntimeError('protected fixture cleanup failed')
        return
    if os.geteuid() != 0:
        parser.error('root is required to stage a protected fixture')
    os.umask(0o022)
    with tempfile.TemporaryDirectory(prefix='holonight-gif-test-', dir='/run') as directory:
        root = Path(directory)
        root.chmod(0o755)
        stage(root, 'production', args.relocated_runtime)
        stage(root, 'legacy', args.legacy_runtime)
        stage(root, 'pause', args.pause_runtime)
        print(root, flush=True)
        sys.stdin.readline()


if __name__ == '__main__':
    main()
