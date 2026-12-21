#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run after the native relocated package test. Keep syscall evidence under the build."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile


def run(*command):
    subprocess.run(command, check=True, timeout=60)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    build = parser.parse_args().build.resolve()
    package = build / 'tests/isolated-package-test'
    consumer = package / 'build/linked-consumer'
    runtime = package / 'relocated prefix/libexec/holonight-images/runtime'
    root = Path(tempfile.mkdtemp(prefix='linked-acceptance-', dir=build))
    print(root, flush=True)
    run(consumer, runtime)
    run('strace', '-o', root / 'enosys', '-e', 'inject=openat2:error=ENOSYS', consumer, runtime, '--enosys')
    assert 'ENOSYS (Function not implemented) (INJECTED)' in (root / 'enosys').read_text()
    run('strace', '-ff', '-s', '4096', '-e', 'trace=%file,%process', '-o', root / 'trace', consumer, runtime)
    workers = []
    for trace in root.glob('trace.*'):
        calls = trace.read_text().splitlines()
        for index, call in enumerate(calls):
            if call.startswith('execve("/usr/libexec/holonight-images-helper",') and call.endswith(' = 0'):
                worker = calls[index+1:]
                assert any('exited with 0' in line for line in worker), trace
                assert not any(token in line for line in worker
                               for token in ('referenced.png', 'main.svg', '/linked-consumer-', 'data:image/')), trace
                workers.append(trace.name)
    assert len(workers) == 8, workers
    print('Clean worker traces', workers)
    run(consumer, root / 'absent', '--unavailable')
    older = root / 'older'
    shutil.copytree(runtime, older)
    manifest = older / 'manifest.json'
    record = json.loads(manifest.read_bytes())
    assert record.pop('svgLinkedResources') == 1
    manifest.write_text(json.dumps(record))
    run(consumer, older, '--unavailable')
    run(package / 'build/isolated-svg-consumer', older, '--viewport')
    record['svgLinkedResources'] = 2
    manifest.write_text(json.dumps(record))
    run(consumer, older, '--unavailable')


if __name__ == '__main__':
    main()
