#!/usr/bin/env python3
"""Writes the offline glyph atlases of resources/atlas (gui/render/GlyphAtlas.h) without JUCE.

    tools/gen/gen_atlas.py [--out resources/atlas] [--scale 0.625 --scale 1]

Reads text styles from resources/design/tokens.json, Inter, Nunito, JetBrains Mono and DejaVu symbol subsets from
resources/fonts and the code points in src/gui/render/Charset.h. Writes atlas format 7 with the base, Classic,
NOIR and CLOUD POP styles in the order GlyphAtlas::loadBytes reads.

Rasterisation follows v1's atlas builder: one face per weight (Light ≤ 350, Regular
< 450, Medium < 550, SemiBold), the em at style.size × scale px, the symbol font for code points Inter lacks, unhinted
float advances, font kerning for printable ASCII, tabular digits centred in the widest cell, a 1 px ink margin, shelf
packing tallest first. Glyphs are drawn 8× supersampled by FreeType (Pillow) and box-filtered down, which gives the
plain area coverage of v1's path fill.
"""
import argparse
from functools import cached_property
import json
import math
import re
import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[2]
STYLE_ORDER = ["caption", "label", "body", "body-strong", "title", "value-s", "value", "value-l", "display"]
DIRECT_FIRST, DIRECT_LAST = 0x20, 0x17F
SS = 8  # supersampling factor
GENERATOR = b"gen_atlas.py 5"
KERN_FIRST, KERN_LAST = 0x20, 0x7E
KERN_COUNT = KERN_LAST - KERN_FIRST + 1
KERN_UNITS = 256  # signed adjustments in fractions of an em
# Classic keeps lighter weights and slightly narrower large readouts. Letter spacing is shared across themes.
CLASSIC_STYLES = {
    "caption": {"weight": 400},
    "label": {"weight": 400},
    "value": {"weight": 400, "width": 0.96},
    "value-l": {"weight": 400, "width": 0.96},
    "display": {"weight": 400, "width": 0.96},
}
# NOIR pairs monospaced legends and figures with proportional Inter for words and names.
# Keep Inter for units, punctuation and symbols so readouts fit the same narrow columns.
NOIR_STYLES = {
    "caption": {"face": "mono", "tracking": 0.01},
    "label": {"face": "mono", "tracking": 0.01},
    "title": {"weight": 400, "tracking": 0.012},
    "value-s": {"mono_digits": True},
    "value": {"mono_digits": True, "weight": 400},
    "value-l": {"mono_digits": True, "weight": 400},
    "display": {"mono_digits": True, "weight": 400},
}
# Rounded counters and a little extra weight keep small text clear over the sky.
CLOUD_POP_STYLES = {
    "caption": {"face": "rounded-bold", "tracking": 0.025},
    "label": {"face": "rounded-bold", "tracking": 0.012},
    "body": {"face": "rounded"},
    "body-strong": {"face": "rounded-bold"},
    "title": {"face": "rounded-bold"},
    "value-s": {"face": "rounded-bold"},
    "value": {"face": "rounded-bold"},
    "value-l": {"face": "rounded"},
    "display": {"face": "rounded"},
}
FACES = {"rounded": "Nunito-SemiBold.subset.ttf", "rounded-bold": "Nunito-Bold.subset.ttf",
         "mono": "JetBrainsMono-Regular.subset.ttf", "light": "Inter-Light.subset.ttf",
         "regular": "Inter-Regular.subset.ttf", "medium": "Inter-Medium.subset.ttf",
         "semibold": "Inter-SemiBold.subset.ttf"}
SYMBOLS = "DejaVuSans-Symbols.subset.ttf"


def fnv(data: bytes, h: int = 0xCBF29CE484222325) -> int:
    """FNV-1a over little-endian 64-bit words, byte tail (GlyphAtlas.cpp fnv)."""
    prime, mask = 0x100000001B3, (1 << 64) - 1
    n8 = len(data) // 8 * 8
    for (w,) in struct.iter_unpack("<Q", data[:n8]):
        h = ((h ^ w) * prime) & mask
    for b in data[n8:]:
        h = ((h ^ b) * prime) & mask
    return h


class Face:
    """A TrueType file: its vertical metrics and character map, and Pillow fonts for rendering."""

    def __init__(self, path: Path):
        self.path = path
        self.data = path.read_bytes()
        tables = {}
        (num,) = struct.unpack_from(">H", self.data, 4)
        for i in range(num):
            tag, _, off, length = struct.unpack_from(">4sIII", self.data, 12 + 16 * i)
            tables[tag.decode()] = (off, length)
        (self.upm,) = struct.unpack_from(">H", self.data, tables["head"][0] + 18)
        self.ascender, self.descender = struct.unpack_from(">hh", self.data, tables["hhea"][0] + 4)
        self.cmap = self._cmap(tables["cmap"][0])
        self._fonts = {}

    def _cmap(self, base: int) -> set:
        (n,) = struct.unpack_from(">H", self.data, base + 2)
        subs = [struct.unpack_from(">HHI", self.data, base + 4 + 8 * i) for i in range(n)]
        out = set()
        for _, _, off in subs:
            at = base + off
            (fmt,) = struct.unpack_from(">H", self.data, at)
            if fmt == 4:
                (segX2,) = struct.unpack_from(">H", self.data, at + 6)
                seg = segX2 // 2
                ends = struct.unpack_from(f">{seg}H", self.data, at + 14)
                starts = struct.unpack_from(f">{seg}H", self.data, at + 16 + segX2)
                deltas = struct.unpack_from(f">{seg}h", self.data, at + 16 + 2 * segX2)
                ro_at = at + 16 + 3 * segX2
                ranges = struct.unpack_from(f">{seg}H", self.data, ro_at)
                for k in range(seg):
                    for c in range(starts[k], ends[k] + 1):
                        if c == 0xFFFF:
                            continue
                        if ranges[k] == 0:
                            g = (c + deltas[k]) & 0xFFFF
                        else:
                            ga = ro_at + 2 * k + ranges[k] + 2 * (c - starts[k])
                            (g,) = struct.unpack_from(">H", self.data, ga)
                            g = (g + deltas[k]) & 0xFFFF if g else 0
                        if g:
                            out.add(c)
            elif fmt == 12:
                (groups,) = struct.unpack_from(">I", self.data, at + 12)
                for k in range(groups):
                    s, e, g = struct.unpack_from(">III", self.data, at + 16 + 12 * k)
                    for c in range(s, e + 1):
                        if g + (c - s):
                            out.add(c)
        return out

    def font(self, px: float) -> ImageFont.FreeTypeFont:
        if px not in self._fonts:
            self._fonts[px] = ImageFont.truetype(str(self.path), size=px, layout_engine=ImageFont.Layout.BASIC)
        return self._fonts[px]

    def advance(self, ch: str, px: float) -> float:
        """Unhinted advance: measured at the em size in font units (exact integers), scaled."""
        return self.font(self.upm).getlength(ch) * px / self.upm

    @cached_property
    def kern_pairs(self) -> list:
        """Shape pairs at the em size and keep their advance corrections in em units."""
        font = ImageFont.truetype(str(self.path), size=self.upm, layout_engine=ImageFont.Layout.RAQM)
        ordinary = ["-liga", "-clig", "-calt"]
        plain = [*ordinary, "-kern"]
        pairs = []
        for left in range(KERN_FIRST, KERN_LAST + 1):
            for right in range(KERN_FIRST, KERN_LAST + 1):
                text = chr(left) + chr(right)
                shift = font.getlength(text, features=ordinary) - font.getlength(text, features=plain)
                if shift:
                    index = (left - KERN_FIRST) * KERN_COUNT + right - KERN_FIRST
                    pairs.append((index, shift / self.upm, any(c.isdigit() for c in text)))
        return pairs

    def x_height(self, px: float) -> float:
        _, top, _, _ = self.font(px * SS).getbbox("x", anchor="ls")
        return -top / SS


def rasterise(face: Face, ch: str, px: float, tracking: float, width: float):
    """(image or None, left, top, advance): the glyph's coverage with a 1 px margin, pen at x 0, baseline at y 0."""
    if ch == "\u00ad":  # soft hyphen: no ink, no width (as JUCE lays it out)
        return None, 0.0, 0.0, tracking
    advance = face.advance(ch, px) * width + tracking
    big = face.font(px * SS)
    # Ink bounds from a generous supersampled render (getbbox spans the advance and the line, not the ink).
    em = int(math.ceil(px * SS))
    probe = Image.new("L", (4 * em, 4 * em), 0)
    ImageDraw.Draw(probe).text((em, 2 * em), ch, font=big, fill=255, anchor="ls")
    ink = probe.getbbox()
    if ink is None:
        return None, 0.0, 0.0, advance
    l, t, r, b = ink[0] - em, ink[1] - 2 * em, ink[2] - em, ink[3] - 2 * em
    x0, y0 = math.floor(l * width / SS - 1), math.floor(t / SS - 1)
    x1, y1 = math.ceil(r * width / SS + 1), math.ceil(b / SS + 1)
    w, h = max(1, x1 - x0), max(1, y1 - y0)
    if width != 1.0:
        # Transform at supersampled resolution around the pen origin, then box-filter.
        canvas = probe.transform((w * SS, h * SS), Image.Transform.AFFINE,
                                 (1 / width, 0, em + x0 * SS / width, 0, 1, 2 * em + y0 * SS),
                                 Image.Resampling.BILINEAR)
        return canvas.reduce(SS), float(x0), float(y0), advance
    canvas = Image.new("L", (w * SS, h * SS), 0)
    ImageDraw.Draw(canvas).text((-x0 * SS, -y0 * SS), ch, font=big, fill=255, anchor="ls")
    return canvas.reduce(SS), float(x0), float(y0), advance


def charset():
    src = (ROOT / "src/gui/render/Charset.h").read_text()
    ranges = [(int(a, 16), int(b, 16)) for a, b in
              re.findall(r"\{0x([0-9A-Fa-f]+),\s*0x([0-9A-Fa-f]+)\}", src.split("kRanges[]")[1].split(";")[0])]
    syms = sorted({int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]+)", src.split("kSymbols[]")[1].split(";")[0])})
    return ranges, syms


def face_for_weight(w: int) -> str:
    return "light" if w <= 350 else "regular" if w < 450 else "medium" if w < 550 else "semibold"


def build(scale: float, styles: list, faces: dict, symbols: Face, ranges, syms) -> bytes:
    pending = []  # (style, cp, img, left, top, advance, present)
    metrics, kerning = [], []
    for s, st in enumerate(styles):
        px = st["size"] * scale
        face = faces[st.get("face", face_for_weight(st["weight"]))]
        metrics.append((face.ascender * px / face.upm, -face.descender * px / face.upm, px, face.x_height(px)))
        tracking = st.get("tracking", 0.0) * px
        width = st.get("width", 1.0)
        extended = STYLE_ORDER[s % len(STYLE_ORDER)] not in ("value-l", "display")
        first = len(pending)

        def add(cp):
            source = faces["mono"] if st.get("mono_digits") and ord("0") <= cp <= ord("9") else face
            if cp not in source.cmap and source in (faces["mono"], faces["rounded"], faces["rounded-bold"]):
                source = faces["regular"]
            if cp not in source.cmap:
                source = symbols
            if cp in source.cmap:
                pending.append([s, cp, *rasterise(source, chr(cp), px, tracking, width), True])
            else:
                pending.append([s, cp, None, 0.0, 0.0, 0.0, False])

        for cp in range(DIRECT_FIRST, DIRECT_LAST + 1):
            in_set = any(a <= cp <= b for a, b in ranges) and (extended or not 0x100 <= cp <= 0x17F)
            if in_set:
                add(cp)
        for cp in syms:
            add(cp)
        tabular = "tnum" in st.get("features", "")
        kern = [(index, round(shift * width * KERN_UNITS)) for index, shift, has_digit in face.kern_pairs
                if not (tabular and has_digit)]
        kerning.append([(index, shift) for index, shift in kern if shift])
        if tabular:
            digits = [p for p in pending[first:] if ord("0") <= p[1] <= ord("9")]
            widest = max(p[5] for p in digits)
            for p in digits:
                p[3] += (widest - p[5]) * 0.5
                p[5] = widest

    width = 1024 if scale < 0.8 else 2048
    order = sorted(range(len(pending)), key=lambda i: -(pending[i][2].height if pending[i][2] else 0))
    pos, packed = {}, {}
    pen_x, pen_y, shelf = 1, 1, 0
    for i in order:
        img = pending[i][2]
        if img is None:
            continue
        # Shared glyphs need only one rectangle even when advances or bearings differ.
        key = (img.size, img.tobytes())
        if key in packed:
            pos[i] = packed[key]
            continue
        if pen_x + img.width + 1 > width:
            pen_x, pen_y, shelf = 1, pen_y + shelf + 1, 0
        pos[i] = packed[key] = (pen_x, pen_y)
        pen_x += img.width + 1
        shelf = max(shelf, img.height)
    height = 1
    while height < pen_y + shelf + 1:
        height *= 2
    if height > 8192:
        raise SystemExit("glyphs do not fit 8192 rows")
    atlas = Image.new("L", (width, height), 0)

    n_direct = DIRECT_LAST - DIRECT_FIRST + 1
    direct = [[None] * n_direct for _ in styles]
    sym = [[] for _ in styles]
    for i, (s, cp, img, left, top, adv, present) in enumerate(pending):
        g = (0, 0, 0, 0, 0.0, 0.0, adv)
        if img is not None:
            atlas.paste(img, pos[i])
            g = (pos[i][0], pos[i][1], img.width, img.height, left, top, adv)
        if DIRECT_FIRST <= cp <= DIRECT_LAST:
            if present:
                direct[s][cp - DIRECT_FIRST] = g
        elif present:
            sym[s].append((cp, g))
    for s in range(len(styles)):  # outside the style's set or in no font: '?'
        q = direct[s][ord("?") - DIRECT_FIRST]
        direct[s] = [g if g is not None else q for g in direct[s]]

    key_src = bytearray(GENERATOR) + struct.pack("<f", scale)
    for f in list(faces.values()) + [symbols]:
        key_src += f.data
    key_src += json.dumps(styles, sort_keys=True).encode() + repr((ranges, syms)).encode()

    out = bytearray(b"SXATLAS\0")
    out += struct.pack("<IIQfii", 7, 0x01020304, fnv(bytes(key_src)), scale, width, height)
    for m in metrics:
        out += struct.pack("<4f", *m)
    for s in range(len(styles)):
        for g in direct[s]:
            out += struct.pack("<4H3f", *g)
        out += struct.pack("<I", len(sym[s]))
        for cp, g in sym[s]:
            out += struct.pack("<I4H3f", cp, *g)
        out += struct.pack("<I", len(kerning[s]))
        for index, shift in kerning[s]:
            out += struct.pack("<Hb", index, shift)
    out += atlas.tobytes()
    out += struct.pack("<Q", fnv(bytes(out)))
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=str(ROOT / "resources/atlas"))
    ap.add_argument("--tokens", default=str(ROOT / "resources/design/tokens.json"))
    ap.add_argument("--scale", type=float, action="append")
    a = ap.parse_args()
    tokens = json.loads(Path(a.tokens).read_text())
    styles = [tokens["font"]["style"][k] for k in STYLE_ORDER]
    styles += [{**tokens["font"]["style"][k], **CLASSIC_STYLES.get(k, {})} for k in STYLE_ORDER]
    styles += [{**tokens["font"]["style"][k], **NOIR_STYLES.get(k, {})} for k in STYLE_ORDER]
    styles += [{**tokens["font"]["style"][k], **CLOUD_POP_STYLES[k]} for k in STYLE_ORDER]
    fonts = ROOT / "resources/fonts"
    faces = {k: Face(fonts / v) for k, v in FACES.items()}
    symbols = Face(fonts / SYMBOLS)
    ranges, syms = charset()
    for scale in a.scale or [0.625, 1.0]:
        name = f"atlas-inter-4.1-{scale:.4g}.bin"
        data = build(scale, styles, faces, symbols, ranges, syms)
        (Path(a.out) / name).write_bytes(data)
        print(name, len(data), "bytes")


if __name__ == "__main__":
    main()
