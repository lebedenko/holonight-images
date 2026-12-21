# SPDX-License-Identifier: GPL-3.0-or-later
"""Check helper framing, linked SVG policy and exact RGBA without a host launcher."""
import base64
import json
import struct
import subprocess
import sys
import zlib
from pathlib import Path

MIB = 1024 * 1024


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


def png(size=1, extra=b''):
    header = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) + extra +
            chunk(b'IDAT', zlib.compress(b'\0\xff\x00\x00\xff')) + chunk(b'IEND', b''))


def svg(body):
    return ('<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" '
            'width="1" height="1">' + body + '</svg>').encode()


def image(name, attr='href'):
    return f'<image width="1" height="1" {attr}="{name}"/>'


def run(doc, resources=None, malformed=False, expected="ff0000ff", entries=None, **overrides):
    bound = -1 if resources is None else 1
    if entries is None:
        entries = [dict(name=name, bytes=len(data)) for name, data in (resources or {}).items()]
    record = dict(version=1, svgProtocol=2, svgLinkedResources=1, operation=7 if resources is None else 8,
                  width=bound, height=bound, bytes=len(doc), resources=entries,
                  input=10*MIB, decoded=256*MIB) | overrides
    header = json.dumps(record).encode()
    packet = struct.pack(">I", len(header)) + header + doc + b''.join((resources or {}).values()) + b'A'
    result = subprocess.run([sys.argv[1]], input=packet, capture_output=True, timeout=10)
    if malformed:
        assert result.returncode == 74 and result.stdout == b'R', result
        return
    assert result.returncode == 0 and result.stdout[:1] == b'R', result
    length, = struct.unpack(">I", result.stdout[1:5])
    control = json.loads(result.stdout[5:5+length])
    payload = result.stdout[5+length:]
    assert len(payload) == control['bytes']
    if control['outcome']:
        assert not payload and not control.get('names')
    elif resources is not None:
        assert payload == bytes.fromhex(expected), (control, payload, result.stderr)
    return control


doc = svg(image('a'))
files = {'a': png()}
for attr in ('href', 'xlink:href'):
    assert run(svg(image('a', attr)), files)['outcome'] == 0
assert run(doc, files, operation=9, transform=[1, 0, 0, 1, 0, 0])['outcome'] == 0
embedded = image('data:image/png;base64,' + base64.b64encode(png()).decode())
mixed = svg(embedded + '<use href="#shape"/><path fill="url(#paint)"/>' +
            image('sub/ä') + image('a') + image('sub/ä'))
assert run(mixed)['names'] == ['sub/ä', 'a']
assert run(mixed, files | {'sub/ä': png()})['outcome'] == 0
for bad in ('/a', 'a/../b', '.', 'a//b', 'file:a', 'a%20b', 'a?b', 'a#b', '#a', 'a\\b',
            'a&#10;b', 'https://host', 'data:bad', 'a/', ''):
    assert run(svg(image('a') + image(bad)))['outcome'] != 0, bad
for bad in ('<g xml:base="a"/>', '<style>@import "a"</style>', '<animate attributeName="href"/>',
            '<image href="a" xlink:href="b"/>', image('a/b'), '<use href="a"/>'):
    assert run(svg(image('a') + bad))['outcome'] != 0
for prefix in (b'<!DOCTYPE svg [<!ENTITY x "a">]>', b'<?xml-stylesheet href="a"?>'):
    assert run(prefix + doc)['outcome'] != 0
for bad in ({}, {'b': png()}, files | {'b': png()}, {'a': doc}, {'a': png()[:-1]},
            {'a': png(extra=chunk(b'acTL', bytes(8)))}, {'a': b'GIF89a'}, {'a': b'II*\0'}):
    assert run(doc, bad)['outcome'] != 0
for count, status in ((256, 0), (257, 3)):
    assert run(svg(image('a')*count))['outcome'] == status
    assert run(svg(''.join(image(str(i)) for i in range(count))))['outcome'] == status
for length, status in ((1024, 0), (1025, 3)):
    assert run(svg(image('a'*length)))['outcome'] == status
assert run(doc.ljust(10*MIB))['outcome'] == 0
run(doc.ljust(10*MIB+1), malformed=True)
assert run(doc, files, decoded=3)['outcome'] == 3
assert run(doc, files, decoded=4)['outcome'] == 0
assert run(svg(image('a')*2), {'a': png(8192)})['outcome'] == 3
assert run(svg(image('a')*256), {'a': png(extra=chunk(b'tEXt', bytes(MIB)))})['outcome'] == 3
entry = dict(name='a', bytes=0)
for entries in ([entry, entry], [entry | dict(name='../a')], [entry | dict(bytes=256*MIB)],
                [entry | dict(bytes=-1)], [entry | dict(bytes=5)], [entry, dict(name='a/b', bytes=1)]):
    run(doc, {}, True, entries=entries)
run(doc, files, True, operation=9, transform=[1, 0, 0, 0, 0, 0])

fixtures = Path(sys.argv[2])
for filename, pixel in (("sample.bmp", "ff0000ff"), ("sample.webp", "80000080"), ("sample.png", "80000080"),
                        ("sample.jpg", "7c4333ff")):
    assert run(doc, {"a": (fixtures / filename).read_bytes()}, expected=pixel)["outcome"] == 0
for filename in ("sample.gif", "sample.tif", "animated.webp"):
    assert run(doc, {"a": (fixtures / filename).read_bytes()})["outcome"] != 0
assert run(svg(''.join(image(str(i) + "x"*500) for i in range(200))))['outcome'] == 3

alias = '<image xmlns:y="http://www.w3.org/1999/xlink" y:href="a" width="1" height="1"/>'
assert run(svg(alias), files)['outcome'] == 0
assert run(svg('<title>Title</title><style>image { opacity: 0.5; }</style>' + alias),
           files, expected="7f00007f")['outcome'] == 0
for resources in (None, files):
    rejected = run(svg('<text>Needs a font</text>' + image('a')), resources)
    assert (rejected['outcome'], rejected['reason']) == (1, 7)
