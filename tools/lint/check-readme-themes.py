#!/usr/bin/env python3
"""The README opens on one animated Home frame for every display theme.

  tools/lint/check-readme-themes.py

The first image in README.md is .github/screenshots/home-themes.gif. That GIF has one frame per
entry of kTheme in src/gui/screens/utility/SettingsColumns.cpp, each frame held, and the alt text
names every theme. Exit 1 when any of that is missing.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
README = ROOT / "README.md"
GIF = ROOT / ".github/screenshots/home-themes.gif"
THEMES = ROOT / "src/gui/screens/utility/SettingsColumns.cpp"

IMAGE = re.compile(r"!\[([^\]]*)\]\(([^)\s]+)\)")
THEME_LIST = re.compile(r"constexpr\s+std::string_view\s+kTheme\[\]\s*=\s*\{([^}]+)\}", re.S)
QUOTED = re.compile(r'"([^"]*)"')
SLIDESHOW = ".github/screenshots/home-themes.gif"


def theme_labels(source: str) -> list[str]:
    found = THEME_LIST.findall(source)
    if len(found) != 1:
        return []
    return QUOTED.findall(found[0])


def frame_delays(data: bytes) -> list[int]:
    """Delay of each image, in centiseconds. A frame with no graphic-control block is 0."""
    if len(data) < 13 or data[:6] not in (b"GIF87a", b"GIF89a"):
        raise ValueError("home-themes.gif is not a GIF")
    packed = data[10]
    i = 13
    if packed & 0x80:
        i += 3 * (1 << ((packed & 7) + 1))
    delays: list[int] = []
    pending: int | None = None
    while i < len(data):
        block = data[i]
        if block == 0x3B:
            return delays
        if block == 0x21:
            if i + 2 >= len(data):
                raise ValueError("home-themes.gif ends inside an extension")
            label = data[i + 1]
            i += 2
            if label == 0xF9:
                if i >= len(data) or data[i] != 4 or i + 6 >= len(data) or data[i + 5] != 0:
                    raise ValueError("home-themes.gif has a broken graphic-control block")
                pending = int.from_bytes(data[i + 2:i + 4], "little")
                i += 6
                continue
            while i < len(data):
                size = data[i]
                i += 1
                if size == 0:
                    break
                i += size
            continue
        if block == 0x2C:
            delays.append(0 if pending is None else pending)
            pending = None
            if i + 10 >= len(data):
                raise ValueError("home-themes.gif ends inside an image")
            image_packed = data[i + 9]
            i += 10
            if image_packed & 0x80:
                i += 3 * (1 << ((image_packed & 7) + 1))
            i += 1  # LZW minimum code size
            while i < len(data):
                size = data[i]
                i += 1
                if size == 0:
                    break
                i += size
            continue
        raise ValueError(f"home-themes.gif has an unknown block at byte {i}")
    raise ValueError("home-themes.gif has no trailer")


def findings(readme: str, themes: list[str], delays: list[int] | None, gif_error: str | None) -> list[str]:
    problems: list[str] = []
    if not themes:
        problems.append("kTheme in SettingsColumns.cpp is missing or empty")
    image = IMAGE.search(readme)
    if image is None:
        problems.append("README.md has no image")
        return problems
    alt, path = image.group(1), image.group(2)
    if path != SLIDESHOW:
        problems.append(f"README.md opens on {path}; its first image is {SLIDESHOW}")
    missing = [name for name in themes if name not in alt]
    if missing:
        problems.append("the theme slideshow's alt text omits " + ", ".join(missing))
    if gif_error:
        problems.append(gif_error)
    elif delays is not None and themes and len(delays) != len(themes):
        problems.append(f"{SLIDESHOW} has {len(delays)} frame(s) for {len(themes)} theme(s)")
    if delays is not None and any(delay <= 0 for delay in delays):
        problems.append(f"{SLIDESHOW} has a frame that is not held")
    return problems


def main() -> int:
    themes = theme_labels(THEMES.read_text(encoding="utf-8"))
    readme = README.read_text(encoding="utf-8")
    delays: list[int] | None = None
    gif_error: str | None = None
    if not GIF.is_file():
        gif_error = f"{SLIDESHOW} is missing"
    else:
        try:
            delays = frame_delays(GIF.read_bytes())
        except ValueError as error:
            gif_error = str(error)
    problems = findings(readme, themes, delays, gif_error)
    if problems:
        print("check-readme-themes:", file=sys.stderr)
        for problem in problems:
            print(f"  {problem}", file=sys.stderr)
        return 1
    print(f"check-readme-themes: {len(themes)} themes, {len(delays)} frames")
    return 0


if __name__ == "__main__":
    sys.exit(main())
