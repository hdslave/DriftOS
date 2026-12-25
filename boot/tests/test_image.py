#!/usr/bin/env python3
"""boot/encrypt.py: the cipher against the example of FIPS 197, and the shape of the file."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import encrypt


class Image(unittest.TestCase):
    def test_fips_197_c3(self):
        out = encrypt.block(int("00112233445566778899aabbccddeeff", 16), encrypt.expand(bytes(range(32))))
        self.assertEqual(f"{out:032x}", "8ea2b7ca516745bfeafc49904b496089")

    def test_each_sector_starts_anew_with_its_number(self):
        words = encrypt.expand(b"k" * 31 + b"\0")
        data = encrypt.encrypt(b"a" * 1000, b"k" * 40)  # 31 bytes of a key count
        self.assertEqual(len(data), 1024)
        first = int.from_bytes(b"a" * 16, "big")
        for sector in (0, 1):
            start = int.from_bytes(bytes([sector]) + bytes(15), "big")
            self.assertEqual(data[sector * 512:][:16], encrypt.block(first ^ start, words).to_bytes(16, "big"))


if __name__ == "__main__":
    unittest.main()
