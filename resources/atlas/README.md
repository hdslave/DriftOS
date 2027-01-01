# resources/atlas — the offline glyph atlases

The GUI draws text from pre-rasterised 8-bit coverage atlases, one per surface scale (`gui/render/GlyphAtlas.h`); no
font engine runs at run time.

| file | scale | used for |
|---|---|---|
| `atlas-inter-4.1-0.625.bin` | 0.625 | the unit's 800 × 480 panel (1280 × 768 canvas × 0.625) |
| `atlas-inter-4.1-1.bin` | 1.0 | the full canvas (desktop window, snapshot tests) |

Format 7 appends the nine CLOUD POP styles. Nunito SemiBold and Bold give this theme its rounded letters
and figures. Inter supplies missing characters before the shared symbol fallback. Each scale keeps its
existing texture dimensions. The loader can still read format 6 and falls back to the base face for CLOUD POP.

Format 6 adds the NOIR styles after the base and Classic tables. NOIR uses JetBrains Mono for captions,
labels and numeric readouts, with proportional Inter for names, words and units. Identical glyphs across
styles share space in the same texture. Older atlases use the base face when a requested face is absent.

Format 5 adds a compact table of Inter's pair adjustments for printable ASCII after each style's glyph table.
The loader supports formats 3 and 4 with the spacing stored in those files. The software and GLES renderers use
the same advances and pair adjustments as text measurement. Numeric styles keep their tabular digit advances.
Glyphs are drawn on whole pixels so letters stay crisp. Rounding each letter on its own left neighbouring gaps up to a
pixel apart at the unit's sizes, so from format 5 onward `GlyphAtlas::layout` picks the pixels for a whole run of
letters together, keeping each gap as near the font's as whole pixels allow. v1's atlases (formats 3 and 4) round each
letter on its own, as v1 did.

The generator `tools/gen/gen_atlas.py` uses Python 3 and Pillow with FreeType and Raqm.
These files were generated with Pillow 11.3.0. The text styles come from
`resources/design/tokens.json`. SP-16 Classic uses the same spacing with lighter captions and slightly narrower
large readouts. The Inter 4.1, Nunito 3.602, JetBrains Mono 2.304 and DejaVu Sans 2.37 subsets and their licenses are in `resources/fonts/`.
The generator rasterizes glyphs at 8× resolution and stores the coverage and spacing in the atlas for offline use.

Changing a font, a text style or the charset means running `tools/gen/gen_atlas.py` again and committing both files;
the unit's build embeds the 0.625 one, packed by `tools/gen/pack_asset.py`. v1's own atlases stay in
`tests/fixtures/atlas-v1/` for the renderer's pixel parity test.
