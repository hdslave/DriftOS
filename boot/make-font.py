#!/usr/bin/env python3
"""Writes src/font.h: the letters the boot launcher draws, as 4-bit coverage. The unit's launcher has no font library.

    boot/make-font.py          needs Pillow with FreeType. The result is checked in, so a build never runs this.

The face is Inter (SIL Open Font License 1.1, resources/fonts/INTER-LICENSE.txt), from the subsets DriftOS uses.
"""
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
FONTS = HERE.parent / "resources" / "fonts"
# In the order of the FONT_ constants in src/boot.h.
FACES = [("Inter-Regular.subset.ttf", 14), ("Inter-Medium.subset.ttf", 17), ("Inter-SemiBold.subset.ttf", 21),
         ("Inter-SemiBold.subset.ttf", 28)]
LETTERS = range(0x20, 0x7F)


def main():
    pixels, glyphs, faces = bytearray(), [], []
    for file, size in FACES:
        font = ImageFont.truetype(str(FONTS / file), size)
        faces.append(-font.getbbox("H", anchor="ls")[1])
        for code in LETTERS:
            left, top, right, bottom = (int(v) for v in font.getbbox(chr(code), anchor="ls"))
            w, h = max(0, right - left), max(0, bottom - top)
            if code == 0x20:
                w = h = 0
            glyphs.append((len(pixels), w, h, left, top, round(font.getlength(chr(code)) * 16)))
            if not w or not h:
                continue
            image = Image.new("L", (w, h), 0)
            ImageDraw.Draw(image).text((-left, -top), chr(code), font=font, fill=255, anchor="ls")
            levels = [(v * 15 + 127) // 255 for v in image.tobytes()]
            levels += [0] * (len(levels) % 2)
            pixels += bytes(a << 4 | b for a, b in zip(levels[::2], levels[1::2]))
    out = ["/* Made by boot/make-font.py from Inter (SIL OFL 1.1, resources/fonts/INTER-LICENSE.txt). Do not edit. */",
           "/* clang-format off */", "static const struct { unsigned at; unsigned char w, h; signed char x, y; short advance; }",
           f"font_glyphs[{len(FACES)}][{len(LETTERS)}] = {{"]
    for f in range(len(FACES)):
        row = glyphs[f * len(LETTERS):(f + 1) * len(LETTERS)]
        out.append("{")
        out += ["".join("{%d,%d,%d,%d,%d,%d}," % g for g in row[i:i + 5]) for i in range(0, len(row), 5)]
        out.append("},")
    out += ["};", f"static const unsigned char font_capitals[{len(FACES)}] = {{{', '.join(map(str, faces))}}};",
            f"static const unsigned char font_pixels[{len(pixels)}] = {{"]
    out += ["".join(f"{b}," for b in pixels[i:i + 32]) for i in range(0, len(pixels), 32)]
    out += ["};", ""]
    (HERE / "src" / "font.h").write_text("\n".join(out), encoding="utf-8")
    print(f"src/font.h: {len(pixels)} bytes of letters")


if __name__ == "__main__":
    main()
