#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the production helper protocol with deterministic GIF89a streams."""
import json
import struct
import subprocess
import sys

GLOBAL = bytes.fromhex('000000 ff0000 00ff00 0000ff')
LOCAL = bytes.fromhex('ffff00 00ffff ff00ff ffffff')
BLACK, RED, GREEN, BLUE = (GLOBAL[i:i + 3] + b'\xff' for i in range(0, 12, 3))
CYAN = LOCAL[3:6] + b'\xff'
CLEAR = bytes(4)


def image(x, y, width, height, indices, *, disposal=1, delay=0, transparent=None, local=False, interlace=False):
    flags = (0x81 if local else 0) | (0x40 if interlace else 0)
    gce = b'\x21\xf9\x04' + struct.pack('<BHB', disposal * 4 + (transparent is not None), delay, transparent or 0)
    desc = b'\x2c' + struct.pack('<HHHHB', x, y, width, height, flags)
    # Clear before each literal, keeping all LZW codes three bits wide.
    codes = [code for index in indices for code in (4, index)] + [5]
    packed = sum(code << (3 * i) for i, code in enumerate(codes)).to_bytes((3 * len(codes) + 7) // 8, 'little')
    return gce + b'\0' + desc + (LOCAL if local else b'') + b'\x02' + bytes([len(packed)]) + packed + b'\0'


def gif(width, height, frames, loop=None):
    extension = b'' if loop is None else b'\x21\xff\x0bNETSCAPE2.0\x03\x01' + struct.pack('<H', loop) + b'\0'
    return b'GIF89a' + struct.pack('<HHBBB', width, height, 0x81, 0, 0) + GLOBAL + extension + b''.join(frames) + b';'


def serve(helper, source, commands, **limits):
    frames = []
    with subprocess.Popen([helper, '--gif'], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as worker:
        def read():
            length, = struct.unpack('>I', worker.stdout.read(4))
            assert 0 < length <= 65536
            return json.loads(worker.stdout.read(length))

        assert worker.stdout.read(1) == b'R'
        assert read() == {'gifProtocol': 1, 'command': 'ready'}
        for sequence, command in enumerate(['open', *commands]):
            record = dict(gifProtocol=1, sequence=sequence, command=command)
            payload = b''
            if command == 'open':
                payload = source
                record.update(dict(bytes=len(source), pixels=64, extent=8, decoded=256) | limits)
            encoded = json.dumps(record).encode()
            worker.stdin.write(struct.pack('>I', len(encoded)) + encoded + payload)
            worker.stdin.flush()
            reply = read()
            assert reply.pop('gifProtocol') == 1 and reply.pop('sequence') == sequence
            pixels = worker.stdout.read(reply.pop('bytes'))
            frames.append((reply, pixels))
        worker.stdin.close()
        # EOF closes a persistent helper without another command.
        assert worker.wait(timeout=5) == 74
    return frames


def main(helper):
    frame = lambda pixels, delay=0: ({'outcome': 'frame', 'delay': delay}, pixels)
    end = ({'outcome': 'end'}, b'')
    damaged = ({'outcome': 'damaged'}, b'')
    for local, declaration, overlay in [(True, 2, CYAN), (False, None, RED)]:
        frames = [image(0, 0, 3, 1, [1, 1, 1]), image(1, 0, 1, 1, [1], disposal=2, delay=7, local=local),
                  image(2, 0, 1, 1, [3], delay=65535)]
        source = gif(3, 1, frames, declaration)
        opened = ({'outcome': 'opened', 'width': 3, 'height': 1, 'loop': declaration}, b'')
        first = frame(RED * 3)
        assert serve(helper, source, ['frame', 'restart', 'frame', 'frame', 'frame', 'frame', 'frame', 'restart',
                                      'frame']) == [
            opened, first, opened, first, frame(RED + overlay + RED, 70),
            frame(RED + BLACK + BLUE, 655350), end, end, opened, first]

    frames = [image(0, 0, 1, 5, [1, 3, 2, 0, 1], transparent=0, interlace=True)]
    source = gif(1, 5, frames, 0)
    assert serve(helper, source, ['frame']) == [
        ({'outcome': 'opened', 'width': 1, 'height': 5, 'loop': 0}, b''), frame(RED + CLEAR + GREEN + RED + BLUE)]

    frames = [image(0, 0, 3, 1, [1, 1, 1]), image(0, 0, 2, 1, [2, 2], disposal=3),
              image(1, 0, 2, 1, [3, 3], disposal=3), image(2, 0, 1, 1, [2])]
    assert serve(helper, gif(3, 1, frames), ['frame'] * 4)[1:] == [
        frame(RED * 3), frame(GREEN * 2 + RED), frame(RED + BLUE * 2), frame(RED * 2 + GREEN)]
    assert serve(helper, source[:-1], []) == [damaged]
    assert serve(helper, gif(1, 1, [image(1, 0, 1, 1, [1])]), ['frame'])[1:] == [damaged]
    assert serve(helper, source, [], decoded=19) == [({'outcome': 'limit'}, b'')]
    assert serve(helper, source, [], extent=4) == [({'outcome': 'limit'}, b'')]
    assert serve(helper, source, [], pixels=4) == [({'outcome': 'limit'}, b'')]


if __name__ == '__main__':
    main(sys.argv[1])
