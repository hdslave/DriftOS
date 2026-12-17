"""Shared drawing helpers for the DriftOS Quest animated SVGs.

Text is outlined from open-licensed fonts so every image renders the same inside <img> on GitHub,
where web fonts are not available to an SVG.

The look follows the DriftOS artwork: clear aqua glass and pool caustics on black, chrome italic titles
and one lime accent.
"""
from __future__ import annotations

import math
import random
import zlib
from pathlib import Path

from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont

HERE = Path(__file__).resolve().parent
FONTS = HERE / ".fonts"  # filled by fetch-fonts.sh; not committed
ROOT = HERE.parents[2]  # the repository root
ICONS = ROOT / "resources" / "icons" / "fx"
OUT = HERE.parent / "img"

# palette ---------------------------------------------------------------------------------------------------------
VOID = "#010709"
INK = "#041419"
PANEL = "#07222b"
LINE = "#17434f"
TEXT = "#e9f7fa"
MUTED = "#8fb3bc"
STOCK = "#8a979c"
AQUA = "#74dcf0"
LIME = "#c5ee22"
MINT = "#3fe0b0"
AZURE = "#5f9cff"
IRIS = "#a892ff"
SKY = "#86c5ff"

# sixteen pad colours for the slice / pad pictures (a sweep from lime through aqua to violet, not the app's exact
# track colours)
PADS16 = [
    "#c5ee22", "#9bea4a", "#5fe58f", "#3fe0b0", "#3ddbd0", "#5fe0f0", "#6fd0fa", "#6bb8ff",
    "#5f9cff", "#6a84ff", "#7f76ff", "#9a78ff", "#b47cff", "#cf82f7", "#e58fe9", "#f2a3d2",
]


class Face:
    def __init__(self, path: Path):
        self.font = TTFont(str(path))
        self.glyphs = self.font.getGlyphSet()
        self.cmap = self.font.getBestCmap()
        self.upm = self.font["head"].unitsPerEm
        self.hmtx = self.font["hmtx"]

    def measure(self, text: str, size: float, spacing: float = 0.0) -> float:
        s = size / self.upm
        w = 0.0
        for ch in text:
            g = self.cmap.get(ord(ch))
            if g is None:
                raise KeyError(f"glyph missing for {ch!r} in {text!r}")
            w += self.hmtx[g][0] * s + spacing
        return w - spacing if text else 0.0

    def d(self, text: str, size: float, x: float, y: float, spacing: float = 0.0, anchor: str = "start") -> str:
        s = size / self.upm
        w = self.measure(text, size, spacing)
        if anchor == "middle":
            x -= w / 2
        elif anchor == "end":
            x -= w
        out = []
        cx = x
        for ch in text:
            g = self.cmap[ord(ch)]
            pen = SVGPathPen(self.glyphs, ntos=lambda v: f"{v:.1f}".rstrip("0").rstrip("."))
            self.glyphs[g].draw(TransformPen(pen, (s, 0, 0, -s, cx, y)))
            cmds = pen.getCommands()
            if cmds:
                out.append(cmds)
            cx += self.hmtx[g][0] * s + spacing
        return "".join(out)


def _face(file: str) -> Face:
    path = FONTS / file
    if not path.exists():
        raise SystemExit(f"{path} is missing: run docs/quest/tools/fetch-fonts.sh first")
    return Face(path)


class Tracked:
    """A face set in capitals, a little larger and letter-spaced: the small labels."""

    def __init__(self, face: Face, scale: float = 1.1, track: float = 0.07):
        self.face, self.scale, self.track = face, scale, track

    def measure(self, text: str, size: float, spacing: float = 0.0) -> float:
        return self.face.measure(text.upper(), size * self.scale, spacing + size * self.track)

    def d(self, text: str, size: float, x: float, y: float, spacing: float = 0.0, anchor: str = "start") -> str:
        return self.face.d(text.upper(), size * self.scale, x, y, spacing + size * self.track, anchor)


DISPLAY = _face("michroma-latin-400-normal.woff")
TITLE = _face("dm-serif-display-latin-400-italic.woff")
BODY = _face("titillium-web-latin-600-normal.woff")
BODY_R = _face("titillium-web-latin-400-normal.woff")
LABEL = Tracked(BODY)


def text(face: Face, s: str, size: float, x: float, y: float, fill: str = TEXT, anchor: str = "start",
         spacing: float = 0.0, cls: str = "", extra: str = "") -> str:
    c = f' class="{cls}"' if cls else ""
    return f'<path{c} fill="{fill}" d="{face.d(s, size, x, y, spacing, anchor)}"{extra}/>'


def n(v: float) -> str:
    return f"{v:.2f}".rstrip("0").rstrip(".")


def kf(name: str, stops, prop: str = "opacity") -> str:
    """CSS keyframes from (percent, value) pairs."""
    return "@keyframes " + name + "{" + "".join(f"{n(p)}%{{{prop}:{v}}}" for p, v in stops) + "}"


def star(x: float, y: float, r: float, cls: str = "tw", fill: str = "#ffffff", delay: float = 0.0) -> str:
    """A four-point sparkle."""
    k = r * 0.16
    d = (f"M{n(x)} {n(y - r)}Q{n(x + k)} {n(y - k)} {n(x + r)} {n(y)}Q{n(x + k)} {n(y + k)} {n(x)} {n(y + r)}"
         f"Q{n(x - k)} {n(y + k)} {n(x - r)} {n(y)}Q{n(x - k)} {n(y - k)} {n(x)} {n(y - r)}Z")
    st = f' style="animation-delay:{n(delay)}s"' if delay else ""
    return f'<path class="{cls}" fill="{fill}" d="{d}"{st}/>'


def _clip(poly, mx: float, my: float, nx: float, ny: float):
    """The part of a polygon on the near side of the line through (mx, my) with normal (nx, ny)."""
    out = []
    for i, (ax, ay) in enumerate(poly):
        bx, by = poly[(i + 1) % len(poly)]
        da = (ax - mx) * nx + (ay - my) * ny
        db = (bx - mx) * nx + (by - my) * ny
        if da <= 0:
            out.append((ax, ay))
        if (da < 0 < db) or (db < 0 < da):
            t = da / (da - db)
            out.append((ax + (bx - ax) * t, ay + (by - ay) * t))
    return out


def caustic_web(w: float, h: float, count: int, seed: int, gap: float = 0.05) -> str:
    """Pool caustics as one even-odd path: the bright web left between the rounded cells around scattered points.

    The points keep a minimum distance and wrap at the edges, so the cells differ in size and the result repeats
    as a tile.
    """
    rnd = random.Random(seed)
    pitch = math.sqrt(w * h / count)
    sites = []
    while len(sites) < count:
        x, y = rnd.uniform(0, w), rnd.uniform(0, h)
        if all(min(abs(x - sx), w - abs(x - sx)) ** 2 + min(abs(y - sy), h - abs(y - sy)) ** 2 > (pitch * .6) ** 2 for sx, sy in sites):
            sites.append((x, y))
    tiled = [(x + dx * w, y + dy * h) for dx in (-1, 0, 1) for dy in (-1, 0, 1) for x, y in sites]
    f = lambda v: f"{v:.1f}".rstrip("0").rstrip(".")
    d = f"M0 0H{f(w)}V{f(h)}H0Z"
    r = pitch * 2.4
    for px, py in sites:
        poly = [(px - r, py - r), (px + r, py - r), (px + r, py + r), (px - r, py + r)]
        for qx, qy in tiled:
            if (qx, qy) != (px, py) and abs(qx - px) < 2 * r and abs(qy - py) < 2 * r:
                poly = _clip(poly, (px + qx) / 2, (py + qy) / 2, qx - px, qy - py)
        k = 1 - gap * rnd.uniform(.3, 1.7)
        cx, cy = sum(x for x, _ in poly) / len(poly), sum(y for _, y in poly) / len(poly)
        poly = [(cx + (x - cx) * k, cy + (y - cy) * k) for x, y in poly]
        for dx in (-w, 0, w):
            for dy in (-h, 0, h):
                q = [(x + dx, y + dy) for x, y in poly]
                if max(x for x, _ in q) <= 0 or min(x for x, _ in q) >= w or max(y for _, y in q) <= 0 or min(y for _, y in q) >= h:
                    continue
                mid = [((q[i][0] + q[(i + 1) % len(q)][0]) / 2, (q[i][1] + q[(i + 1) % len(q)][1]) / 2) for i in range(len(q))]
                d += f"M{f(mid[-1][0])} {f(mid[-1][1])}" + "".join(
                    f"Q{f(q[i][0])} {f(q[i][1])} {f(mid[i][0])} {f(mid[i][1])}" for i in range(len(q))) + "Z"
    return d


CAUSTIC = caustic_web(300, 300, 22, 16, .045)
# The frame lays this tile down twice, at two scales, and slides each layer by exactly one tile so the loop has no seam.
_CA, _CB = (1.5, .85), (2.1, 1.2)
_ROT = math.radians(-14)


def _tile_step(scale: tuple[float, float], along: str) -> str:
    """One whole tile of a rotated, scaled caustic pattern, as a CSS translate."""
    x, y = (300 * scale[0], 0) if along == "x" else (0, 300 * scale[1])
    return f"translate({n(x * math.cos(_ROT) - y * math.sin(_ROT))}px,{n(x * math.sin(_ROT) + y * math.cos(_ROT))}px)"

DEFS = f"""
<linearGradient id="liquid" x1="0" y1="0" x2="1" y2="1">
  <stop offset="0" stop-color="#b6f4ff"/><stop offset=".34" stop-color="{AQUA}"/><stop offset=".68" stop-color="{MINT}"/>
  <stop offset="1" stop-color="{LIME}"/>
</linearGradient>
<linearGradient id="liquidH" x1="0" y1="0" x2="1" y2="0">
  <stop offset="0" stop-color="#b6f4ff"/><stop offset=".36" stop-color="{AQUA}"/><stop offset=".7" stop-color="{MINT}"/>
  <stop offset="1" stop-color="{LIME}"/>
</linearGradient>
<linearGradient id="chrome" x1="0" y1="0" x2="0" y2="1">
  <stop offset="0" stop-color="#ffffff"/><stop offset=".34" stop-color="#f6fdff"/><stop offset=".54" stop-color="#bcdbe4"/>
  <stop offset=".62" stop-color="#f4fcff"/><stop offset="1" stop-color="#d6ecf2"/>
</linearGradient>
<linearGradient id="panel" x1="0" y1="0" x2="0" y2="1">
  <stop offset="0" stop-color="#082732"/><stop offset="1" stop-color="#03141a"/>
</linearGradient>
<linearGradient id="gloss" x1="0" y1="0" x2="0" y2="1">
  <stop offset="0" stop-color="#ffffff" stop-opacity=".34"/><stop offset=".5" stop-color="#ffffff" stop-opacity=".05"/>
  <stop offset="1" stop-color="#ffffff" stop-opacity="0"/>
</linearGradient>
<radialGradient id="glow" cx=".8" cy=".6" r=".8">
  <stop offset="0" stop-color="#0f5c78" stop-opacity=".8"/><stop offset=".5" stop-color="#07303f" stop-opacity=".5"/>
  <stop offset="1" stop-color="{VOID}" stop-opacity="0"/>
</radialGradient>
<linearGradient id="sheet" x1="0" y1="0" x2="1" y2="1">
  <stop offset="0" stop-color="{AQUA}" stop-opacity=".2"/><stop offset=".55" stop-color="#1b8fb0" stop-opacity=".1"/>
  <stop offset="1" stop-color="{AQUA}" stop-opacity=".03"/>
</linearGradient>
<linearGradient id="rim" x1="0" y1="0" x2="1" y2="0">
  <stop offset="0" stop-color="#ffffff" stop-opacity="0"/><stop offset=".3" stop-color="#dffaff"/>
  <stop offset=".7" stop-color="{AQUA}" stop-opacity=".7"/><stop offset="1" stop-color="{AQUA}" stop-opacity="0"/>
</linearGradient>
<path id="web" fill-rule="evenodd" d="{CAUSTIC}"/>
<pattern id="caustic" width="300" height="300" patternUnits="userSpaceOnUse" patternTransform="rotate(-14) scale({_CA[0]} {_CA[1]})">
  <use href="#web" fill="#c9f7ff"/>
</pattern>
<pattern id="caustic2" width="300" height="300" patternUnits="userSpaceOnUse" patternTransform="rotate(-14) scale({_CB[0]} {_CB[1]}) translate(70 40)">
  <use href="#web" fill="#e3fbff"/>
</pattern>
"""

BASE_CSS = """
.tw{animation:tw 3.2s ease-in-out infinite;transform-box:fill-box;transform-origin:center}
@keyframes tw{0%,100%{opacity:.25;transform:scale(.6) rotate(0deg)}50%{opacity:1;transform:scale(1) rotate(45deg)}}
.blink{animation:blink 1.2s steps(1,end) infinite}
@keyframes blink{0%,60%{opacity:1}61%,100%{opacity:.15}}
.ca{animation:ca 54s linear infinite reverse}
@keyframes ca{to{transform:CA_STEP}}
.cb{animation:cb 80s linear infinite}
@keyframes cb{to{transform:CB_STEP}}
.gl{stroke-dasharray:130 870;stroke-dashoffset:130;animation:gl 14s linear infinite}
@keyframes gl{0%{stroke-dashoffset:130}75%,100%{stroke-dashoffset:-1000}}
@media (prefers-reduced-motion:reduce){*{animation:none!important}}
""".replace("CA_STEP", _tile_step(_CA, "x")).replace("CB_STEP", _tile_step(_CB, "y"))


def frame(w: int, h: int, chapter: str, title: str, caption: str, body: str, css: str = "", defs: str = "",
          desc: str = "", tag_right: str = "DRIFTOS QUEST") -> str:
    """The shared card: black water, one sheet of clear glass with caustics, a liquid hairline, a chrome title."""
    tag_w = LABEL.measure(chapter, 13, 1) + 26
    cap = text(BODY_R, caption, 17, 44, h - 30, MUTED) if caption else ""
    right = text(LABEL, tag_right, 10, w - 44, 47, MUTED, "end", 1.6)
    # the glass sheet: an arc that enters top left and leaves bottom right, as in the DriftOS artwork
    top = f"M-30 {n(h * .16)}C{n(w * .16)} {n(h * .66)} {n(w * .56)} {n(h * .98)} {w + 30} {n(h * .62)}"
    sheet = top + f"V{n(h * .9)}C{n(w * .58)} {n(h * 1.22)} {n(w * .1)} {n(h * .9)} -30 {n(h * .42)}Z"
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" role="img" aria-labelledby="t d">
<title id="t">{title}</title>
<desc id="d">{desc or caption}</desc>
<defs>{DEFS}{defs}
<clipPath id="card"><rect x="1" y="1" width="{w - 2}" height="{h - 2}" rx="26"/></clipPath>
<linearGradient id="poolfade" gradientUnits="userSpaceOnUse" x1="{n(w * .2)}" y1="0" x2="{w}" y2="{h}">
  <stop offset="0" stop-color="#fff" stop-opacity="0"/><stop offset="1" stop-color="#fff"/>
</linearGradient>
<mask id="pool" mask-type="alpha" style="mask-type:alpha" maskUnits="userSpaceOnUse" x="0" y="0" width="{w}" height="{h}"><rect width="{w}" height="{h}" fill="url(#poolfade)"/></mask>
<clipPath id="inglass"><path d="{sheet}"/></clipPath>
</defs>
<style>{BASE_CSS}{css}</style>
<g clip-path="url(#card)">
<rect width="{w}" height="{h}" fill="{VOID}"/>
<rect width="{w}" height="{h}" fill="url(#glow)"/>
<path d="{sheet}" fill="url(#sheet)"/>
<g mask="url(#pool)"><g clip-path="url(#inglass)">
<g class="ca"><rect x="-700" y="-400" width="{w + 1400}" height="{h + 800}" fill="url(#caustic)" opacity=".15"/></g>
<g class="cb"><rect x="-700" y="-400" width="{w + 1400}" height="{h + 800}" fill="url(#caustic2)" opacity=".1"/></g>
</g></g>
<path d="{top}" fill="none" stroke="url(#rim)" stroke-opacity=".035" stroke-width="16"/>
<path d="{top}" fill="none" stroke="url(#rim)" stroke-opacity=".09" stroke-width="1.6"/>
<g class="gl" fill="none" stroke="#dffaff" stroke-linecap="round"><path d="{top}" pathLength="1000" stroke-opacity=".07" stroke-width="9"/><path d="{top}" pathLength="1000" stroke-opacity=".26" stroke-width="1.3"/></g>
</g>
<rect x="1" y="1" width="{w - 2}" height="{h - 2}" rx="26" fill="none" stroke="url(#liquid)" stroke-opacity=".75" stroke-width="1.5"/>
<rect x="44" y="30" width="{n(tag_w)}" height="26" rx="13" fill="{INK}" stroke="{LIME}" stroke-opacity=".7" stroke-width="1"/>
{text(LABEL, chapter, 13, 57, 47.8, LIME, spacing=1)}
{text(TITLE, title, 27, 44 + tag_w + 16, 52.5, "url(#chrome)", spacing=.7)}
{right}
{body}
{cap}
</svg>
"""


def pill(x: float, y: float, w: float, h: float, label: str, fill: str = INK, stroke: str = "url(#liquidH)",
         color: str = TEXT, size: float = 12, face=LABEL, cls: str = "") -> str:
    c = f' class="{cls}"' if cls else ""
    return (f'<g{c}><rect x="{n(x)}" y="{n(y)}" width="{n(w)}" height="{n(h)}" rx="{n(h / 2)}" fill="{fill}" stroke="{stroke}" stroke-width="1"/>'
            f'{text(face, label, size, x + w / 2, y + h / 2 + size * .36, color, "middle", 1)}</g>')


def glass(x: float, y: float, w: float, h: float, r: float = 14, stroke: str = LINE, fill: str = "url(#panel)",
          cls: str = "", extra: str = "") -> str:
    c = f' class="{cls}"' if cls else ""
    return (f'<g{c}{extra}><rect x="{n(x)}" y="{n(y)}" width="{n(w)}" height="{n(h)}" rx="{n(r)}" fill="{fill}" stroke="{stroke}" stroke-width="1.2"/>'
            f'<rect x="{n(x + 2)}" y="{n(y + 2)}" width="{n(w - 4)}" height="{n(h * .5)}" rx="{n(max(r - 2, 2))}" fill="url(#gloss)" opacity=".35"/></g>')


def wave_points(count: int, seed: int, x0: float, x1: float, mid: float, amp: float) -> str:
    """A mirrored pseudo-waveform polygon (peaks only: an illustration, not a real recording)."""
    rnd = random.Random(seed)
    top, bot = [], []
    for i in range(count + 1):
        t = i / count
        env = 0.25 + 0.75 * abs(math.sin(t * math.pi * 8)) ** 1.8
        v = amp * env * rnd.uniform(0.35, 1.0)
        x = x0 + (x1 - x0) * t
        top.append(f"{n(x)} {n(mid - v)}")
        bot.append(f"{n(x)} {n(mid + v * rnd.uniform(.7, 1))}")
    return "M" + "L".join(top) + "L" + "L".join(reversed(bot)) + "Z"


def write(name: str, svg: str, outdir: Path = OUT) -> None:
    outdir.mkdir(parents=True, exist_ok=True)
    (outdir / name).write_text(svg, encoding="utf-8")
    print(f"{name}: {len(svg) / 1024:.1f} KB")
