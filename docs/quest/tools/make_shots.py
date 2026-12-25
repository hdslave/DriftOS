#!/usr/bin/env python3
"""Turn DriftOS screen frames into the manual's screenshot images.

    python3 make_shots.py <frames-dir> [<out-dir>]

<frames-dir> holds the frames the app wrote with its developer-console command
`shot <file.ppm>`, converted to PNG and named as in STILLS and RANDOMIZE below.
README.md in this folder's parent says how they were taken.

Nothing is redrawn. A still is the frame, stored as lossless WebP. The one crop
(wave-knobs) is a plain rectangle cut from a frame. The animation shows five
frames one after another. Every output is decoded again and compared with its
frame, pixel for pixel, before this script reports success.

Needs Pillow with WebP support.
"""
import os
import sys

from PIL import Image

SIZE = (1280, 768)  # the 800 x 480 screen at --window_scale=1.6

STILLS = [  # (output name, frame, crop box or None)
    ("shot-sequence", "sequence.png", None),
    ("shot-track-menu", "track-menu.png", None),
    ("shot-select-fx-groups", "select-fx-groups.png", None),
    ("shot-select-fx", "select-fx.png", None),
    ("shot-device-chain", "device-chain.png", None),
    ("shot-track-type", "track-type.png", None),
    ("shot-grain", "grain.png", None),
    ("shot-wave-knobs", "wave.png", (0, 638, 1280, 768)),  # the knob row only
    ("shot-chop", "chop.png", None),
    ("shot-track-slice", "track-slice.png", None),
    ("shot-motion-slice", "motion-slice.png", None),
    ("shot-midi-fx", "midi-fx.png", None),
    ("shot-lfo", "lfo.png", None),
    ("shot-sync-link", "sync-link.png", None),
]

# RANDOMIZE SLICES: the bar before, the frame after each of three presses, and the last one again once its message has gone.
RANDOMIZE = [("randomize-0.png", 2200), ("randomize-1.png", 1600), ("randomize-2.png", 1600),
             ("randomize-3.png", 1600), ("randomize-4.png", 1400)]  # (frame, milliseconds on screen)

LOSSLESS = dict(lossless=True, quality=100, method=6)


def frame(folder, name):
    image = Image.open(os.path.join(folder, name)).convert("RGB")
    if image.size != SIZE:
        raise SystemExit(f"{name}: {image.size}, expected {SIZE}")
    return image


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    src = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "img")
    for name, source, box in STILLS:
        image = frame(src, source)
        if box:
            image = image.crop(box)
        path = os.path.join(out, name + ".webp")
        image.save(path, "WEBP", **LOSSLESS)
        if Image.open(path).convert("RGB").tobytes() != image.tobytes():
            raise SystemExit(f"{name}: the saved picture differs from its frame")
        print(f"{name}.webp  {image.size[0]}x{image.size[1]}  {os.path.getsize(path) // 1024} KB")
    frames = [frame(src, name) for name, _ in RANDOMIZE]
    path = os.path.join(out, "shot-randomize-slices.webp")
    frames[0].save(path, "WEBP", save_all=True, append_images=frames[1:], duration=[ms for _, ms in RANDOMIZE], loop=0, **LOSSLESS)
    saved = Image.open(path)
    if getattr(saved, "n_frames", 1) != len(frames):
        raise SystemExit("shot-randomize-slices: frame count differs")
    for index, image in enumerate(frames):
        saved.seek(index)
        if saved.convert("RGB").tobytes() != image.tobytes():
            raise SystemExit(f"shot-randomize-slices: frame {index} differs from its source")
    print(f"shot-randomize-slices.webp  {len(frames)} frames  {os.path.getsize(path) // 1024} KB")


if __name__ == "__main__":
    main()
