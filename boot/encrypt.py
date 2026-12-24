#!/usr/bin/env python3
"""Makes boot/autoexec.bin, the file that the SP-16 starts from the stick.

    python3 boot/encrypt.py launcher.iso KEYFILE

launcher.iso is made by GitHub for each change (the "launcher" file of the stick job) or by `boot/build.sh iso`. The
unit only starts an image that is encrypted with its own key, which is not in this repository and never may be. Run this
where your key file is; Python 3 is all it needs.

The format, as FreeSP16 documents it: AES-256-CBC, each 512-byte sector on its own, its number (little-endian) followed
by zeros as the start vector. The key is the first line of the key file, at most 31 bytes, filled up with zeros to 32.
"""
import hashlib
import sys
from pathlib import Path

SECTOR = 512


def tables():
    """The AES S-box and its MixColumns products (FIPS 197)."""
    box = [0] * 256
    p = q = 1
    while True:
        p = p ^ (p << 1 & 0xFF) ^ (0x1B if p & 0x80 else 0)
        q ^= q << 1
        q ^= q << 2
        q ^= q << 4
        q &= 0xFF
        if q & 0x80:
            q ^= 0x09
        x = q ^ (q << 1 | q >> 7) ^ (q << 2 | q >> 6) ^ (q << 3 | q >> 5) ^ (q << 4 | q >> 4)
        box[p] = (x ^ 0x63) & 0xFF
        if p == 1:
            break
    box[0] = 0x63
    double = [(b << 1) ^ (0x11B if b & 0x80 else 0) for b in range(256)]
    first = [double[s] << 24 | s << 16 | s << 8 | (double[s] ^ s) for s in box]
    return box, [[(w >> 8 * n | w << 32 - 8 * n) & 0xFFFFFFFF for w in first] for n in range(4)]


BOX, MIX = tables()


def expand(key):
    """The 60 words of an AES-256 key."""
    words = [int.from_bytes(key[i:i + 4], "big") for i in range(0, 32, 4)]
    turn = 1
    for i in range(8, 60):
        w = words[-1]
        if i % 8 == 0:
            w = (w << 8 | w >> 24) & 0xFFFFFFFF
        if i % 4 == 0:
            w = BOX[w >> 24] << 24 | BOX[w >> 16 & 255] << 16 | BOX[w >> 8 & 255] << 8 | BOX[w & 255]
        if i % 8 == 0:
            w ^= turn << 24
            turn <<= 1
        words.append(words[i - 8] ^ w)
    return words


def block(state, words):
    a, b, c, d = (state >> 96 - 32 * i & 0xFFFFFFFF ^ words[i] for i in range(4))
    m0, m1, m2, m3 = MIX
    for r in range(4, 56, 4):
        a, b, c, d = (
            m0[a >> 24] ^ m1[b >> 16 & 255] ^ m2[c >> 8 & 255] ^ m3[d & 255] ^ words[r],
            m0[b >> 24] ^ m1[c >> 16 & 255] ^ m2[d >> 8 & 255] ^ m3[a & 255] ^ words[r + 1],
            m0[c >> 24] ^ m1[d >> 16 & 255] ^ m2[a >> 8 & 255] ^ m3[b & 255] ^ words[r + 2],
            m0[d >> 24] ^ m1[a >> 16 & 255] ^ m2[b >> 8 & 255] ^ m3[c & 255] ^ words[r + 3])
    out = 0
    for i, (w, x, y, z) in enumerate(((a, b, c, d), (b, c, d, a), (c, d, a, b), (d, a, b, c))):
        last = BOX[w >> 24] << 24 | BOX[x >> 16 & 255] << 16 | BOX[y >> 8 & 255] << 8 | BOX[z & 255]
        out = out << 32 | last ^ words[56 + i]
    return out


def encrypt(image, line):
    words = expand(line[:31].ljust(32, b"\0"))
    image += b"\0" * (-len(image) % SECTOR)
    out = bytearray()
    for start in range(0, len(image), SECTOR):
        chain = int.from_bytes((start // SECTOR).to_bytes(4, "little") + bytes(12), "big")
        for at in range(start, start + SECTOR, 16):
            chain = block(int.from_bytes(image[at:at + 16], "big") ^ chain, words)
            out += chain.to_bytes(16, "big")
    return bytes(out)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    image = Path(sys.argv[1]).read_bytes()
    line = Path(sys.argv[2]).read_bytes().split(b"\n", 1)[0].split(b"\0", 1)[0].rstrip(b"\r")
    if image[32768:32774] != b"\x01CD001":
        sys.exit(f"{sys.argv[1]} is no launcher image")
    if not line:
        sys.exit("the key file's first line is empty")
    out = Path(__file__).resolve().with_name("autoexec.bin")
    data = encrypt(image, line)
    out.write_bytes(data)
    # tools/stick-package.py compares these with the launcher's source, so a release never carries an older one.
    at = image.find(b"launcher-id:")
    out.with_name("autoexec.txt").write_text(f"{hashlib.sha256(data).hexdigest()} {image[at + 12:at + 24].decode()}\n")
    print(f"made {out} ({len(data)} bytes)")


if __name__ == "__main__":
    main()
