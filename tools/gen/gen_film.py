#!/usr/bin/env python3
"""Pack the pictures of the boot film into the file DriftOS plays at start-up (src/gui/film/Film.h, resources/film/README.md).

  tools/gen/gen_film.py PICTURES OUT.film --still N [--quality 14:12,7:42,5] [--view-quality 2.5]

PICTURES is a folder with every picture as planes of one byte, full-range BT.601, 4:2:0 (all of luma, then Cb, then Cr):

  picture-0000.yuv …   the film; from where Home shows through the splash, the water alone, black where only Home is seen
  view-NNNN.yuv    …   for each of those: how brightly Home is seen (170 = as it is), and Cb, Cr: how far away the place is
                       that is seen, to the right and down, in steps of REACH / 127 pixels from 128
  film.txt             "width height rate", then "view NNNN REACH" for each view, in order, up to the last picture

--still N: the first N pictures are static that may be repeated. --quality: 1 is best, 31 smallest; "14:12,7:42,5" is 14 for
the first 12 pictures, 7 for the next 42 and 5 for the rest (noise shows no loss, but costs the most to store and decode). Both streams are MPEG-1 video (I and P pictures). ffmpeg
encodes them: a tool for whoever makes a film, not for the build. Standard library only.
"""
import argparse
import pathlib
import struct
import subprocess
import sys
import threading

MAGIC, VERSION = b"DRIFTFLM", 1


def encode(files, size, rate, quality, group):
    args = ["ffmpeg", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", size, "-r", str(rate), "-i", "-",
            "-c:v", "mpeg1video", "-bf", "0", "-g", str(group), "-q:v", str(quality), "-qmin", "1", "-mbd", "rd", "-trellis", "2", "-cmp", "2",
            "-subcmp", "2", "-sc_threshold", "0", "-threads", "1"]
    run = subprocess.Popen(args + ["-f", "mpeg1video", "-"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def feed():
        for f in files:
            run.stdin.write(f.read_bytes())
        run.stdin.close()
    t = threading.Thread(target=feed)
    t.start()
    data = run.stdout.read()
    t.join()
    if run.wait() != 0:
        raise SystemExit("gen_film: ffmpeg failed")
    starts, at = [], data.find(b"\0\0\1\0")
    while at >= 0:
        starts.append(at)
        at = data.find(b"\0\0\1\0", at + 4)
    if len(starts) != len(files):
        raise SystemExit(f"gen_film: {len(starts)} pictures came back for {len(files)}")
    # What stands before a picture (the sequence's header, the group's) belongs to it.
    cuts = [0]
    for a, b in zip(starts, starts[1:]):
        heads = [h for h in (data.find(b"\0\0\1\xb3", a, b), data.find(b"\0\0\1\xb8", a, b)) if h >= 0]
        cuts.append(min(heads) if heads else b)
    return [data[a:b] for a, b in zip(cuts, cuts[1:] + [len(data)])]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pictures", type=pathlib.Path)
    ap.add_argument("out", type=pathlib.Path)
    ap.add_argument("--still", type=int, required=True)
    ap.add_argument("--quality", default="5")
    ap.add_argument("--view-quality", type=float, default=2.5)
    ap.add_argument("--group", type=int, default=12)
    a = ap.parse_args()
    lines = [line.split() for line in (a.pictures / "film.txt").read_text().splitlines() if line.strip()]
    width, height, rate = map(int, lines[0])
    film = sorted(a.pictures.glob("picture-*.yuv"))
    views = [(int(n), float(reach)) for _, n, reach in lines[1:]]
    first = views[0][0] if views else len(film)
    if [n for n, _ in views] != list(range(first, len(film))) or any(f.name != f"picture-{i:04d}.yuv" for i, f in enumerate(film)):
        raise SystemExit("gen_film: a picture or a view is missing")
    if width % 16 or height % 16 or any(f.stat().st_size != width * height * 3 // 2 for f in film):
        raise SystemExit("gen_film: the sides must be multiples of 16 and every picture must fill them")
    size = f"{width}x{height}"
    pictures = []
    for part in a.quality.split(","):
        quality, _, count = part.partition(":")
        end = len(pictures) + int(count) if count else len(film)
        pictures += encode(film[len(pictures):end], size, rate, quality, a.group)
    if len(pictures) != len(film):
        raise SystemExit("gen_film: --quality must cover every picture")
    seen = encode([a.pictures / f"view-{n:04d}.yuv" for n, _ in views], size, rate, a.view_quality, a.group) if views else []
    head = MAGIC + struct.pack("<IHHHHHHI", VERSION, width, height, rate, len(pictures), a.still, first, 0)
    head += b"".join(struct.pack("<I", len(p)) for p in pictures)
    head += b"".join(struct.pack("<II", len(p), round(reach * 256)) for p, (_, reach) in zip(seen, views))
    a.out.write_bytes(head + b"".join(pictures) + b"".join(seen))
    print(f"{a.out}: {len(pictures)} pictures, {sum(map(len, pictures)):,} bytes; {len(seen)} views from {first}, {sum(map(len, seen)):,} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
