#!/usr/bin/env python3
"""Packs a file that the program carries (src/gui/render/Packed.h): its length as a little-endian 32-bit word, then a
zlib stream. Every start reads the whole program from the stick, so what is built in should be short.

    tools/gen/pack_asset.py IN OUT [--picture]

--picture: IN is 32-bit pixels (gen_image.py). Each byte but the first four is stored as its difference from the same
channel of the pixel before it, which packs smaller.
Called by src/gui/CMakeLists.txt. Plain Python.
"""
import argparse
import struct
import sys
import zlib
from pathlib import Path


def packed(raw, picture=False):
    data = bytes(raw)
    if picture:
        if len(data) % 4:
            sys.exit(f"{len(data)} bytes are no 32-bit pixels")
        data = data[:4] + bytes((a - b) & 255 for a, b in zip(data[4:], data))
    return struct.pack("<I", len(raw)) + zlib.compress(data, 9)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("source")
    ap.add_argument("out")
    ap.add_argument("--picture", action="store_true")
    a = ap.parse_args()
    raw = Path(a.source).read_bytes()
    data = packed(raw, a.picture)
    out = Path(a.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(data)
    print(f"packed: {Path(a.source).name} {len(raw)} -> {len(data)} bytes")


if __name__ == "__main__":
    main()
