#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Qualify the opt-in GIFLIB worker with the comparison sandbox and independent pixels."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import threading
import time

from animation import analyze, encode, fixtures, patch, reference
from gif_attribution import cases
from harness import RequestCancelled, Worker
from runtime_bundle import dependencies, digest, prepare
from runtime_evidence import require


def frame(worker, width, height, expected, delay):
    result = worker.request('frame', width=width, height=height)
    require((result['outcome'], result['width'], result['height'], result.get('delay_ms'),
             result['pixel_sha256'], result.get('giflib_saved_images')) ==
            ('success', width, height, delay, hashlib.sha256(expected).hexdigest(), False), result)


def outcome(worker, operation, expected, payload=b''):
    result = worker.request(operation, payload)
    require(result['outcome'] == expected, result)
    return result


def verify_case(worker, width, height, frames, repeat, data=None, expected=None):
    if data is None:
        data = encode(width, height, frames, repeat)
    if expected is None:
        expected = list(reference(width, height, frames))
    for operation, count in [('load', len(expected)), ('restart', 1), ('restart', len(expected))]:
        fact = outcome(worker, operation, 'loaded', data if operation == 'load' else b'')['intrinsic_loop']
        require((fact['scan_status'], fact['raw_declaration'], fact['infinite'], fact['total_plays']) ==
                ('complete', repeat, repeat == 0, None if repeat == 0 else (repeat or 0) + 1), fact)
        for index, pixels in enumerate(expected[:count]):
            frame(worker, width, height, pixels, (30, 70, 110)[index % 3])
        if count == len(expected):
            for _ in range(4):
                outcome(worker, 'frame', 'end')


def interlaced_case(worker):
    width, height = 3, 11
    image = patch(0, 0, width, height)
    rows = [row for start, step in ((0, 8), (4, 8), (2, 4), (1, 2))
            for row in range(start, height, step)]
    image['indices'] = [y % 4 for y in range(height) for _ in range(width)]
    ordered = dict(image, indices=[index for row in rows
                                   for index in image['indices'][row * width:(row + 1) * width]])
    data = bytearray(encode(width, height, [ordered]))
    descriptor = 13 + 12 + 8
    require(data[descriptor] == 0x2c, 'fixture descriptor')
    data[descriptor + 9] |= 0x40
    verify_case(worker, width, height, [image], None, bytes(data))


def transparent_canvas(worker):
    first = dict(patch(0, 0, 2, 1, disposal=2, transparent=0), indices=[1, 0])
    next_frame = dict(patch(1, 0, 1, 1, transparent=0), indices=[2])
    verify_case(worker, 2, 1, [first, next_frame], None, expected=[
        bytes([221, 43, 79, 255, 0, 0, 0, 0]), bytes([0, 0, 0, 0, 47, 193, 101, 255])])


def rejected(worker):
    valid = encode(2, 2, [patch(0, 0, 2, 2)])
    for truncated in (valid[:8], valid[:-4], valid[:-1]):
        outcome(worker, 'load', 'error', truncated)
        outcome(worker, 'frame', 'error')
        outcome(worker, 'restart', 'error')
    outcome(worker, 'load', 'loaded', encode(2, 2, [patch(1, 0, 2, 2)]))
    outcome(worker, 'frame', 'error')
    outcome(worker, 'frame', 'error')
    outcome(worker, 'restart', 'loaded')
    outcome(worker, 'frame', 'error')
    verify_case(worker, 2, 2, [patch(0, 0, 2, 2)], None)


def retention(worker):
    width, height = 192, 128
    base = patch(0, 0, width, height)
    frames = [base] + [patch(i % 32, i % 32, 128, 64, disposal=3, local=True, seed=i)
                       for i in range(127)]
    data = encode(width, height, frames)
    pixels = list(reference(width, height, frames))
    outcome(worker, 'load', 'loaded', data)
    samples = []
    for cycle in range(8):
        if cycle:
            outcome(worker, 'restart', 'loaded')
        for i, expected in enumerate(pixels):
            frame(worker, width, height, expected, (30, 70, 110)[i % 3])
            if i % 16 == 15:
                samples.append(worker.sample())
        outcome(worker, 'frame', 'end')
    analysis = analyze(samples, 64)
    require(analysis['status'] == 'passed', analysis)
    return dict(analysis=analysis, samples=samples)


def cancel(worker):
    outcome(worker, 'load', 'loaded', encode(32, 32, [patch(0, 0, 32, 32)]))
    event = threading.Event()

    def wait_for_codec():
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            if b'giflib-row-read\n' in os.pread(worker.stderr.fileno(), 65536, 0):
                event.set()
                return
            time.sleep(.005)

    controller = threading.Thread(target=wait_for_codec)
    controller.start()
    try:
        worker.request('frame', cancel_event=event)
    except RequestCancelled:
        require(event.is_set() and worker.scope_empty and worker.process.poll() is not None,
                'active decoder scope cleanup was not verified')
    else:
        raise AssertionError('active decode returned after cancellation')
    finally:
        controller.join()
    return dict(decoder_read_callback_reached=True, cleanup=worker.cleanup)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('comparison_build', type=Path, help='Existing native Qt/Glycin comparison build')
    parser.add_argument('worker', type=Path, help='Native worker built with COMPARISON_GIFLIB=ON')
    parser.add_argument('output', type=Path, help='New evidence directory')
    args = parser.parse_args()
    build, binary, root = (path.resolve() for path in (args.comparison_build, args.worker, args.output))
    root.mkdir()
    bundle = prepare(build, root / 'runtime', [(binary, 'qt')])
    library, = [path for path in dependencies([binary]) if path.name.startswith('libgif.so')]
    report = dict(library=str(library.resolve()), library_sha256=digest(library),
                  package=subprocess.check_output(['pacman', '-Qo', str(library.resolve())], text=True).strip(),
                  worker_sha256=digest(binary), cases={})
    scenarios = [(name, lambda worker, w=w, h=h, fs=fs, repeat=repeat: verify_case(worker, w, h, fs, repeat))
                 for name, backend, w, h, fs, repeat, _ in cases() if backend == 'qt']
    scenarios += [(name, lambda worker, fs=fs: verify_case(worker, 12, 8, fs, None))
                  for name, fs in fixtures().items()]
    scenarios += [('interlace', interlaced_case), ('transparent-canvas', transparent_canvas),
                  ('invalid-input', rejected), ('retention', retention), ('active-cancellation', cancel)]
    for name, scenario in scenarios:
        record = report['cases'][name] = {}
        worker = None
        try:
            worker = Worker(binary, runtime_bundle=bundle,
                            arguments=['--pause-in-read'] if scenario == cancel else ())
            record['evidence'] = scenario(worker)
            record['status'] = 'passed'
        except Exception as error:
            record.update(status='failed', error=repr(error))
        finally:
            if worker:
                try:
                    record['stderr'] = worker.close()
                    record['scope_empty'] = worker.scope_empty
                    require(worker.scope_empty, 'scope cleanup was not verified')
                except Exception as error:
                    record.update(status='failed', cleanup_error=repr(error))
            (root / 'results.json').write_text(json.dumps(report, indent=2) + '\n')
        print(name, record['status'], record.get('error', ''), flush=True)
    return 0 if all(record['status'] == 'passed' for record in report['cases'].values()) else 1


if __name__ == '__main__':
    raise SystemExit(main())
