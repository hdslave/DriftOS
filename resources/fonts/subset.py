#!/usr/bin/env python3
"""Regenerates the embedded UI fonts from the pinned upstream releases. Not part of the build.

    python3 -m venv venv && venv/bin/pip install fonttools==4.55.0
    venv/bin/python resources/fonts/subset.py <Inter-4.1.zip> <JetBrainsMono-2.304.zip> <DejaVuSans.ttf>
    venv/bin/python resources/fonts/subset.py --nunito <Nunito[wght].ttf>

Inputs (checked by SHA-256; download them yourself from the projects' GitHub release pages):
  Nunito[wght].ttf         https://raw.githubusercontent.com/google/fonts/main/ofl/nunito/Nunito%5Bwght%5D.ttf
  Inter-4.1.zip            https://github.com/rsms/inter/releases/tag/v4.1
  JetBrainsMono-2.304.zip  https://github.com/JetBrains/JetBrainsMono/releases/tag/v2.304
  DejaVuSans.ttf           DejaVu Sans 2.37 (dejavu-fonts-ttf-2.37, ttf/DejaVuSans.ttf), for the symbols Inter
                           does not draw; only its subset is committed.

Outputs (committed):
  resources/fonts/Nunito-{SemiBold,Bold}.subset.ttf                 CLOUD POP text and figures
  resources/fonts/Inter-{Light,Regular,Medium,SemiBold}.subset.ttf   weights 300/400/500/600 of the token styles;
      Light and Medium use the open digit shapes from ss01. Numeric styles become tabular in the atlas, so
      the same face can still use proportional figures in a name or label.
  resources/fonts/JetBrainsMono-Regular.subset.ttf                   debug readouts (02-tokens.md font.family.mono)
  resources/fonts/DejaVuSans-Symbols.subset.ttf                      fallback for the UI symbols Inter lacks
Subsets keep the code points of src/gui/render/Charset.h (printable ASCII, Latin-1, Latin Extended-A and the UI's
symbols). Inter and Nunito keep Latin kerning for the offline atlas builder. Other layout features and hinting are dropped.
After a font change the glyph atlases (resources/atlas/README.md) must be rebuilt.
OFL 1.1 (Inter, Nunito, JetBrains Mono: no Reserved Font Name) and the Bitstream Vera terms (DejaVu: the name contains neither
"Bitstream" nor "Vera") allow these modified versions; the licences are next to the files.
"""
import hashlib
import io
import pathlib
import re
import sys
import zipfile

from fontTools import subset
from fontTools.ttLib import TTFont

ROOT = pathlib.Path(__file__).resolve().parents[2]
FONTS = ROOT / "resources" / "fonts"
PINS = {
    "Nunito[wght].ttf": "bb55a5ca5c2042335b3991af27c4d0705d0ef41cac6164ac737fd8f2a1e85207",
    "Inter-4.1.zip": "9883fdd4a49d4fb66bd8177ba6625ef9a64aa45899767dde3d36aa425756b11e",
    "JetBrainsMono-2.304.zip": "6f6376c6ed2960ea8a963cd7387ec9d76e3f629125bc33d1fdcd7eb7012f7bbf",
    "DejaVuSans.ttf": "abdc775b21b1bc470d50c97e790d276f2054b7504e56e5bd3e64f48d68582322",
}


def charset():
    """Code points from gui/render/Charset.h (ranges and the symbol list), the single source of the glyph set."""
    text = (ROOT / "src" / "gui" / "render" / "Charset.h").read_text(encoding="utf-8")
    cps = set()
    for a, b in re.findall(r"\{\s*0x([0-9A-Fa-f]+)\s*,\s*0x([0-9A-Fa-f]+)\s*\}", text):
        cps.update(range(int(a, 16), int(b, 16) + 1))
    block = re.search(r"kSymbols\[\]\s*=\s*\{(.*?)\};", text, re.S).group(1)
    cps.update(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]+)", block))
    return sorted(cps)


def read_zip(path, member_suffix):
    data = pathlib.Path(path).read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if PINS[pathlib.Path(path).name] != digest:
        raise SystemExit(f"{path}: SHA-256 {digest} is not the pinned release")
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        name = next(n for n in z.namelist() if n.endswith(member_suffix))
        return z.read(name)


def freeze(font, tags):
    """Applies the single substitutions of `tags` (lookup-list order) to every cmap entry."""
    gsub = font["GSUB"].table
    lookups = sorted({i for fr in gsub.FeatureList.FeatureRecord if fr.FeatureTag in tags for i in fr.Feature.LookupListIndex})
    for i in lookups:
        lookup = gsub.LookupList.Lookup[i]
        for st in lookup.SubTable:
            if lookup.LookupType == 7:
                st = st.ExtSubTable
            mapping = getattr(st, "mapping", None)
            if mapping is None:  # only single substitutions (type 1, or type 7 wrapping one)
                continue
            for table in font["cmap"].tables:
                for cp, g in list(table.cmap.items()):
                    if g in mapping:
                        table.cmap[cp] = mapping[g]


def make_subset(raw, cps, out, frozen=(), kerning=False):
    font = TTFont(io.BytesIO(raw), recalcTimestamp=False)  # reproducible bytes
    if frozen:
        freeze(font, frozen)
    have = font.getBestCmap()
    keep = [c for c in cps if c in have]
    options = subset.Options()
    options.layout_features = ["kern"] if kerning else []
    options.hinting = False
    options.drop_tables += ["GSUB", "STAT", "DSIG", "meta", "gasp"]
    if not kerning:
        options.drop_tables += ["GPOS", "GDEF", "kern"]
    options.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]
    options.notdef_outline = True
    sub = subset.Subsetter(options)
    sub.populate(unicodes=keep)
    sub.subset(font)
    font.save(out)
    return set(keep)


def nunito(path):
    from fontTools.varLib.instancer import instantiateVariableFont

    raw = pathlib.Path(path).read_bytes()
    if hashlib.sha256(raw).hexdigest() != PINS["Nunito[wght].ttf"]:
        raise SystemExit(f"{path}: not the pinned Nunito 3.602")
    cps = charset()
    for name, weight in (("SemiBold", 600), ("Bold", 700)):
        font = TTFont(io.BytesIO(raw), recalcTimestamp=False)
        instantiateVariableFont(font, {"wght": weight}, inplace=True)
        data = io.BytesIO()
        font.save(data)
        make_subset(data.getvalue(), cps, FONTS / f"Nunito-{name}.subset.ttf", kerning=True)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--nunito":
        return nunito(sys.argv[2])
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    inter_zip, jbm_zip, dejavu = sys.argv[1:4]
    dejavu_raw = pathlib.Path(dejavu).read_bytes()
    if hashlib.sha256(dejavu_raw).hexdigest() != PINS["DejaVuSans.ttf"]:
        raise SystemExit(f"{dejavu}: not the pinned DejaVu Sans 2.37")
    cps = charset()
    covered = set()
    outs = []
    for weight, frozen in (("Light", ("ss01",)), ("Regular", ()), ("Medium", ("ss01",)), ("SemiBold", ())):
        out = FONTS / f"Inter-{weight}.subset.ttf"
        got = make_subset(read_zip(inter_zip, f"extras/ttf/Inter-{weight}.ttf"), cps, out, frozen, kerning=True)
        covered |= got
        outs.append((f"inter{weight}", out))
    out = FONTS / "JetBrainsMono-Regular.subset.ttf"
    make_subset(read_zip(jbm_zip, "fonts/ttf/JetBrainsMono-Regular.ttf"), [c for c in cps if c < 0x180], out)
    outs.append(("jetBrainsMonoRegular", out))
    missing = [c for c in cps if c not in covered]
    out = FONTS / "DejaVuSans-Symbols.subset.ttf"
    got = make_subset(dejavu_raw, missing, out)
    outs.append(("dejaVuSymbols", out))
    still = [f"U+{c:04X}" for c in missing if c not in got]
    for _, path in outs:
        print(f"{path.name}: {path.stat().st_size} bytes sha256 {hashlib.sha256(path.read_bytes()).hexdigest()}")
    print("from DejaVu:", " ".join(f"U+{c:04X}" for c in missing if c in got))
    print("in no font (atlas draws the fallback box):", " ".join(still) or "none")


if __name__ == "__main__":
    main()
