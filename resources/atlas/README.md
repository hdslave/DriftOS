# resources/atlas — the offline glyph atlases

The GUI draws text from pre-rasterised 8-bit coverage atlases, one per surface scale (`gui/render/GlyphAtlas.h`); no
font engine runs at run time.

| file | scale | used for |
|---|---|---|
| `atlas-inter-4.1-0.625.bin` | 0.625 | the unit's 800 × 480 panel (1280 × 768 canvas × 0.625) |
| `atlas-inter-4.1-1.bin` | 1.0 | the full canvas (desktop window, snapshot tests) |

Format 4 extends the original format 3 with a second set of text styles for SP-16 Classic. Both formats store the
`SXATLAS` header, metrics, per-style glyph tables, coverage pixels and an FNV-1a checksum. Format 3 atlases still
load with their original styles.

The generator `tools/gen/gen_atlas.py` uses Python 3, Pillow and FreeType. It reads the text styles in
`resources/design/tokens.json` (`font.style`) and applies its Classic style overrides. It renders the Inter 4.1 (OFL
1.1) and DejaVu Sans 2.37 symbol (Bitstream Vera) subsets in `resources/fonts/`, where their licences are included. The script follows v1's atlas builder (one Inter face per
weight, the symbol font for what Inter lacks, unhinted advances plus tracking, emulated tabular digits, a 1 px margin,
shelf packing) and rasterises each glyph 8× supersampled; with v1's styles it reproduces v1's metrics and advances, and
its glyphs differ from v1's by at most a pixel of anti-aliasing. These files are font renderings under the same licences
as the fonts.

Changing a font, a text style or the charset means running `tools/gen/gen_atlas.py` again and committing both files;
the unit's build embeds the 0.625 one. v1's own atlases stay in `tests/fixtures/atlas-v1/` for the renderer's pixel
parity test.
