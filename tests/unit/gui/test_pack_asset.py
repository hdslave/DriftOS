#!/usr/bin/env python3
"""tools/gen/pack_asset.py: what it packs, and that the packed files of this build hold their sources."""
import os
import random
import struct
import sys
import unittest
import zlib
from pathlib import Path

ROOT = Path(os.environ.get("APP_SOURCE_DIR", Path(__file__).resolve().parents[3]))
sys.path.insert(0, str(ROOT / "tools" / "gen"))
from pack_asset import packed  # noqa: E402


def unpacked(data, picture=False):
    length, = struct.unpack_from("<I", data)
    raw = bytearray(zlib.decompress(data[4:]))
    assert len(raw) == length
    if picture:
        for i in range(4, len(raw)):
            raw[i] = (raw[i] + raw[i - 4]) & 255
    return bytes(raw)


class PackAsset(unittest.TestCase):
    def test_round_trip(self):
        rng = random.Random(1)
        for size in (4, 8, 4000):
            raw = bytes(rng.randrange(256) for _ in range(size))
            self.assertEqual(unpacked(packed(raw)), raw)
            self.assertEqual(unpacked(packed(raw, picture=True), picture=True), raw)

    def test_a_picture_is_whole_pixels(self):
        with self.assertRaises(SystemExit):
            packed(b"12345", picture=True)

    def test_this_build(self):
        made = Path(os.environ.get("APP_BINARY_DIR", "/nonexistent")) / "generated" / "gui"
        if not (made / "driftos-flare.pack").exists():
            self.skipTest("no build")
        for name in ("driftos-flare", "cloud-pop"):
            source = (made / f"{name}.argb").read_bytes()
            self.assertEqual(len(source), 800 * 480 * 4)
            self.assertEqual(unpacked((made / f"{name}.pack").read_bytes(), picture=True), source)
        atlas = made / "atlas-0.625.pack"  # the unit's build only
        if atlas.exists():
            self.assertEqual(unpacked(atlas.read_bytes()), (ROOT / "resources/atlas/atlas-inter-4.1-0.625.bin").read_bytes())


if __name__ == "__main__":
    unittest.main()
