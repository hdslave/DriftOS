#!/usr/bin/env python3
"""The sixteen PAD COLORs' shared palette: src/base/TrackPalette.h.

Every theme shows PAD COLOR n as the same hue: resources/design/tokens.json color.track.n.hue (OKLCH, degrees), the
hue DARK and LIGHT's track tokens and DRIFTOS's inks already use. Each skin keeps its own lightness and chroma; this
script makes the two tables whose hue it owns, and writes the stock unit's LED colours beside them:

  SP-16 CLASSIC  saturated strips: each colour keeps the lightness and chroma of the strips it replaces (CLASSIC_LC),
                 at the shared hue (chroma lowered only where sRGB cannot show it).
  SOFT LEDs      the CLASSIC colour as light: the panel drives its LEDs linearly (PWM duty, platform/imx6 PanelCodec),
                 so the screen's sRGB is decoded to linear light, then scaled so the strongest channel is full on. The
                 lamp level sets the brightness. A channel the panel would round to 0 at full scale (74 steps,
                 imx6/io/PanelMap.h kRgbFullScale) is left off.
  STOCK LEDs     the colours the stock unit drives its pads with, at full and dim (STOCK_FULL, STOCK_DIM), in the
                 panel's own 74 steps. They are measured, not made from the screen's hues.

SOFT assumes that the LEDs' red, green and blue are close to sRGB's primaries and that equal drive gives white. Neither
has been measured, and on an SP-16 these colours look paler than stock's. LED_GAIN is where a white balance would go.

  python3 tools/gen/gen_track_palette.py           write src/base/TrackPalette.h
  python3 tools/gen/gen_track_palette.py --check   exit 1 if the file is not what this script writes
  python3 tools/gen/gen_track_palette.py --table   print the palette as a Markdown table
"""

import json
import math
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
TOKENS = ROOT / "resources" / "design" / "tokens.json"
OUT = ROOT / "src" / "base" / "TrackPalette.h"

NAMES = ["RED", "VERMILION", "ORANGE", "AMBER", "GOLD", "YELLOW", "LIME", "GREEN",
         "JADE", "CYAN", "SKY BLUE", "PERIWINKLE", "VIOLET", "ORCHID", "PINK", "ROSE"]

# SP-16 CLASSIC's strips (OKLCH lightness, chroma), from its first hand-picked table
# (0xf04a3a, 0xf2672b, 0xf5822a, 0xf8a82c, 0xf6cd36, 0xe8e64b, 0xaeed4a, 0x60e05a,
#  0x24db98, 0x22ced7, 0x329eef, 0x657bef, 0x9365eb, 0xce52eb, 0xf14baf, 0xf33e75).
CLASSIC_LC = [(0.643, 0.205), (0.679, 0.185), (0.723, 0.169), (0.791, 0.157), (0.860, 0.162), (0.900, 0.170),
              (0.873, 0.199), (0.807, 0.208), (0.791, 0.168), (0.776, 0.127), (0.677, 0.153), (0.624, 0.175),
              (0.619, 0.194), (0.661, 0.237), (0.674, 0.223), (0.648, 0.217)]

LED_GAIN = (1.0, 1.0, 1.0)  # red, green, blue: unmeasured
PANEL_FULL_SCALE = 74

# The stock unit's pads at PAD/BUTTON BRIGHTNESS NORMAL, panel steps 0..74 (red, green, blue): the selected pad, and the
# others. Measured for EMBER16 (github.com/spember16/ember16, juce/app/PadCore.h kLampBright and kLampNormal,
# AGPL-3.0; see THIRD_PARTY.md). The dim colours are a table of their own, not the full ones scaled.
STOCK_FULL = [(69, 6, 0), (74, 21, 0), (74, 36, 0), (74, 53, 0), (74, 74, 0), (67, 74, 6), (40, 74, 0), (22, 74, 0),
              (11, 74, 18), (7, 43, 47), (3, 23, 74), (12, 9, 74), (32, 0, 74), (48, 0, 74), (72, 0, 74), (74, 8, 26)]
STOCK_DIM = [(22, 1, 0), (22, 6, 0), (22, 10, 0), (22, 15, 0), (22, 22, 0), (25, 28, 0), (11, 22, 0), (6, 22, 0),
             (0, 32, 3), (2, 17, 19), (0, 7, 25), (2, 3, 27), (9, 0, 22), (14, 0, 22), (21, 0, 22), (29, 0, 7)]


def decode(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def encode(c):
    return 12.92 * c if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055


def oklch_to_linear(L, C, h):
    a, b = C * math.cos(math.radians(h)), C * math.sin(math.radians(h))
    l_ = (L + 0.3963377774 * a + 0.2158037573 * b) ** 3
    m_ = (L - 0.1055613458 * a - 0.0638541728 * b) ** 3
    s_ = (L - 0.0894841775 * a - 1.2914855480 * b) ** 3
    return (4.0767416621 * l_ - 3.3077115913 * m_ + 0.2309699292 * s_,
            -1.2684380046 * l_ + 2.6097574011 * m_ - 0.3413193965 * s_,
            -0.0041960863 * l_ - 0.7034186147 * m_ + 1.7076147010 * s_)


def in_gamut(rgb):
    return all(-1e-9 <= c <= 1 + 1e-9 for c in rgb)


def classic(L, C, h):
    c = C
    while not in_gamut(oklch_to_linear(L, c, h)):
        c -= 0.0005
    r, g, b = (round(encode(min(1.0, max(0.0, v))) * 255) for v in oklch_to_linear(L, c, h))
    return (r << 16) | (g << 8) | b


def led(srgb):
    lin = [decode(((srgb >> s) & 255) / 255) * k for s, k in zip((16, 8, 0), LED_GAIN)]
    top = max(lin)
    ch = [round(255 * v / top) for v in lin]
    ch = [0 if round(v * PANEL_FULL_SCALE / 255) == 0 else v for v in ch]
    return (ch[0] << 16) | (ch[1] << 8) | ch[2]


def panel(steps):
    """Panel steps as 0xRRGGBB. The panel's rounding gives the same steps back at full level."""
    r, g, b = (round(v * 255 / PANEL_FULL_SCALE) for v in steps)
    return (r << 16) | (g << 8) | b


def table(name, values, fmt, per_line=8, comment=""):
    rows = []
    for i in range(0, len(values), per_line):
        rows.append("    " + ", ".join(fmt(v) for v in values[i:i + per_line]) + ",")
    head = f"{comment}inline constexpr std::array<{name[0]}, kTrackColours> {name[1]} = {{\n"
    return head + "\n".join(rows) + "\n};\n"


def generate():
    tokens = json.loads(TOKENS.read_text())
    hues = [int(tokens["color"]["track"][str(n)]["hue"]) for n in range(1, 17)]
    strips = [classic(L, C, h) for (L, C), h in zip(CLASSIC_LC, hues)]
    leds = [led(c) for c in strips]
    hue_table = table(("int", "kTrackHues"), hues, str, 16,
                      "// OKLCH hue of PAD COLOR n+1, degrees (tokens.json color.track.n.hue).\n")
    classic_table = table(("std::uint32_t", "kClassicTrackColours"), strips, lambda v: "0x%06x" % v, 8,
                          "// SP-16 CLASSIC's strips, 0xRRGGBB.\n")
    full, dim = [panel(c) for c in STOCK_FULL], [panel(c) for c in STOCK_DIM]
    stock_full = table(("std::uint32_t", "kStockLedColours"), full, lambda v: "0x%06X" % v, 8,
                       "// PAD PALETTE STOCK: the LED drive of PAD COLOR n+1 on the stock unit, 0xRRGGBB.\n")
    stock_dim = table(("std::uint32_t", "kStockLedDimColours"), dim, lambda v: "0x%06X" % v, 8,
                      "// The same colours on a pad that is not selected: the drive itself, already dim.\n")
    soft_table = table(("std::uint32_t", "kSoftLedColours"), leds, lambda v: "0x%06X" % v, 8,
                       "// PAD PALETTE SOFT: CLASSIC's strips as light, 0xRRGGBB.\n")
    return HEADER + "\n".join([hue_table, classic_table, stock_full, stock_dim, soft_table]) + "} // namespace base\n"


HEADER = """// GENERATED by tools/gen/gen_track_palette.py from resources/design/tokens.json; do not edit.
// Run it again after changing a track hue there (CI's lint job runs it with --check).
//
// The sixteen PAD COLORs (RED ... ROSE, gui/core/Columns.cpp kColourNames) as one palette (requested: "make sure
// all match in all themes"): colour n is the same OKLCH hue in every theme. DARK and LIGHT use the track tokens
// (gui/ThemeTokens.h) and DRIFTOS its pastel inks (gui/theme/Theme.h), both at these hues; SP-16 CLASSIC's saturated
// strips are made here.
//
// The pads' LEDs have tables of their own (surface/LampRules.h, UTILITY's PAD PALETTE). STOCK, the default, is what the
// stock unit drives them with, measured for EMBER16 (THIRD_PARTY.md). SOFT shows CLASSIC's strips as light: their sRGB
// decoded to linear, scaled to full on. It assumes LED primaries near sRGB's and a neutral white at equal drive, which
// has not been measured, and looks paler on the unit.
#pragma once

#include <array>
#include <cstdint>

namespace base
{
inline constexpr int kTrackColours = 16; // lint-ok: PAD COLOR's palette size (model::kPaletteColours)

"""


def markdown():
    tokens = json.loads(TOKENS.read_text())
    hues = [int(tokens["color"]["track"][str(n)]["hue"]) for n in range(1, 17)]
    lines = ["| # | PAD COLOR | Hue | SP-16 CLASSIC | STOCK LED | dim | SOFT LED |",
             "| --- | --- | --- | --- | --- | --- | --- |"]
    for n, (name, (L, C), h) in enumerate(zip(NAMES, CLASSIC_LC, hues), 1):
        c = classic(L, C, h)
        full, dim = panel(STOCK_FULL[n - 1]), panel(STOCK_DIM[n - 1])
        lines.append(f"| {n} | {name} | {h} | #{c:06x} | #{full:06X} | #{dim:06X} | #{led(c):06X} |")
    return "\n".join(lines) + "\n"


def main():
    if "--table" in sys.argv[1:]:
        sys.stdout.write(markdown())
        return 0
    text = generate()
    if "--check" in sys.argv[1:]:
        if not OUT.exists() or OUT.read_text() != text:
            print(f"{OUT.relative_to(ROOT)} is stale: run python3 tools/gen/gen_track_palette.py", file=sys.stderr)
            return 1
        return 0
    OUT.write_text(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
