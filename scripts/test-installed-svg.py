#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the relocated native Release consumer and retain SVG acceptance evidence."""
import argparse
import base64
import importlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'experiments/comparison'))
qualification = importlib.import_module('quick-look-svg')


def scopes():
    populated = set()
    for path in Path('/sys/fs/cgroup/user.slice').rglob('holonight-images-*.scope'):
        try:
            events = (path / 'cgroup.events').read_text().splitlines()
        except FileNotFoundError:
            continue
        if 'populated 1' in events:
            populated.add(str(path))
    return populated


def check_trace(path, fixture_root):
    lines = path.read_text().splitlines()
    pattern = r'^(\d+)\s+execve\("/usr/libexec/holonight-images-helper",.* = 0$'
    workers = [(index, match[1]) for index, line in enumerate(lines) if (match := re.match(pattern, line))]
    qualification.require(len(workers) == 1, 'expected one sandboxed helper execution')
    start, pid = workers[0]
    sandbox_calls = [line for line in lines[start + 1:] if line.split(maxsplit=1)[0] == pid]
    qualification.require(any('exited with 0' in line for line in sandbox_calls), 'missing helper exit')
    qualification.require(not any(str(fixture_root) in line or 'referenced.png' in line for line in sandbox_calls),
                          'sandboxed helper touched the fixture path')
    qualification.write_json(path.with_suffix('.json'), dict(worker=pid, calls=len(sandbox_calls),
                                                             fixture_path_attempts=0, exit=0))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path, help='native provider Release build')
    parser.add_argument('bundles', type=Path, help='native runtime evidence directory with legacy and fault bundles')
    args = parser.parse_args()
    build = args.build.resolve()
    bundles = args.bundles.resolve()
    root = Path(tempfile.mkdtemp(prefix='svg-acceptance-', dir=build))
    print(root, flush=True)
    package = build / 'tests/isolated-package-test'
    consumer = package / 'build/isolated-svg-consumer'
    runtime = package / 'relocated prefix/libexec/holonight-images/runtime'
    fixtures = root / 'fixtures'
    qualification.write_fixtures(fixtures)
    square = 'width="24" height="24" viewBox="0 0 24 24"'
    (fixtures / 'animated.svg').write_bytes(qualification.svg(
        square, '<rect width="24" height="24" fill="red">'
        '<animate attributeName="fill" from="blue" to="blue" dur="1s" repeatCount="indefinite"/></rect>'))
    for kind, extension in [('jpeg', 'jpg'), ('gif', 'gif'), ('webp', 'webp'), ('bmp', 'bmp')]:
        encoded = base64.b64encode((build / f'tests/fixtures/sample.{extension}').read_bytes()).decode()
        (fixtures / f'{kind}.svg').write_bytes(qualification.svg(
            square, f'<image width="24" height="24" href="data:image/{kind};base64,{encoded}"/>'))
    paths = list(fixtures.iterdir()) + [consumer, package / 'build/installed-runtime-faults']
    paths += [directory / name for directory in (runtime, bundles / 'fault', bundles / 'legacy')
              for name in ('manifest.json', 'usr/libexec/holonight-images-helper')]
    qualification.write_json(root / 'hashes.json', {str(path): qualification.digest(path) for path in sorted(paths)})

    def trial(kind, bound=128, outcome=0, reason=0, input_bytes=qualification.INPUT_LIMIT, output_bytes=256 * 1024**2,
              bundle=runtime, runtime_status=0, trace=False):
        name = f'{kind}-{bound}' if runtime_status == 0 else 'legacy'
        directory = root / name
        directory.mkdir()
        pixels = directory / 'pixels.rgba'
        command = [consumer, bundle, fixtures / f'{kind}.svg', str(bound), str(input_bytes), str(output_bytes), pixels]
        if trace:
            syscall_trace = directory / 'worker.trace'
            command = ['strace', '-f', '-s', '4096', '-e', 'trace=%file,%process', '-o', syscall_trace, *command]
        before = scopes()
        with (directory / 'stderr.log').open('w') as errors:
            record = json.loads(subprocess.check_output(command, stderr=errors, timeout=30))
        after = scopes()
        record['new_populated_scopes'] = sorted(after - before)
        record['pixel_bytes'] = pixels.stat().st_size if pixels.exists() else 0
        qualification.write_json(directory / 'result.json', record)
        qualification.require(not record['new_populated_scopes'], record)
        qualification.require(record['runtime'] == runtime_status, record)
        if runtime_status:
            qualification.require('outcome' not in record and not pixels.exists() and
                                  json.loads(record['diagnostic'])['operation']['message'] ==
                                  'runtime does not support SVG rasterization', record)
        else:
            qualification.require((record['outcome'], record['resource_reason']) == (outcome, reason), record)
            if outcome:
                qualification.require(not pixels.exists(), record)
            else:
                data = pixels.read_bytes()
                if kind in ('vector', 'fractional', 'viewbox', 'embedded'):
                    qualification.expected_success(kind, bound, record, data)
                elif kind == 'animated':
                    qualification.require(data == bytes((255, 0, 0, 255)) * (bound * bound), 'SVG animation applied')
                else:
                    qualification.require(any(data[3::4]), 'embedded raster rendered transparent')
        if trace:
            check_trace(syscall_trace, fixtures)
        print(name, flush=True)

    subprocess.run([consumer, '--local-failures'], check=True)
    for kind in ('vector', 'fractional', 'viewbox', 'embedded'):
        for bound in qualification.BOUNDS:
            trial(kind, bound, trace=(kind, bound) == ('embedded', 512))
    for kind in ('jpeg', 'gif', 'webp', 'bmp', 'animated'):
        trial(kind)
    trial('local', outcome=1, reason=1, trace=True)
    trial('remote', outcome=1, reason=2)
    trial('malformed', outcome=2)
    trial('input-budget', outcome=3)
    trial('output-budget', outcome=3, output_bytes=4)
    trial('vector', bundle=bundles / 'legacy', runtime_status=1)
    before = scopes()
    with (root / 'faults.log').open('w') as log:
        subprocess.run([package / 'build/installed-runtime-faults', runtime, bundles / 'fault', '--svg-only'],
                       stdout=log, stderr=subprocess.STDOUT, check=True, timeout=120)
    remaining = sorted(scopes() - before)
    qualification.write_json(root / 'fault-cleanup.json', dict(new_populated_scopes=remaining))
    qualification.require(not remaining, 'fault runtime left a populated scope')


if __name__ == '__main__':
    main()
