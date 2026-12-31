#!/usr/bin/env python3
"""tools/gen/gen_theme.py is strict (UID-050): the pinned tokens generate with the app's palettes (app-tokens.json); an
unknown token in a known group, a missing token the UI uses, an unknown top-level group, an app palette that replaces a
spec palette, or an incomplete app palette fails the build. Ported from v1 tests/unit/ui/test_gen_theme.py."""
import copy
import json
import os
import pathlib
import subprocess
import sys
import tempfile

root = pathlib.Path(os.environ.get("APP_SOURCE_DIR", pathlib.Path(__file__).resolve().parents[3]))
gen = root / "tools" / "gen" / "gen_theme.py"
tokens = json.loads((root / "resources" / "design" / "tokens.json").read_text(encoding="utf-8"))
app_tokens = json.loads((root / "resources" / "design" / "app-tokens.json").read_text(encoding="utf-8"))


def run(t: dict, app=None) -> subprocess.CompletedProcess:
    app = app_tokens if app is None else app
    with tempfile.TemporaryDirectory() as d:
        src, dst = pathlib.Path(d) / "tokens.json", pathlib.Path(d) / "ThemeTokens.h"
        src.write_text(json.dumps(t), encoding="utf-8")
        extra = []
        if app:
            extra = [pathlib.Path(d) / "app-tokens.json"]
            extra[0].write_text(json.dumps(app), encoding="utf-8")
        r = subprocess.run([sys.executable, str(gen), str(src), str(dst), *map(str, extra)], capture_output=True,
                           text=True)
        r.header = dst.read_text(encoding="utf-8") if dst.exists() else ""
        return r


failures = []
ok = run(tokens)
if ok.returncode != 0 or "elevation2Shadow" not in ok.header or "motionEase" not in ok.header or "light" not in ok.header \
        or "Palette driftos" not in ok.header or "Palette classic" not in ok.header \
        or "Palette lightContrast" not in ok.header or "bool outlined = false;" not in ok.header \
        or "Palette cloudPop" not in ok.header or "bool cloudPop = false;" not in ok.header \
        or "Palette noir" not in ok.header or "bool noir = false;" not in ok.header \
        or "bool customTrackColours = false;" not in ok.header \
        or "bool driftos = false;" not in ok.header:
    failures.append(f"pinned tokens must generate: {ok.stderr}")
if {"driftos", "classic", "light-contrast", "noir", "cloud-pop"} & set(tokens["color"]):
    failures.append("tokens.json has an app palette: the app's palettes belong in app-tokens.json")
if run(tokens, {}).returncode == 0:
    failures.append("spec tokens without the app palettes: generator accepted it")
a = copy.deepcopy(app_tokens); a["color"]["dark"] = tokens["color"]["dark"]
if run(tokens, a).returncode == 0:
    failures.append("app palette replacing color.dark: generator accepted it")
a = copy.deepcopy(app_tokens); del a["color"]["driftos"]["meter-high"]
if run(tokens, a).returncode == 0:
    failures.append("app palette without meter-high: generator accepted it")
a = copy.deepcopy(app_tokens); a["color"]["sepia"] = copy.deepcopy(a["color"]["driftos"])
if run(tokens, a).returncode == 0:
    failures.append("an app palette no skin draws: generator accepted it")

# LIGHT must separate outlines from both the panel and its surrounding background, and keep even smaller
# labels legible at the SP-16's native display size. The track chips keep the stock track colours.
def luminance(value):
    components = [int(value[i:i+2], 16) / 255 for i in (1, 3, 5)]
    linear = [c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4 for c in components]
    return sum(c * w for c, w in zip(linear, (0.2126, 0.7152, 0.0722)))


def contrast(a, b):
    lighter, darker = sorted((luminance(a), luminance(b)), reverse=True)
    return (lighter + 0.05) / (darker + 0.05)


light = {k: v["$value"] for k, v in app_tokens["color"]["light-contrast"].items()}
for surface in ("bg", "surface-1", "surface-2"):
    if contrast(light["border"], light[surface]) < 3:
        failures.append(f"LIGHT: insufficient panel border contrast on {surface}")
for surface in ("bg", "surface-1", "surface-2", "surface-3"):
    for ink in ("text-1", "text-2", "text-3"):
        if contrast(light[ink], light[surface]) < 4.5:
            failures.append(f"LIGHT: insufficient {ink} contrast on {surface}")

cloud = {k: v["$value"] for k, v in app_tokens["color"]["cloud-pop"].items()}
for surface in ("bg", "surface-1", "surface-2", "surface-3", "accent-weak"):
    for ink in ("text-1", "text-2", "text-3", "accent", "mod", "play", "rec", "warn"):
        if contrast(cloud[ink], cloud[surface]) < 4.5:
            failures.append(f"CLOUD POP: insufficient {ink} contrast on {surface}")
if contrast(cloud["on-accent"], cloud["accent"]) < 4.5:
    failures.append("CLOUD POP: insufficient primary key contrast")

for name, palette in (("LIGHT", light), ("CLOUD POP", cloud)):
    for n in range(1, 17):
        track = tokens["color"]["track"][str(n)]
        if contrast(palette["text-1"], track["$value"]) < 4.5 or contrast(palette["on-accent"], track["dim"]) < 4.5:
            failures.append(f"{name}: insufficient track {n} number contrast")

noir = {k: v["$value"] for k, v in app_tokens["color"]["noir"].items()}
for surface in ("bg", "surface-1", "surface-2", "surface-3", "accent-weak"):
    for ink in ("text-1", "text-2", "text-3"):
        if contrast(noir[ink], noir[surface]) < 4.5:
            failures.append(f"NOIR: insufficient {ink} contrast on {surface}")
for surface, ink in (("accent", "on-accent"), ("text-1", "border"), ("text-2", "on-accent")):
    if contrast(noir[ink], noir[surface]) < 4.5:
        failures.append(f"NOIR: insufficient {ink} contrast on {surface}")

cases = []
t = copy.deepcopy(tokens); t["color"]["dark"]["surface-9"] = {"$value": "#000000"}; cases.append(("unknown colour", t))
t = copy.deepcopy(tokens); del t["color"]["light"]["accent"]; cases.append(("missing light accent", t))
t = copy.deepcopy(tokens); t["shadow"] = {}; cases.append(("unknown group", t))
t = copy.deepcopy(tokens); del t["motion"]["fast"]; cases.append(("missing motion.fast", t))
t = copy.deepcopy(tokens); t["font"]["style"]["huge"] = {"size": 99, "line": 99, "weight": 400}; cases.append(("unknown style", t))
t = copy.deepcopy(tokens); t["elevation"]["2"]["$value"] = "soft"; cases.append(("bad shadow", t))
for name, case in cases:
    if run(case).returncode == 0:
        failures.append(f"{name}: generator accepted it")

for f in failures:
    print("FAIL", f)
print("gen_theme strictness:", "ok" if not failures else f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
