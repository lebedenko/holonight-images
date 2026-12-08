#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Qualify host-native byte-only Qt SVG rendering against direct Quick Look calls."""
import argparse
import base64
import json
import os
from pathlib import Path
import select
import subprocess
import threading
import time

from color import encode
from harness import RequestCancelled, Worker
from runtime_bundle import digest, prepare, validate
from runtime_evidence import Invocation, destination, guarded_main, require, validate_report
from runtime_trace import analyze, require_trial

INPUT_LIMIT = 10 * 1024 * 1024
SUCCESS, UNSUPPORTED, DAMAGED, RESOURCE_LIMIT = range(4)
NONE, LOCAL_REFERENCE, EXTERNAL_REFERENCE = range(3)
GEOMETRY = ('default_size', 'view_box', 'document_size')
CONTROL = ('outcome', 'resource_reason', *GEOMETRY, 'width', 'height')
BOUNDS = (128, 512, 1401)


def svg(attributes, body):
    return f'<svg xmlns="http://www.w3.org/2000/svg" {attributes}>{body}</svg>'.encode()


def write_fixtures(directory):
    directory.mkdir()
    png = encode([(0, 200, 100, 128)], 8, 4, None)
    reference = directory / 'referenced.png'
    reference.write_bytes(png)
    square = 'width="24" height="24" viewBox="0 0 24 24"'
    vector = svg(square, '<rect width="12" height="12" fill="red"/>')
    fixtures = {
        'vector': vector,
        'fractional': svg('width="7.5" height="3.5" viewBox="0 0 15 7"',
                          '<rect width="15" height="7" fill="blue"/>'),
        'viewbox': svg('viewBox="1 2 2.5 5"', '<rect x="1" y="2" width="2.5" height="5" fill="lime"/>'),
        'embedded': svg(square, f'<image width="24" height="24" href="data:image/png;base64,'
                               f'{base64.b64encode(png).decode()}"/>'),
        'local': svg(square, f'<image width="24" height="24" href="{reference.as_uri()}"/>'),
        'remote': svg(square, '<image width="24" height="24" href="https://example.invalid/reference.png"/>'),
        'malformed': vector[:-6],
        'input-budget': vector.ljust(INPUT_LIMIT + 1, b' '),
        'output-budget': vector,
    }
    for name, data in fixtures.items():
        (directory / f'{name}.svg').write_bytes(data)


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2) + '\n')


def expected_success(kind, bound, reply, pixels):
    expected = {
        'vector': ([24, 24], [0, 0, 24, 24], [24, 24], (bound, bound), (255, 0, 0, 255)),
        'fractional': ([7.5, 3.5], [0, 0, 15, 7], [7.5, 3.5],
                       (bound, (bound * 7 + 7) // 15), (0, 0, 255, 255)),
        'viewbox': ([2.5, 5], [1, 2, 2.5, 5], [2.5, 5], ((bound + 1) // 2, bound), (0, 255, 0, 255)),
        'embedded': ([24, 24], [0, 0, 24, 24], [24, 24], (bound, bound), (0, 100, 50, 128)),
    }[kind]
    default_size, view_box, document_size, (width, height), color = expected
    require([reply[key] for key in GEOMETRY] == [default_size, view_box, document_size], reply)
    require((reply['width'], reply['height']) == (width, height), reply)
    require(len(pixels) == width * height * 4, 'unexpected pixel length')

    def pixel(x, y):
        offset = (y * width + x) * 4
        return tuple(pixels[offset:offset + 4])

    require(pixel(width // 4, height // 4) == color, (kind, pixel(width // 4, height // 4), color))
    opposite = (0, 0, 0, 0) if kind == 'vector' else color
    require(pixel(width * 3 // 4, height * 3 // 4) == opposite, (kind, opposite))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('--evidence-dir', type=Path)
    args = parser.parse_args()
    build = args.build.resolve()
    root = destination(args, build, 'quick-look-evidence-')
    print(root, flush=True)
    cases = [(f'{kind}-{bound}', kind, bound, SUCCESS, NONE)
             for kind in ('vector', 'fractional', 'viewbox', 'embedded') for bound in BOUNDS]
    cases += [('local', 'local', 128, UNSUPPORTED, LOCAL_REFERENCE),
              ('remote', 'remote', 128, UNSUPPORTED, EXTERNAL_REFERENCE),
              ('malformed', 'malformed', 128, DAMAGED, NONE),
              ('input-budget', 'input-budget', 128, RESOURCE_LIMIT, NONE),
              ('output-budget', 'output-budget', 8193, RESOURCE_LIMIT, NONE)]
    traced = {'embedded-512', 'local'}
    requirements = {'bundle': dict(artifacts=['runtime-bundle/manifest.json'], min_scopes=0, scopes=[])}
    for name, _, _, outcome, _ in cases:
        artifacts = [f'{name}/direct.json', f'{name}/capture.json']
        if name != 'input-budget':
            artifacts += [f'{name}/worker.json']
        if outcome == SUCCESS:
            artifacts += [f'{name}/{side}.rgba' for side in ('direct', 'worker')]
        if name in traced:
            artifacts += [f'{name}/worker.trace', f'{name}/trace.json']
        requirements[name] = dict(artifacts=artifacts, min_scopes=int(name != 'input-budget'), scopes=[])
    requirements['cancel'] = dict(artifacts=['cancel/ack.txt', 'cancel/capture.json'], min_scopes=1, scopes=[])
    options = dict(build=str(build), evidence_dir=str(root))
    invocation = Invocation(root, 'quick-look-svg', options, requirements, requirements)
    records = invocation.report['records']

    def check(name, action):
        invocation.scenario(name)
        record = dict(name=name, status='failed')
        records.append(record)
        invocation.checkpoint()
        try:
            action(record)
            record['status'] = 'passed'
        except Exception as error:
            record['error'] = repr(error)
        invocation.checkpoint()
        print(name + ': ' + record.get('error', record['status']), flush=True)
        return record['status'] == 'passed'

    fixtures = root / 'fixtures'
    write_fixtures(fixtures)
    fixture_hashes = {path.name: digest(path) for path in sorted(fixtures.iterdir())}
    binaries = {name: build / name for name in ('qt-worker', 'quick-look-direct', 'capture-probe')}
    invocation.report.update(fixtures=fixture_hashes, binaries={name: digest(path) for name, path in binaries.items()})
    bundle = root / 'runtime-bundle'
    if not check('bundle', lambda _: prepare(build, bundle, qt_only=True)):
        invocation.finish(records)
        return 1
    invocation.runtime_bundle = bundle
    _, entry = validate(bundle, binaries['qt-worker'])

    def capture(path, directory):
        process = subprocess.run([binaries['capture-probe'], path, str(INPUT_LIMIT)],
                                 capture_output=True, timeout=15)
        write_json(directory / 'capture.json', dict(returncode=process.returncode, bytes=len(process.stdout),
                                                    stderr=process.stderr.decode()))
        return process

    def trial(record, kind, bound, expected_outcome, expected_reason):
        name = record['name']
        directory = root / name
        directory.mkdir()
        path = fixtures / f'{kind}.svg'
        direct = subprocess.run([binaries['quick-look-direct'], path, str(bound), str(bound)],
                                capture_output=True, timeout=15, check=True)
        header, _, baseline = direct.stdout.partition(b'\n')
        expected = json.loads(header)
        write_json(directory / 'direct.json', expected)
        source = capture(path, directory)
        if kind == 'input-budget':
            require(source.returncode == 1 and source.stderr == b'ResourceLimit: 0 bytes\n' and not source.stdout,
                    'capture did not reject input overflow with zero bytes')
            require((expected['outcome'], expected['resource_reason']) == (RESOURCE_LIMIT, NONE) and not baseline,
                    expected)
            return
        require(source.returncode == 0 and source.stdout == path.read_bytes(), 'capture changed fixture bytes')
        trace = directory / 'worker.trace' if name in traced else None
        worker = Worker(binaries['qt-worker'], trace=trace)
        try:
            actual = worker.request('quick-look-svg', source.stdout, width=bound, height=bound, capture_pixels='raw')
            pixels = actual.pop('pixels')
            write_json(directory / 'worker.json', actual)
            if expected_outcome == SUCCESS:
                (directory / 'direct.rgba').write_bytes(baseline)
                (directory / 'worker.rgba').write_bytes(pixels)
        finally:
            record['stderr'] = worker.close()
        if trace:
            require('/capsule' not in worker.runtime_command and not any(
                str(fixtures) in arg for arg in worker.runtime_command), 'fixture directory mounted or passed in argv')
            findings = analyze(trace.read_text(), cwd=str(Path.cwd()), protected=[fixtures, '/capsule'])
            write_json(directory / 'trace.json', findings)
            require_trial(findings, entry['destination'])
            require('/usr/bin/bwrap' in findings['successful_execs'], 'missing outer sandbox execution')
            require(not any(event['protected'] for event in findings['events']), 'fixture pathname access attempted')
        require({key: actual[key] for key in CONTROL} == expected, (actual, expected))
        require((actual['outcome'], actual['resource_reason']) == (expected_outcome, expected_reason), actual)
        if expected_outcome == SUCCESS:
            expected_success(kind, bound, actual, pixels)
            require(pixels == baseline, 'normalized pixel mismatch')
        else:
            require(not pixels and not baseline and actual['bytes'] == 0, 'error returned pixels')

    for name, kind, bound, outcome, reason in cases:
        check(name, lambda record: trial(record, kind, bound, outcome, reason))

    def cancel(record):
        directory = root / 'cancel'
        directory.mkdir()
        source = capture(fixtures / 'vector.svg', directory)
        require(source.returncode == 0 and source.stdout, 'cancellation capture failed')
        event = threading.Event()

        def acknowledge(phase):
            if phase != 'dispatched':
                return
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                ack = os.pread(worker.stderr.fileno(), 65536, 0)
                if b'quick-look-svg received\n' in ack:
                    (directory / 'ack.txt').write_bytes(ack)
                    require(not select.select([worker.process.stdout], [], [], 0)[0], 'reply available at cancellation')
                    event.set()
                    return
                require(worker.process.poll() is None, 'worker exited before acknowledgement')
                time.sleep(.005)
            raise TimeoutError('worker acknowledgement deadline')

        worker = Worker(binaries['qt-worker'], diagnostic=acknowledge, arguments=['--hold-quick-look-svg'])
        try:
            try:
                worker.request('quick-look-svg', source.stdout, width=512, height=512, cancel_event=event)
            except RequestCancelled as error:
                record['outcome'] = str(error)
                record['accepted_pixels'] = 0
                require(event.is_set() and worker.scope_empty, 'missing cancellation or cleanup proof')
            else:
                raise ValueError('request returned without cancellation')
        finally:
            record['stderr'] = worker.close()

    check('cancel', cancel)
    if not invocation.finish(records):
        return 1
    validate_report(root, json.loads((root / 'report.json').read_text()), requirements,
                    suite='quick-look-svg', options=options, requirements=requirements)
    return 0


if __name__ == '__main__':
    raise SystemExit(guarded_main(main))
