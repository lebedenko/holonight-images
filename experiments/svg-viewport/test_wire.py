#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the experimental helper's request checks before reading payloads."""
import argparse
import json
import struct
import subprocess
from pathlib import Path


def exchange(helper, record, payload=b""):
    control = json.dumps(record).encode()
    packet = struct.pack(">I", len(control)) + control + payload
    return subprocess.run([helper], input=packet, capture_output=True, timeout=5)


def main(helper):
    svg = b'<svg xmlns="http://www.w3.org/2000/svg" width="1" height="1"><rect width="1" height="1" fill="red"/></svg>'
    valid = dict(version=1, operation=6, svgProtocol=2, bytes=len(svg),
                 input=10 * 1024 * 1024, decoded=16, width=2, height=2,
                 transform=[1, 0, 0, 1, 1, 0])
    good = exchange(helper, valid, svg + b"A")
    assert good.returncode == 0 and good.stdout[:1] == b"R", good
    size, = struct.unpack(">I", good.stdout[1:5])
    reply = json.loads(good.stdout[5:5 + size])
    assert (reply["width"], reply["height"], reply["bytes"], reply["outcome"]) == (2, 2, 16, 0), reply
    assert good.stdout[5 + size:] == bytes.fromhex("00000000 ff0000ff 00000000 00000000")
    for invalid in (
        dict(width=0), dict(height=16385), dict(width=16384, height=16384, decoded=256 * 1024 * 1024),
        dict(decoded=15), dict(decoded=256 * 1024 * 1024 + 1), dict(bytes=10 * 1024 * 1024 + 1),
        dict(input=10 * 1024 * 1024 + 1), dict(transform=[1, 0, 0, 0, 0, 0]),
        dict(transform=[1, 0, 0, 1, "0", 0]), dict(transform=[1, 0, 0, 1, 1048577, 0]),
        dict(transform=[1, 0, 0, 1, 0, 0, 0]),
    ):
        bad = exchange(helper, valid | invalid, svg + b"A")
        assert bad.returncode == 74 and bad.stdout == b"R", (invalid, bad)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("helper", type=Path)
    main(parser.parse_args().helper.resolve())
