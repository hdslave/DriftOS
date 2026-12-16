#!/usr/bin/env python3
"""Converts a PNG into the raw pixels a DrawList image draws: little-endian 32-bit words 0xAARRGGBB (straight alpha),
rows top to bottom, no header, so the program can carry the file as read-only data (.incbin) and draw it as it is.

    tools/gen/gen_image.py IN.png OUT.argb --size W H

Called by src/gui/CMakeLists.txt for the DRIFTOS backdrop (resources/theme/driftos-flare.png → gui/theme/ThemeArt.cpp).
--size is the size the program expects; another size is an error, not a silent stretch. The PNG decoder is
tools/gen/gen_app_info.py's (plain Python + zlib).
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_app_info import read_png  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("png")
    ap.add_argument("out")
    ap.add_argument("--size", type=int, nargs=2, required=True, metavar=("W", "H"))
    a = ap.parse_args()
    w, h, rgba = read_png(a.png)
    if [w, h] != a.size:
        sys.exit(f"{a.png}: {w} x {h}, the program expects {a.size[0]} x {a.size[1]}")
    words = bytearray(len(rgba))
    words[0::4] = rgba[2::4]  # B
    words[1::4] = rgba[1::4]  # G
    words[2::4] = rgba[0::4]  # R
    words[3::4] = rgba[3::4]  # A
    out = Path(a.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    if not out.exists() or out.read_bytes() != bytes(words):
        out.write_bytes(bytes(words))
    print(f"image: {Path(a.png).name} {w} x {h} -> {out.name}")


if __name__ == "__main__":
    main()
